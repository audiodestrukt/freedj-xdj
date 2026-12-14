// See nfsc.h.
#include "nfsc.h"
#include "net_hw.h"
#include "coop.h"
#include "con.h"
#include "tmu.h"
#include <string.h>

namespace nfsc {
namespace {
constexpr uint32_t PROG_PORTMAP = 100000, PROG_MOUNT = 100005, PROG_NFS = 100003;
constexpr uint16_t kPortmapPlayer = 111, kPortmapRekordbox = 50111, kOurPort = 1023;
// 8 KB a READ, as the reference: the reply comes in 6 IP fragments, which
// the stack reassembles for this socket (udp_big). A server's cost is per
// READ (FreeDJ's ESP deck reads its SD card for each), so 1 KB READs were
// an eighth of the speed.
constexpr uint32_t kChunk = 8192;
// READs in flight at most: 8 replies are 48 frames, under the Ethernet
// receive ring's 64 descriptors (netstack.cpp).
constexpr int kWindow = 8;

struct Mount { uint32_t ip; uint16_t mountd, nfsd; Fh root; bool ok; };
Mount mounts[4];
int next_mount;
int sock = -1;
uint32_t xid = 0x46444a00, stat_bytes, stat_resent;
int stat_window, stat_srtt;                          // the last read's server: its window, round trip (us)
uint8_t rx[kChunk + 256];

inline uint32_t be32(const uint8_t *p) { return static_cast<uint32_t>(p[0]) << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
inline void put32(uint8_t *p, uint32_t v) { p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v; }
inline uint16_t net16(uint16_t v) { return __builtin_bswap16(v); }

bool open_sock()
{
    if (sock >= 0) return true;
    if ((sock = udp_open()) < 0) { con_printf("nfsc: no UDP socket free\n"); return false; }
    udp_bind(sock, net16(kOurPort));
    if (udp_big(sock) < 0) con_printf("nfsc: no room for 8 KB replies\n");
    return true;
}

// The call header (AUTH_NULL both), 40 bytes, into `m`.
int header(uint8_t *m, uint32_t x, uint32_t prog, uint32_t vers, uint32_t proc)
{
    put32(m, x); put32(m + 4, 0); put32(m + 8, 2); put32(m + 12, prog); put32(m + 16, vers); put32(m + 20, proc);
    memset(m + 24, 0, 16);
    return 40;
}

// A reply's body (after the accepted-reply header): its offset in `r`, or -1.
int body(const uint8_t *r, int n)
{
    if (n < 24 || be32(r + 4) != 1 || be32(r + 8) != 0) return -1;
    const int off = 20 + static_cast<int>((be32(r + 16) + 3) & ~3u);
    if (off + 4 > n || be32(r + off)) return -1;
    return off + 4;
}

// One call, 4 tries of `ms` each: the reply's body length, its bytes at
// rx + *at; -1 when nothing answers.
int call(uint32_t ip, uint16_t port, uint32_t prog, uint32_t vers, uint32_t proc, const uint8_t *args, int alen, int &at, uint32_t ms = 1000)
{
    if (!open_sock()) return -1;
    static uint8_t m[40 + 600];
    if (alen > 600) return -1;
    const uint32_t x = ++xid;
    const int hl = header(m, x, prog, vers, proc);
    memcpy(m + hl, args, static_cast<size_t>(alen));
    while (udp_recv(sock, rx, sizeof rx, nullptr, nullptr) >= 0) {}      // stale replies
    for (int t = 0; t < 4; t++) {
        udp_send(sock, ip, net16(port), m, hl + alen);
        const uint32_t t0 = tmu_us();
        while (tmu_us() - t0 < ms * 1000) {
            uint32_t from;
            const int n = udp_recv(sock, rx, sizeof rx, &from, nullptr);
            if (n < 0) { coop_yield(); continue; }
            if (n < 8 || be32(rx) != x || from != ip) continue;
            const int b = body(rx, n);
            if (b < 0) return -1;
            at = b;
            return n - b;
        }
    }
    return -1;
}

int opaque(uint8_t *p, const uint8_t *b, int n)
{
    put32(p, static_cast<uint32_t>(n));
    memcpy(p + 4, b, static_cast<size_t>(n));
    const int pad = (4 - n % 4) % 4;
    memset(p + 4 + n, 0, static_cast<size_t>(pad));
    return 4 + n + pad;
}

// UTF-8 to UTF-16LE bytes (BMP; enough for file names).
int wide(const char *s, int len, uint8_t *out, int max)
{
    int o = 0;
    for (int i = 0; i < len && o + 2 <= max;) {
        const uint8_t c = static_cast<uint8_t>(s[i]);
        uint32_t cp; int k;
        if (c < 0x80) { cp = c; k = 1; } else if ((c & 0xE0) == 0xC0) { cp = c & 0x1F; k = 2; } else if ((c & 0xF0) == 0xE0) { cp = c & 0x0F; k = 3; } else { cp = '?'; k = 4; }
        for (int j = 1; j < k && i + j < len; j++) cp = cp << 6 | (static_cast<uint8_t>(s[i + j]) & 0x3F);
        i += k;
        out[o++] = static_cast<uint8_t>(cp); out[o++] = static_cast<uint8_t>(cp >> 8);
    }
    return o;
}

uint16_t getport(uint32_t ip, uint16_t pm, uint32_t prog, uint32_t vers, uint32_t ms)
{
    uint8_t a[16];
    put32(a, prog); put32(a + 4, vers); put32(a + 8, 17); put32(a + 12, 0);
    int at;
    const int n = call(ip, pm, PROG_PORTMAP, 2, 3, a, 16, at, ms);
    return n >= 4 ? static_cast<uint16_t>(be32(rx + at)) : 0;
}

// One call at a time: the socket, `rx` and the xids are shared, and tasks
// interleave at every yield (a load from the shell task beside the main
// loop's stream reads drained each other's replies: "no READ reply").
bool busy;
struct Lock {
    Lock() { while (busy) coop_yield(); busy = true; }
    ~Lock() { busy = false; }
};

Mount *find(uint32_t ip)
{
    for (Mount &m : mounts) if (m.ok && m.ip == ip) return &m;
    return nullptr;
}
} // namespace

bool mount_locked(uint32_t ip);

bool mount(uint32_t ip)
{
    Lock l;
    return mount_locked(ip);
}

bool mount_locked(uint32_t ip)
{
    if (find(ip)) return true;
    Mount m{};
    m.ip = ip;
    // The standard portmap briefly, then rekordbox's (the reference's connect_any).
    uint16_t pm = kPortmapPlayer;
    m.mountd = getport(ip, pm, PROG_MOUNT, 1, 400);
    if (!m.mountd) { pm = kPortmapRekordbox; m.mountd = getport(ip, pm, PROG_MOUNT, 1, 1000); }
    if (m.mountd) m.nfsd = getport(ip, pm, PROG_NFS, 2, 1000);
    if (!m.mountd || !m.nfsd) { con_printf("nfsc: %u.%u.%u.%u serves no NFS\n", ip & 255, ip >> 8 & 255, ip >> 16 & 255, ip >> 24); return false; }
    uint8_t name[16], a[32];
    const int nl = wide("/C/", 3, name, sizeof name);
    int at;
    const int n = call(ip, m.mountd, PROG_MOUNT, 1, 1, a, opaque(a, name, nl), at);
    if (n < 36 || be32(rx + at)) { con_printf("nfsc: MNT refused\n"); return false; }
    memcpy(m.root.b, rx + at + 4, 32);
    m.ok = true;
    mounts[next_mount] = m;
    next_mount = (next_mount + 1) % 4;
    con_printf("nfsc: mounted %u.%u.%u.%u (portmap %u, mountd %u, nfsd %u)\n", ip & 255, ip >> 8 & 255, ip >> 16 & 255, ip >> 24, pm, m.mountd, m.nfsd);
    return true;
}

bool lookup(uint32_t ip, const char *path, Fh &fh, uint32_t &size)
{
    Lock l;
    const Mount *mp = mount_locked(ip) ? find(ip) : nullptr;
    if (!mp) return false;
    const Mount &m = *mp;
    fh = m.root; size = 0;
    for (const char *p = path; *p;) {
        while (*p == '/') p++;
        const char *e = p;
        while (*e && *e != '/') e++;
        if (e == p) break;
        uint8_t a[32 + 4 + 520], w[512];
        memcpy(a, fh.b, 32);
        const int wl = wide(p, static_cast<int>(e - p), w, sizeof w);
        int at;
        const int n = call(ip, m.nfsd, PROG_NFS, 2, 4, a, 32 + opaque(a + 32, w, wl), at);
        if (n < 4 + 32 + 68 || be32(rx + at)) return false;
        memcpy(fh.b, rx + at + 4, 32);
        size = be32(rx + at + 36 + 20);               // fattr's size, its 6th word
        p = e;
    }
    return true;
}

int read(uint32_t ip, const Fh &fh, uint32_t off, void *dst, uint32_t n)
{
    Lock l;
    const Mount *m = find(ip);
    if ((!m && (!mount_locked(ip) || !(m = find(ip)))) || !open_sock()) return -1;
    if (!n) return 0;
    uint8_t *out = static_cast<uint8_t *>(dst);
    const int blocks = static_cast<int>((n + kChunk - 1) / kChunk);
    struct Fly { uint32_t xid, t, seq; int block, tries; } fly[kWindow];
    // READs in flight, per server: one more a clean round trip, halved at a
    // loss. FreeDJ's ESP deck queues ~6 datagrams and drops the rest of a
    // burst; a PC or a CDJ takes the whole window.
    static struct { uint32_t ip; int w; int32_t srtt, rttvar; } wins[4];
    int wi = 0;
    while (wi < 4 && wins[wi].ip && wins[wi].ip != ip) wi++;
    if (wi == 4) wi = 0;
    if (wins[wi].ip != ip) { wins[wi].ip = ip; wins[wi].w = 2; wins[wi].srtt = 0; wins[wi].rttvar = 0; }
    int &window = wins[wi].w;
    int32_t &srtt = wins[wi].srtt, &rttvar = wins[wi].rttvar;   // its round trip, smoothed (RFC 6298), us
    int clean = 0;                                    // replies since the window last grew
    int foreign = 0, unknown = 0;                     // replies from elsewhere / to no READ in flight (diagnostics)
    uint32_t seq = 0, answered = 0;                    // sends so far; the latest-sent READ answered (its seq + 1)
    int nfly = 0, next = 0, done = 0, eof_block = blocks;
    uint32_t total = 0;
    int resent = 0;
    static bool got[1024];
    if (blocks > 1024) return -1;                     // 1 MB a call at most
    memset(got, 0, static_cast<size_t>(blocks));
    while (udp_recv(sock, rx, sizeof rx, nullptr, nullptr) >= 0) {}
    auto send = [&](int block, int tries) {
        uint8_t msg[40 + 44];
        const uint32_t x = ++xid;
        header(msg, x, PROG_NFS, 2, 6);
        const uint32_t at = static_cast<uint32_t>(block) * kChunk, want = n - at < kChunk ? n - at : kChunk;
        memcpy(msg + 40, fh.b, 32); put32(msg + 72, off + at); put32(msg + 76, want); put32(msg + 80, want);
        udp_send(sock, ip, net16(m->nfsd), msg, sizeof msg);
        fly[nfly++] = Fly{x, tmu_us(), seq++, block, tries};
    };
    const uint32_t start = tmu_us();
    // A READ is resent at once when four sent after it have been answered
    // (the server answers in order, in well under a millisecond, so one
    // passed over is lost), else after 50 ms, doubling a try up to the
    // reference's 400 ms. The deck's link is half duplex, and its frames
    // meet "transmit retry over" (16 collisions) about once in 80: with the
    // reference's flat 400 ms, nearly every 64 KB read lost one of its last
    // blocks (no later ones to show it) and took 409 ms, and a 24-bit FLAC
    // played at a quarter speed. A needless resend costs a duplicate reply,
    // which is ignored.
    // The timer is the server's own round trip (RFC 6298: srtt + 4 rttvar,
    // 20 ms to 2 s), doubling a try: FreeDJ's ESP deck reads its SD card for
    // each READ and answers a queue of them one by one, later than a fixed
    // 50 ms, and resending those only added to its queue.
    auto overdue = [&](const Fly &f, uint32_t now) {
        int32_t base = srtt ? srtt + 4 * rttvar : 50000;
        if (base < 20000) base = 20000;
        if (base > 2000000) base = 2000000;
        const int32_t rto = base << (f.tries < 3 ? f.tries : 3);
        return static_cast<int32_t>(now - f.t) >= rto || answered > f.seq + 4;
    };
    while (done < eof_block) {
        while (next < eof_block && nfly < window) send(next++, 0);
        uint32_t from;
        const int r = udp_recv(sock, rx, sizeof rx, &from, nullptr);
        bool late = false;
        if (r < 0) late = true;
        else for (int i = 0; i < nfly && !late; i++) late = answered > fly[i].seq + 4;
        if (late) {
            const uint32_t now = tmu_us();
            for (int i = 0; i < nfly; i++) {
                // Signed: a READ resent earlier in this pass was stamped after `now`
                // (unsigned, it looked 71 minutes late and burned all its tries at once).
                if (!overdue(fly[i], now)) continue;
                const Fly f = fly[i];
                fly[i] = fly[--nfly]; i--;
                if (f.tries >= 8) {
                    con_printf("nfsc: no READ reply at %u (%d of %d blocks, %d in flight, window %d; %d from elsewhere, %d unmatched)\n",
                               static_cast<unsigned>(off + f.block * kChunk), done, eof_block, nfly + 1, window, foreign, unknown);
                    net_diag(ip); return -1;
                }
                stat_resent++; resent++;
                if (window > 2) window /= 2;
                clean = 0;
                send(f.block, f.tries + 1);
            }
            if (now - start > 20000000u) return -1;
            if (r < 0) { coop_yield(); continue; }
        }
        if (r < 8 || from != ip) { foreign++; continue; }
        int k = -1;
        for (int i = 0; i < nfly; i++) if (fly[i].xid == be32(rx)) { k = i; break; }
        if (k < 0) { unknown++; continue; }            // an old or resent one's twin
        if (++clean >= window && window < kWindow) { window++; clean = 0; }
        const int block = fly[k].block;
        if (fly[k].seq + 1 > answered) answered = fly[k].seq + 1;
        if (!fly[k].tries) {                          // a clean sample (Karn: never a resent one's)
            const int32_t rtt = static_cast<int32_t>(tmu_us() - fly[k].t);
            if (!srtt) { srtt = rtt; rttvar = rtt / 2; }
            else { const int32_t e = srtt > rtt ? srtt - rtt : rtt - srtt; rttvar += (e - rttvar) / 4; srtt += (rtt - srtt) / 8; }
        }
        fly[k] = fly[--nfly];
        const int b = body(rx, r);
        if (b < 0 || b + 4 + 68 + 4 > r || be32(rx + b)) {
            con_printf("nfsc: READ at %u refused (status %d)\n", static_cast<unsigned>(off), b < 0 ? -1 : static_cast<int>(be32(rx + b)));
            return -1;
        }
        const uint32_t dl = be32(rx + b + 4 + 68), at = static_cast<uint32_t>(block) * kChunk;
        const uint32_t want = n - at < kChunk ? n - at : kChunk, take = dl < want ? dl : want;
        if (static_cast<uint32_t>(r - (b + 76)) < take) return -1;
        memcpy(out + at, rx + b + 76, take);
        if (!got[block]) { got[block] = true; done++; total += take; }
        if (take < want && block + 1 < eof_block) {   // the file ends in this block: nothing past it
            eof_block = block + 1;
            done = 0; for (int i = 0; i < eof_block; i++) done += got[i];
        }
    }
    stat_bytes += total;
    stat_window = window; stat_srtt = srtt;
    const uint32_t took = (tmu_us() - start) / 1000;
    if (resent && took > 1000) {                      // a slow read: say why
        con_printf("nfsc: %u bytes at %u took %u ms, %d resent\n", static_cast<unsigned>(total), static_cast<unsigned>(off),
                   static_cast<unsigned>(took), resent);
        net_diag(ip);
    }
    return static_cast<int>(total);
}

void stats(uint32_t &bytes, uint32_t &resent) { bytes = stat_bytes; resent = stat_resent; }
void window_info(int &window, int &srtt_us) { window = stat_window; srtt_us = stat_srtt; }
} // namespace nfsc
