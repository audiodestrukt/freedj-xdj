// Ethernet and a minimal IPv4/UDP stack for the CDJ-2000 main board.
//
// The E-DMAC (Renesas SH7763 manual, E-DMAC and EtherC chapters) walks
// rings of 16-byte descriptors in memory: word 0 is status (TACT/RACT = the
// controller owns it, TDLE/RDLE = last in the ring, TFP/RFP = frame
// position), word 1 the buffer length (high half; RD1's low half is the
// received length), word 2 the buffer's physical address.  The rings and
// buffers are used through the uncached P2 alias: no cache maintenance.
#include "net_hw.h"
#include "board.h"
#include "net.h"            // freedj-esp's net:: interface (p4/deck/main)
#include <string.h>
#include "tmu.h"
#include "con.h"
#include <stdlib.h>

namespace {
// ── E-DMAC + EtherC ──
constexpr uint32_t kEth = BOARD_ETH_BASE;
inline volatile uint32_t &reg(uint32_t o) { return *reinterpret_cast<volatile uint32_t *>(kEth + o); }
constexpr uint32_t EDMR = 0x000, EDTRR = 0x008, EDRRR = 0x010, TDLAR = 0x018, RDLAR = 0x020, EESR = 0x028,
                   FDR = 0x050, RMCR = 0x058, ECMR = 0x100, RFLR = 0x108, ECSR = 0x110, PSR = 0x128,
                   MAHR = 0x1C0, MALR = 0x1C8;
constexpr uint32_t ACT = 0x80000000u, DLE = 0x40000000u, FP1 = 0x20000000u, FP0 = 0x10000000u;
constexpr int kTx = 8, kRx = 64, kBuf = 1536;   // kRx: a burst of NFS READ replies (nfsc keeps 24 in flight) fits
struct alignas(16) Desc { volatile uint32_t d0, d1, d2, pad; };
alignas(32) Desc txd_[kTx], rxd_[kRx];
alignas(32) uint8_t txb_[kTx][kBuf], rxb_[kRx][kBuf];
// The DMA's memory through the uncached P2 alias: coherent with the E-DMAC
// whether or not the image runs cached (the XDJ runs at cached P1).
template <class T> T &uncached(T &x) { return *reinterpret_cast<T *>(reinterpret_cast<uint32_t>(&x) | 0xA0000000u); }
Desc (&txd)[kTx] = uncached(txd_);
Desc (&rxd)[kRx] = uncached(rxd_);
uint8_t (&txb)[kTx][kBuf] = uncached(txb_);
uint8_t (&rxb)[kRx][kBuf] = uncached(rxb_);
int tx_i, rx_i;
uint8_t our_mac[6];
inline uint32_t phys(const void *p) { return reinterpret_cast<uint32_t>(p) & 0x1FFFFFFFu; }

uint32_t tx_full, tx_err, tx_errbits;                               // frames a full ring dropped; frames the MAC failed (TFE)

void eth_send(const uint8_t *f, int len)
{
    Desc &d = txd[tx_i];
    for (int spin = 0; d.d0 & ACT; spin++) if (spin > 1000000) { tx_full++; return; }     // ring full: drop
    if (d.d0 & (1u << 27)) { tx_err++; tx_errbits |= d.d0 & 0x07FFFFFFu; }   // TFS: which (EESR's bits)                    // TFE: the last frame sent from here failed
    if (len < 60) { memset(txb[tx_i] + len, 0, 60 - len); }
    memcpy(txb[tx_i], f, len);
    d.d1 = static_cast<uint32_t>(len < 60 ? 60 : len) << 16;
    d.d0 = ACT | FP1 | FP0 | (tx_i == kTx - 1 ? DLE : 0);
    reg(EDTRR) = 1;
    tx_i = (tx_i + 1) % kTx;
}

// ── IPv4 ──
uint32_t our_ip, our_mask;                      // network byte order
struct ArpEntry { uint32_t ip; uint8_t mac[6]; };
ArpEntry arp[16];
int arp_next;
const uint8_t kBcast[6] = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff};

inline uint16_t be16(const uint8_t *p) { return static_cast<uint16_t>(p[0] << 8 | p[1]); }
inline void put16(uint8_t *p, uint16_t v) { p[0] = v >> 8; p[1] = v & 0xff; }
inline uint32_t ld32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }   // stays in network order

void arp_learn(uint32_t ip, const uint8_t *mac)
{
    if (!ip || ip == 0xFFFFFFFFu) return;
    for (auto &e : arp) if (e.ip == ip) { memcpy(e.mac, mac, 6); return; }
    arp[arp_next].ip = ip;
    memcpy(arp[arp_next].mac, mac, 6);
    arp_next = (arp_next + 1) % 16;
}

void arp_send(uint16_t op, const uint8_t *tha, uint32_t tip)
{
    uint8_t f[42];
    memcpy(f, op == 1 ? kBcast : tha, 6);
    memcpy(f + 6, our_mac, 6);
    put16(f + 12, 0x0806);
    put16(f + 14, 1); put16(f + 16, 0x0800); f[18] = 6; f[19] = 4; put16(f + 20, op);
    memcpy(f + 22, our_mac, 6); memcpy(f + 28, &our_ip, 4);
    memset(f + 32, 0, 6); if (op == 2) memcpy(f + 32, tha, 6);
    memcpy(f + 38, &tip, 4);
    eth_send(f, 42);
}

uint16_t csum(const uint8_t *p, int n, uint32_t sum = 0)
{
    for (int i = 0; i + 1 < n; i += 2) sum += be16(p + i);
    if (n & 1) sum += static_cast<uint32_t>(p[n - 1]) << 8;
    while (sum >> 16) sum = (sum & 0xffff) + (sum >> 16);
    return static_cast<uint16_t>(~sum);
}

// ── UDP sockets ──
// kQueue: a player's NFS client keeps 32 READs in flight (freedj-3000's
// WINDOW); a shorter queue dropped most of them, and each drop cost the
// client a timeout.
constexpr int kSockets = 8, kQueue = 40, kDgram = 1200, kMaxUdp = 33 * 1024;
struct Dgram { uint32_t ip; uint32_t t_us; uint16_t port; uint16_t len; uint8_t data[kDgram]; };
// A socket that asks (udp_big) also takes datagrams up to kBig: an NFS
// READ's 8 KB reply, reassembled from its IP fragments.
constexpr int kBig = 9 * 1024, kBigQueue = 16;
struct BigDgram { uint32_t ip; uint32_t t_us; uint16_t port; uint16_t len; uint8_t data[kBig]; };
struct Sock { bool open; uint16_t port; Dgram q[kQueue]; int head, count; BigDgram *bq; int bhead, bcount; };
Sock socks[kSockets];
uint32_t udp_dropped;                               // datagrams a full queue turned away
uint16_t next_ephemeral = 0xC000;

void udp_in(const uint8_t *ip, const uint8_t *u, int ulen)
{
    const uint16_t dport = static_cast<uint16_t>(u[2] << 8 | u[3]);
    const int n = be16(u + 4) - 8;
    if (n < 0 || n + 8 > ulen) return;
    for (auto &s : socks) {
        if (!s.open || s.port != __builtin_bswap16(dport)) continue;
        if (n > kDgram && s.bq) {                       // a big one, to a socket that takes them
            if (s.bcount == kBigQueue || n > kBig) { udp_dropped++; return; }
            BigDgram &b = s.bq[(s.bhead + s.bcount) % kBigQueue];
            b.ip = ld32(ip + 12); b.t_us = tmu_us(); memcpy(&b.port, u, 2);
            b.len = static_cast<uint16_t>(n); memcpy(b.data, u + 8, n);
            s.bcount++;
            return;
        }
        if (s.count == kQueue) { udp_dropped++; return; }  // full: drop, as a socket would
        Dgram &d = s.q[(s.head + s.count) % kQueue];
        d.ip = ld32(ip + 12);
        d.t_us = tmu_us();
        memcpy(&d.port, u, 2);
        d.len = static_cast<uint16_t>(n > kDgram ? kDgram : n);
        memcpy(d.data, u + 8, d.len);
        s.count++;
        return;
    }
}

// A connection attempt to a port nobody listens on: a reset (RFC 9293 §3.10.7.1,
// a closed port), so a peer learns at once instead of waiting out its
// connect timeout.
void tcp_reset(const uint8_t *f, const uint8_t *ip, const uint8_t *t, int tlen)
{
    if (tlen < 20 || !our_ip || ld32(ip + 16) != our_ip) return;
    const uint8_t flags = t[13];
    if (flags & 0x04) return;                           // never answer a reset
    const uint32_t seq = static_cast<uint32_t>(t[4]) << 24 | t[5] << 16 | t[6] << 8 | t[7];
    const uint32_t ack = static_cast<uint32_t>(t[8]) << 24 | t[9] << 16 | t[10] << 8 | t[11];
    const int hl = (t[12] >> 4) * 4, data = tlen - hl;
    uint8_t o[54];
    memcpy(o, f + 6, 6); memcpy(o + 6, our_mac, 6); put16(o + 12, 0x0800);
    uint8_t *oi = o + 14, *ot = oi + 20;
    oi[0] = 0x45; oi[1] = 0; put16(oi + 2, 40); put16(oi + 4, 0); put16(oi + 6, 0x4000); oi[8] = 64; oi[9] = 6; put16(oi + 10, 0);
    memcpy(oi + 12, &our_ip, 4); memcpy(oi + 16, ip + 12, 4);
    put16(oi + 10, csum(oi, 20));
    memcpy(ot, t + 2, 2); memcpy(ot + 2, t, 2);
    uint32_t oseq = 0, oack = 0;
    uint8_t ofl;
    if (flags & 0x10) { oseq = ack; ofl = 0x04; }       // ACK set: RST with its ack as our seq
    else { oack = seq + static_cast<uint32_t>(data) + ((flags & 0x02) ? 1 : 0) + ((flags & 0x01) ? 1 : 0); ofl = 0x14; }   // RST|ACK
    for (int i = 0; i < 4; i++) { ot[4 + i] = static_cast<uint8_t>(oseq >> (24 - 8 * i)); ot[8 + i] = static_cast<uint8_t>(oack >> (24 - 8 * i)); }
    ot[12] = 5 << 4; ot[13] = ofl; put16(ot + 14, 0); put16(ot + 16, 0); put16(ot + 18, 0);
    const uint32_t ps = be16(oi + 12) + be16(oi + 14) + be16(oi + 16) + be16(oi + 18) + 6 + 20;
    put16(ot + 16, csum(ot, 20, ps));
    eth_send(o, 54);
}


// ── TCP: our servers' connections, and our own to a peer's (dbclient) ──
// Few connections, all from peers on the segment: no congestion control, a
// fixed retransmission timeout that backs off, go-back-N from the oldest
// unacknowledged byte, out-of-order segments dropped (the peer resends).
constexpr int kTcpConns = 6, kTcpListen = 4, kTcpRx = 4096, kTcpTx = 96 * 1024, kTcpMss = 1460;
constexpr uint8_t FIN = 0x01, SYN = 0x02, RST = 0x04, PSH = 0x08, ACK = 0x10;
enum class TcpSt : uint8_t { Free, SynRcvd, Open, SynSent };
struct TcpConn {
    TcpSt st;
    bool accepted, fin_in, closing, fin_sent, failed;   // failed: our connect refused or unanswered
    uint32_t ip; uint16_t lport, rport; uint8_t mac[6];
    uint32_t iss, snd_una, snd_nxt, rcv_nxt;
    uint16_t wnd, mss;
    uint32_t t_sent, rto, t_heard;
    int rx_head, rx_n, tx_head, tx_n;               // tx: tx_n bytes from snd_una, a ring from tx_head
    uint8_t rx[kTcpRx];
    uint8_t tx[kTcpTx];
};
TcpConn tcp[kTcpConns];
uint16_t tcp_ports[kTcpListen];

inline uint32_t ld32be(const uint8_t *p) { return static_cast<uint32_t>(p[0]) << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
inline void put32(uint8_t *p, uint32_t v) { p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v; }
inline bool seq_lt(uint32_t a, uint32_t b) { return static_cast<int32_t>(a - b) < 0; }

// One segment: `len` bytes of the send buffer from `off` past snd_una.
void tcp_out(TcpConn &c, uint32_t seq, uint8_t flags, int off, int len)
{
    static uint8_t f[14 + 20 + 24 + kTcpMss];
    const int opt = (flags & SYN) ? 4 : 0, tl = 20 + opt + len;
    memcpy(f, c.mac, 6); memcpy(f + 6, our_mac, 6); put16(f + 12, 0x0800);
    uint8_t *ip = f + 14, *t = ip + 20;
    ip[0] = 0x45; ip[1] = 0; put16(ip + 2, static_cast<uint16_t>(20 + tl)); put16(ip + 4, 0); put16(ip + 6, 0x4000);
    ip[8] = 64; ip[9] = 6; put16(ip + 10, 0);
    memcpy(ip + 12, &our_ip, 4); memcpy(ip + 16, &c.ip, 4);
    put16(ip + 10, csum(ip, 20));
    put16(t, c.lport); put16(t + 2, c.rport); put32(t + 4, seq); put32(t + 8, c.rcv_nxt);
    t[12] = static_cast<uint8_t>((20 + opt) / 4 << 4); t[13] = flags;
    const int space = kTcpRx - c.rx_n;
    put16(t + 14, static_cast<uint16_t>(space > 0xFFFF ? 0xFFFF : space)); put16(t + 16, 0); put16(t + 18, 0);
    if (opt) { t[20] = 2; t[21] = 4; put16(t + 22, kTcpMss); }
    for (int i = 0; i < len; i++) t[20 + opt + i] = c.tx[(c.tx_head + off + i) % kTcpTx];
    const uint32_t ps = be16(ip + 12) + be16(ip + 14) + be16(ip + 16) + be16(ip + 18) + 6 + tl;
    put16(t + 16, csum(t, tl, ps));
    eth_send(f, 34 + tl);
}

// Send what the window allows, and the FIN once the buffer is out.
void tcp_push(TcpConn &c)
{
    if (c.st != TcpSt::Open) return;
    const uint32_t now = tmu_us();
    for (;;) {
        const int flight = static_cast<int>(c.snd_nxt - c.snd_una) - (c.fin_sent ? 1 : 0);
        const int avail = c.tx_n - flight, room = static_cast<int>(c.wnd) - flight;
        int n = avail < room ? avail : room;
        if (n > c.mss) n = c.mss;
        if (n <= 0) break;
        if (c.snd_nxt == c.snd_una) c.t_sent = now;    // the timer runs from the oldest segment out
        tcp_out(c, c.snd_nxt, ACK | PSH, flight, n);
        c.snd_nxt += static_cast<uint32_t>(n);
    }
    if (c.closing && !c.fin_sent && c.tx_n == static_cast<int>(c.snd_nxt - c.snd_una)) {
        if (c.snd_nxt == c.snd_una) c.t_sent = now;
        tcp_out(c, c.snd_nxt, ACK | FIN, 0, 0);
        c.snd_nxt++;
        c.fin_sent = true;
    }
}

void tcp_in(const uint8_t *f, const uint8_t *ip, const uint8_t *t, int tlen)
{
    if (tlen < 20 || !our_ip || ld32(ip + 16) != our_ip) return;
    const uint32_t src = ld32(ip + 12);
    const uint16_t sport = be16(t), dport = be16(t + 2);
    const uint32_t seq = ld32be(t + 4), ack = ld32be(t + 8);
    const uint8_t flags = t[13];
    const int hl = (t[12] >> 4) * 4, len = tlen - hl;
    if (hl < 20 || len < 0) return;
    TcpConn *c = nullptr;
    for (auto &k : tcp) if (k.st != TcpSt::Free && k.ip == src && k.rport == sport && k.lport == dport) { c = &k; break; }
    if (!c) {
        bool listening = false;
        for (uint16_t p : tcp_ports) listening |= p && p == dport;
        if (!listening || (flags & (SYN | ACK | RST)) != SYN) { tcp_reset(f, ip, t, tlen); return; }
        for (auto &k : tcp) if (k.st == TcpSt::Free) { c = &k; break; }
        if (!c) { tcp_reset(f, ip, t, tlen); return; }     // all busy: refuse
        *c = TcpConn{};
        c->st = TcpSt::SynRcvd;
        c->ip = src; c->lport = dport; c->rport = sport; memcpy(c->mac, f + 6, 6);
        c->iss = tmu_us() * 2654435761u;
        c->snd_una = c->iss; c->snd_nxt = c->iss + 1;
        c->rcv_nxt = seq + 1;
        c->mss = 536;
        for (int o = 20; o + 1 < hl; ) {                   // the peer's MSS
            const uint8_t k = t[o];
            if (k == 0) break;
            if (k == 1) { o++; continue; }
            if (k == 2 && o + 4 <= hl) { const uint16_t m = be16(t + o + 2); c->mss = m < kTcpMss ? m : kTcpMss; }
            if (t[o + 1] < 2) break;
            o += t[o + 1];
        }
        c->wnd = be16(t + 14);
        c->rto = 300000; c->t_sent = c->t_heard = tmu_us();
        tcp_out(*c, c->iss, SYN | ACK, 0, 0);
        return;
    }
    c->t_heard = tmu_us();
    if (c->st == TcpSt::SynSent) {                          // our connect: the peer's SYN-ACK, or its refusal
        if ((flags & RST) && (flags & ACK) && ack == c->iss + 1) { c->failed = true; c->st = TcpSt::Free; return; }
        if ((flags & ACK) && ack != c->iss + 1 && !(flags & RST)) {
            // An ACK for something else: the peer still holds a connection on
            // these ports (ours from before a reboot). A reset (seq = its ack,
            // RFC 9293 3.10.7.3) clears it; our next SYN then opens.
            tcp_reset(f, ip, t, tlen);
            return;
        }
        if ((flags & (SYN | ACK)) != (SYN | ACK) || ack != c->iss + 1) return;
        c->rcv_nxt = seq + 1;
        c->snd_una = ack;
        for (int o = 20; o + 1 < hl; ) {                   // the peer's MSS
            const uint8_t k = t[o];
            if (k == 0) break;
            if (k == 1) { o++; continue; }
            if (k == 2 && o + 4 <= hl) { const uint16_t m = be16(t + o + 2); c->mss = m < kTcpMss ? m : kTcpMss; }
            if (t[o + 1] < 2) break;
            o += t[o + 1];
        }
        c->wnd = be16(t + 14);
        c->st = TcpSt::Open;
        c->rto = 300000;
        tcp_out(*c, c->snd_nxt, ACK, 0, 0);
        tcp_push(*c);
        return;
    }
    if (flags & RST) { c->st = TcpSt::Free; return; }
    if (flags & SYN) {                                      // its SYN again: our SYN-ACK was lost
        if (c->st == TcpSt::SynRcvd) tcp_out(*c, c->iss, SYN | ACK, 0, 0);
        return;
    }
    if (!(flags & ACK)) return;
    if (c->st == TcpSt::SynRcvd) {
        if (ack != c->iss + 1) return;
        c->st = TcpSt::Open;
        c->snd_una = ack;
    }
    c->wnd = be16(t + 14);
    if (seq_lt(c->snd_una, ack) && !seq_lt(c->snd_nxt, ack)) {   // new data acknowledged
        int n = static_cast<int>(ack - c->snd_una);
        if (c->fin_sent && ack == c->snd_nxt) n--;          // our FIN is not in the buffer
        if (n > c->tx_n) n = c->tx_n;
        c->tx_head = (c->tx_head + n) % kTcpTx; c->tx_n -= n;
        c->snd_una = ack;
        c->rto = 300000; c->t_sent = tmu_us();
    }
    bool answer = false;
    if (len > 0) {
        answer = true;
        if (seq == c->rcv_nxt && !c->fin_in) {
            const int take = len < kTcpRx - c->rx_n ? len : kTcpRx - c->rx_n;
            for (int i = 0; i < take; i++) c->rx[(c->rx_head + c->rx_n + i) % kTcpRx] = t[hl + i];
            c->rx_n += take; c->rcv_nxt += static_cast<uint32_t>(take);
            if (take < len) { tcp_out(*c, c->snd_nxt, ACK, 0, 0); tcp_push(*c); return; }   // full: the peer resends the rest
        }
    }
    if ((flags & FIN) && seq + static_cast<uint32_t>(len) == c->rcv_nxt && !c->fin_in) {
        c->fin_in = true; c->rcv_nxt++; answer = true;
    }
    if (c->fin_sent && c->fin_in && c->snd_una == c->snd_nxt) {   // both sides done
        if (answer) tcp_out(*c, c->snd_nxt, ACK, 0, 0);
        c->st = TcpSt::Free;
        return;
    }
    const uint32_t before = c->snd_nxt;
    tcp_push(*c);
    if (answer && c->snd_nxt == before) tcp_out(*c, c->snd_nxt, ACK, 0, 0);   // nothing went out to carry the ACK
}

// Retransmission and the end of idle or abandoned connections.
void tcp_tick()
{
    const uint32_t now = tmu_us();
    for (auto &c : tcp) {
        if (c.st == TcpSt::Free) continue;
        // Silent a minute, or closed by us, all acknowledged, and its FIN
        // not come in 5 s: free the slot.
        const bool ours_done = c.fin_sent && c.snd_una == c.snd_nxt;
        if (now - c.t_heard > 60000000u || (ours_done && now - c.t_heard > 5000000u)) { c.st = TcpSt::Free; continue; }
        if (c.snd_nxt != c.snd_una && now - c.t_sent > c.rto) {
            c.rto = c.rto < 1500000 ? c.rto * 2 : 3000000;
            c.t_sent = now;
            if (c.st == TcpSt::SynRcvd) { tcp_out(c, c.iss, SYN | ACK, 0, 0); continue; }
            if (c.st == TcpSt::SynSent) {                   // our SYN again; give up after ~5 s
                if (now - c.t_heard > 5000000u) { c.failed = true; c.st = TcpSt::Free; continue; }
                tcp_out(c, c.iss, SYN, 0, 0);
                continue;
            }
            c.snd_nxt = c.snd_una;                          // go back to the oldest unacknowledged byte
            c.fin_sent = false;
            tcp_push(c);
        }
    }
}


// ── DHCP (RFC 2131), as a player does it ──
// A link-local address is ours from the start (a cable straight to another
// player, or the emulator's segment: no server anywhere). DHCP runs beside
// it; once a server leases us an address it replaces the link-local one, and
// the lease is renewed at half time. A NAK or a lease run out goes back to
// link-local and starts over.
enum class Dhcp : uint8_t { Discover, Request, Bound };
Dhcp dhcp_state;
uint32_t dhcp_xid, dhcp_offer, dhcp_server, dhcp_ll_ip;   // offered / server / our link-local (network order)
uint32_t dhcp_next_us, dhcp_renew_us, dhcp_expire_us;     // tmu_us() times
int dhcp_tries;
uint32_t dhcp_retry_s;                                     // between renewals once due
bool dhcp_have;                                            // a lease is in use

void dhcp_send(uint8_t type)
{
    static uint8_t f[14 + 20 + 8 + 300];
    memset(f, 0, sizeof f);
    memcpy(f, kBcast, 6); memcpy(f + 6, our_mac, 6); put16(f + 12, 0x0800);
    uint8_t *ip = f + 14, *u = ip + 20, *b = u + 8;
    b[0] = 1; b[1] = 1; b[2] = 6;                               // BOOTREQUEST, Ethernet
    memcpy(b + 4, &dhcp_xid, 4);
    put16(b + 10, 0x8000);                                      // replies broadcast: we have no address to take them on
    if (type == 3 && dhcp_have) memcpy(b + 12, &our_ip, 4);     // ciaddr while renewing
    memcpy(b + 28, our_mac, 6);
    uint8_t *o = b + 236;
    *o++ = 99; *o++ = 130; *o++ = 83; *o++ = 99;                // the magic cookie
    *o++ = 53; *o++ = 1; *o++ = type;
    *o++ = 61; *o++ = 7; *o++ = 1; memcpy(o, our_mac, 6); o += 6;    // client id: hardware type and MAC
    static const char host[] = BOARD_NAME;
    *o++ = 12; *o++ = sizeof host - 1; memcpy(o, host, sizeof host - 1); o += sizeof host - 1;
    if (type == 3 && !dhcp_have) {                              // selecting: the offer and its server
        *o++ = 50; *o++ = 4; memcpy(o, &dhcp_offer, 4); o += 4;
        *o++ = 54; *o++ = 4; memcpy(o, &dhcp_server, 4); o += 4;
    }
    *o++ = 55; *o++ = 3; *o++ = 1; *o++ = 3; *o++ = 51;         // ask for: mask, router, lease time
    *o++ = 255;
    int blen = static_cast<int>(o - b);
    if (blen < 300) blen = 300;                                 // BOOTP's minimum
    put16(u, 68); put16(u + 2, 67); put16(u + 4, static_cast<uint16_t>(8 + blen)); put16(u + 6, 0);
    ip[0] = 0x45; put16(ip + 2, static_cast<uint16_t>(20 + 8 + blen)); ip[8] = 64; ip[9] = 17;
    if (dhcp_have) memcpy(ip + 12, &our_ip, 4);                 // else 0.0.0.0
    memset(ip + 16, 0xff, 4);
    put16(ip + 10, csum(ip, 20));
    eth_send(f, 14 + 20 + 8 + blen);
}

void dhcp_start(uint32_t now)
{
    dhcp_state = Dhcp::Discover;
    dhcp_xid = now ^ (static_cast<uint32_t>(our_mac[4]) << 24 | static_cast<uint32_t>(our_mac[5]) << 16);
    dhcp_tries = 0;
    dhcp_next_us = now;
}

void dhcp_drop()                                                // back to link-local
{
    if (dhcp_have) con_printf("dhcp: lease gone, back to link-local\n");
    dhcp_have = false;
    our_ip = dhcp_ll_ip;
    const uint8_t m[4] = {255, 255, 0, 0};
    memcpy(&our_mask, m, 4);
    arp_send(1, kBcast, our_ip);
}

void dhcp_in(const uint8_t *b, int n)
{
    if (n < 240 || b[0] != 2 || memcmp(b + 4, &dhcp_xid, 4) || memcmp(b + 28, our_mac, 6)) return;
    if (b[236] != 99 || b[237] != 130 || b[238] != 83 || b[239] != 99) return;
    uint8_t type = 0;
    uint32_t mask = 0, server = 0, lease = 0;
    for (int i = 240; i < n && b[i] != 255;) {
        if (b[i] == 0) { i++; continue; }
        if (i + 1 >= n || i + 2 + b[i + 1] > n) break;
        const uint8_t opt = b[i], len = b[i + 1];
        const uint8_t *v = b + i + 2;
        if (opt == 53 && len >= 1) type = v[0];
        else if (opt == 1 && len >= 4) memcpy(&mask, v, 4);
        else if (opt == 54 && len >= 4) memcpy(&server, v, 4);
        else if (opt == 51 && len >= 4) lease = static_cast<uint32_t>(v[0]) << 24 | v[1] << 16 | v[2] << 8 | v[3];
        i += 2 + len;
    }
    const uint32_t now = tmu_us();
    if (type == 2 && dhcp_state == Dhcp::Discover) {            // OFFER: take the first
        memcpy(&dhcp_offer, b + 16, 4);
        dhcp_server = server;
        dhcp_state = Dhcp::Request;
        dhcp_tries = 0;
        dhcp_next_us = now;
    } else if (type == 5 && dhcp_state != Dhcp::Discover) {     // ACK
        uint32_t yi; memcpy(&yi, b + 16, 4);
        if (!yi) return;
        const bool news = !dhcp_have || yi != our_ip;
        our_ip = yi;
        if (mask) our_mask = mask;
        else { const uint8_t m[4] = {255, 255, 255, 0}; memcpy(&our_mask, m, 4); }
        if (server) dhcp_server = server;
        dhcp_have = true;
        dhcp_state = Dhcp::Bound;
        if (!lease) lease = 3600;
        // Times are compared as signed differences of tmu_us(), so they must
        // stay under 2^31 us (~35 min) ahead: renew by 20 min, give up 15 min
        // after that. Renewing early is harmless, and the lease is only given
        // up early if the server has also stopped answering.
        const uint32_t renew = lease / 2 < 1200 ? lease / 2 : 1200;
        const uint32_t expire = lease < renew + 900 ? lease : renew + 900;
        dhcp_renew_us = now + renew * 1000000u;
        dhcp_expire_us = now + expire * 1000000u;
        dhcp_retry_s = (expire - renew) / 4 ? ((expire - renew) / 4 < 30 ? (expire - renew) / 4 : 30) : 1;
        dhcp_tries = 0;
        if (news) {
            const uint8_t *a = reinterpret_cast<const uint8_t *>(&our_ip), *m = reinterpret_cast<const uint8_t *>(&our_mask);
            con_printf("dhcp: %u.%u.%u.%u/%u.%u.%u.%u, lease %u s\n", a[0], a[1], a[2], a[3], m[0], m[1], m[2], m[3], static_cast<unsigned>(lease));
            arp_send(1, kBcast, our_ip);                        // announce it (gratuitous ARP)
        }
    } else if (type == 6 && dhcp_state != Dhcp::Discover) {     // NAK
        con_printf("dhcp: refused\n");
        dhcp_drop();
        dhcp_start(now);
    }
}

void dhcp_tick()
{
    const uint32_t now = tmu_us();
    switch (dhcp_state) {
    case Dhcp::Discover:
    case Dhcp::Request:
        if (static_cast<int32_t>(now - dhcp_next_us) < 0) return;
        if (dhcp_state == Dhcp::Request && dhcp_tries >= 4) { dhcp_start(now); return; }   // no ACK: from the top
        dhcp_send(dhcp_state == Dhcp::Discover ? 1 : 3);
        dhcp_tries++;
        // 2, 4, 8, then every 16 s while discovering; 2 s between requests.
        dhcp_next_us = now + (dhcp_state == Dhcp::Request ? 2u : (dhcp_tries < 4 ? 1u << dhcp_tries : 16u)) * 1000000u;
        return;
    case Dhcp::Bound:
        if (static_cast<int32_t>(now - dhcp_expire_us) >= 0) {  // the server never answered our renewals
            dhcp_drop();
            dhcp_start(now);
        } else if (static_cast<int32_t>(now - dhcp_renew_us) >= 0) {
            dhcp_send(3);                                       // renew (ciaddr set, broadcast)
            dhcp_renew_us = now + dhcp_retry_s * 1000000u;      // and again until an ACK moves it on
        }
        return;
    }
}

// IP reassembly (RFC 791), for the UDP datagrams a big-datagram socket
// takes: a few at a time, each up to kBig, given up after a second.
struct Frag { bool used; uint32_t src, t_us; uint16_t id; uint8_t hdr[20]; uint8_t data[kBig + 8]; int got, total; };
Frag frags[4];
uint32_t frag_lost;                                     // datagrams whose fragments never all came

void frag_in(const uint8_t *ip, int ihl, int tot)
{
    const uint16_t fo = be16(ip + 6);
    const int off = (fo & 0x1FFF) * 8, n = tot - ihl;
    const bool more = fo & 0x2000;
    const uint32_t src = ld32(ip + 12), now = tmu_us();
    const uint16_t id = be16(ip + 4);
    if (ip[9] != 17 || n <= 0 || off + n > kBig + 8) return;
    Frag *fr = nullptr;
    for (auto &x : frags) if (x.used && x.src == src && x.id == id) fr = &x;
    if (!fr) {
        for (auto &x : frags) if (x.used && now - x.t_us > 1000000u) { x.used = false; frag_lost++; }   // stale
        for (auto &x : frags) if (!x.used) { fr = &x; break; }
        if (!fr) { Frag *old = &frags[0]; for (auto &x : frags) if (static_cast<int32_t>(x.t_us - old->t_us) < 0) old = &x; fr = old; frag_lost++; }
        fr->used = true; fr->src = src; fr->id = id; fr->t_us = now; fr->got = 0; fr->total = -1;
    }
    if (off == 0) memcpy(fr->hdr, ip, 20);
    memcpy(fr->data + off, ip + ihl, n);
    fr->got += n;                                       // fragments don't overlap (a resent one is a new id)
    if (!more) fr->total = off + n;
    if (fr->total < 0 || fr->got < fr->total) return;
    fr->used = false;
    if (fr->got != fr->total) return;
    udp_in(fr->hdr, fr->data, fr->total);
}

void frame_in(const uint8_t *f, int len)
{
    if (len < 14) return;
    const uint16_t type = be16(f + 12);
    if (type == 0x0806 && len >= 42 && be16(f + 20) <= 2) {
        uint32_t sip = ld32(f + 28), tip = ld32(f + 38);
        arp_learn(sip, f + 22);
        if (be16(f + 20) == 1 && our_ip && tip == our_ip) arp_send(2, f + 22, sip);
        return;
    }
    if (type != 0x0800 || len < 34) return;
    const uint8_t *ip = f + 14;
    const int ihl = (ip[0] & 15) * 4, tot = be16(ip + 2);
    if ((ip[0] >> 4) != 4 || tot > len - 14) return;
    if (be16(ip + 6) & 0x3FFF) { if (ld32(ip + 16) == our_ip) frag_in(ip, ihl, tot); return; }   // a fragment
    arp_learn(ld32(ip + 12), f + 6);
    if (ip[9] == 17 && tot - ihl >= 8 && be16(ip + ihl + 2) == 68 && be16(ip + ihl) == 67) {   // DHCP, server to client
        dhcp_in(ip + ihl + 8, tot - ihl - 8);
        return;
    }
    if (ip[9] == 17) udp_in(ip, ip + ihl, tot - ihl);
    if (ip[9] == 6) tcp_in(f, ip, ip + ihl, tot - ihl);
}
} // namespace

extern "C" void net_init(const uint8_t mac_in[6])
{
    // The unit's own MAC, where the firmware before us left it in the
    // controller (the XDJ after a takeover); else the one we were given.
    uint8_t mac[6];
    memcpy(mac, mac_in, 6);
#if BOARD_ETH_KEEP_MAC
    {
        const uint32_t h = reg(MAHR), l = reg(MALR) & 0xFFFF;
        if ((h || l) && h != 0xFFFFFFFFu && !(h & 0x01000000u)) {      // set, and not multicast
            const uint8_t m[6] = {static_cast<uint8_t>(h >> 24), static_cast<uint8_t>(h >> 16), static_cast<uint8_t>(h >> 8),
                                  static_cast<uint8_t>(h), static_cast<uint8_t>(l >> 8), static_cast<uint8_t>(l)};
            memcpy(mac, m, 6);
        }
    }
#endif
    memcpy(our_mac, mac, 6);
    // A link-local address from the MAC (RFC 3927's range), as a player on a
    // cable with no DHCP server ends up with. ⚠ No probe for a clash yet.
    const uint8_t a[4] = {169, 254, static_cast<uint8_t>(mac[4] ? mac[4] : 1), static_cast<uint8_t>(mac[5] ? mac[5] : 1)};
    memcpy(&our_ip, a, 4);
    dhcp_ll_ip = our_ip;
    const uint8_t m[4] = {255, 255, 0, 0};
    memcpy(&our_mask, m, 4);

    reg(EDMR) = 1;                                      // software reset
    for (int i = 0; i < 100000 && (reg(EDMR) & 1); i++) {}
    reg(EDMR) = 0x40;                                   // 16-byte descriptors, payload not byte-swapped
    for (int i = 0; i < kTx; i++) { txd[i].d0 = i == kTx - 1 ? DLE : 0; txd[i].d1 = 0; txd[i].d2 = phys(txb[i]); }
    for (int i = 0; i < kRx; i++) { rxd[i].d0 = ACT | (i == kRx - 1 ? DLE : 0); rxd[i].d1 = kBuf << 16; rxd[i].d2 = phys(rxb[i]); }
    tx_i = rx_i = 0;
    reg(TDLAR) = phys(txd);
    reg(RDLAR) = phys(rxd);
    reg(RMCR) = 1;                                      // keep receiving after each frame
#ifdef BOARD_ETH_FDR
    reg(FDR) = BOARD_ETH_FDR;                           // FIFO sizes: the reset leaves them at their smallest
    reg(RFLR) = BOARD_ETH_RFLR;
#endif
    reg(MAHR) = static_cast<uint32_t>(mac[0]) << 24 | mac[1] << 16 | mac[2] << 8 | mac[3];
    reg(MALR) = static_cast<uint32_t>(mac[4]) << 8 | mac[5];
    reg(EESR) = 0xFFFFFFFFu;
    reg(ECSR) = 0xFFFFFFFFu;
    reg(ECMR) = BOARD_ETH_ECMR;                         // board.h: speed and duplex as the PHY has them
    reg(EDRRR) = 1;
    arp_send(1, kBcast, our_ip);                        // announce our address (gratuitous ARP)
    dhcp_start(tmu_us());                               // and ask for a lease beside it
}

uint32_t rx_fifo_over, rx_no_desc, rx_frames;           // EESR RFOF / RDE seen, frames taken

extern "C" void net_poll(void)
{
    const uint32_t ee = reg(EESR);
    if (ee & (1u << 16)) rx_fifo_over++;
    if (ee & (1u << 17)) rx_no_desc++;
    for (int n = 0; n < kRx; n++) {
        Desc &d = rxd[rx_i];
        if (d.d0 & ACT) break;
        frame_in(rxb[rx_i], static_cast<int>(d.d1 & 0xFFFF));
        rx_frames++;
        d.d1 = kBuf << 16;
        d.d0 = ACT | (rx_i == kRx - 1 ? DLE : 0);
        rx_i = (rx_i + 1) % kRx;
    }
    reg(EESR) = 0xFFFFFFFFu;
    reg(EDRRR) = 1;
    dhcp_tick();
    tcp_tick();
}

extern "C" int udp_open(void)
{
    for (int i = 0; i < kSockets; i++) if (!socks[i].open) {
        BigDgram *keep = socks[i].bq;                   // a big queue stays with the slot (no free on the deck)
        socks[i] = Sock{}; socks[i].open = true; socks[i].bq = keep; return i;
    }
    return -1;
}

extern "C" int udp_bind(int s, uint16_t port)
{
    if (s < 0 || s >= kSockets) return -1;
    socks[s].port = port;
    return 0;
}

extern "C" int udp_send(int s, uint32_t dst, uint16_t port, const void *data, int len)
{
    if (s < 0 || s >= kSockets || !our_ip || len > kMaxUdp) return -1;
    if (!socks[s].port) socks[s].port = __builtin_bswap16(next_ephemeral++);
    const uint8_t *mac = nullptr;
    const bool bcast = dst == 0xFFFFFFFFu || (dst | our_mask) == 0xFFFFFFFFu;
    uint8_t mcast[6];
    if (bcast) mac = kBcast;
    else if ((dst & 0xF0) == 0xE0) {                    // multicast: 01:00:5e + the group's low 23 bits (RFC 1112)
        mcast[0] = 0x01; mcast[1] = 0x00; mcast[2] = 0x5E;
        mcast[3] = static_cast<uint8_t>(dst >> 8 & 0x7F); mcast[4] = static_cast<uint8_t>(dst >> 16); mcast[5] = static_cast<uint8_t>(dst >> 24);
        mac = mcast;
    }
    else for (auto &e : arp) if (e.ip == dst) { mac = e.mac; break; }
    if (!mac) { arp_send(1, kBcast, dst); return -1; }  // not resolved yet: ask, drop this one
    // The whole datagram (UDP header + payload), then as many IP fragments
    // as it takes (RFC 791): an NFS READ answers 8 KB or more at once.
    static uint8_t u[8 + kMaxUdp];
    memcpy(u, &socks[s].port, 2); memcpy(u + 2, &port, 2); put16(u + 4, static_cast<uint16_t>(8 + len)); put16(u + 6, 0);
    memcpy(u + 8, data, len);
    // The UDP checksum over the pseudo-header (0 would also be legal on IPv4).
    uint8_t sd[8];
    memcpy(sd, &our_ip, 4); memcpy(sd + 4, &dst, 4);
    const uint32_t ps = be16(sd) + be16(sd + 2) + be16(sd + 4) + be16(sd + 6) + 17 + 8 + len;
    const uint16_t c = csum(u, 8 + len, ps);
    put16(u + 6, c ? c : 0xFFFF);
    static uint8_t f[1514];
    static uint16_t ident;
    const uint16_t id = ident++;
    const int total = 8 + len, per = 1480;              // fragment payloads: multiples of 8
    for (int off = 0; off < total; off += per) {
        const int n = total - off < per ? total - off : per;
        const bool more = off + n < total;
        memcpy(f, mac, 6); memcpy(f + 6, our_mac, 6); put16(f + 12, 0x0800);
        uint8_t *ip = f + 14;
        ip[0] = 0x45; ip[1] = 0; put16(ip + 2, static_cast<uint16_t>(20 + n)); put16(ip + 4, id);
        // DF on a whole datagram, as before; MF and the offset on fragments.
        put16(ip + 6, static_cast<uint16_t>(total <= per ? 0x4000 : (more ? 0x2000 : 0) | off / 8));
        ip[8] = 64; ip[9] = 17; put16(ip + 10, 0);
        memcpy(ip + 12, &our_ip, 4); memcpy(ip + 16, &dst, 4);
        put16(ip + 10, csum(ip, 20));
        memcpy(ip + 20, u + off, n);
        eth_send(f, 34 + n);
    }
    return len;
}

extern "C" int udp_big(int s)
{
    if (s < 0 || s >= kSockets) return -1;
    if (!socks[s].bq) socks[s].bq = static_cast<BigDgram *>(malloc(sizeof(BigDgram) * kBigQueue));
    socks[s].bhead = socks[s].bcount = 0;
    return socks[s].bq ? 0 : -1;
}

extern "C" int udp_recv(int s, void *buf, int max, uint32_t *ip, uint16_t *port)
{
    if (s < 0 || s >= kSockets) return -1;
    Sock &k = socks[s];
    if (k.bcount) {                                     // a big one waiting: it first (order doesn't matter to its user)
        BigDgram &b = k.bq[k.bhead];
        const int n = b.len < max ? b.len : max;
        memcpy(buf, b.data, n);
        if (ip) *ip = b.ip;
        if (port) *port = b.port;
        k.bhead = (k.bhead + 1) % kBigQueue;
        k.bcount--;
        return n;
    }
    if (!k.count) return -1;
    Dgram &d = k.q[k.head];
    const int n = d.len < max ? d.len : max;
    memcpy(buf, d.data, n);
    if (ip) *ip = d.ip;
    if (port) *port = d.port;
    k.head = (k.head + 1) % kQueue;
    k.count--;
    return n;
}

extern "C" int tcp_listen(uint16_t port)
{
    for (uint16_t &p : tcp_ports) if (!p || p == port) { p = port; return 0; }
    return -1;
}

// A connection of ours to ip:port (ip as the stack keeps it, network order in
// memory). The peer's MAC must be known (ARP): until it is, -1, and a request
// is sent; try again shortly. tcp_state says when it opens.
extern "C" int tcp_connect(uint32_t ip, uint16_t port)
{
    const uint8_t *mac = nullptr;
    for (auto &e : arp) if (e.ip == ip) { mac = e.mac; break; }
    if (!mac) { arp_send(1, kBcast, ip); return -1; }
    static uint16_t next_port = 0;
    if (!next_port) next_port = static_cast<uint16_t>(49152 + (tmu_us() * 2654435761u >> 20) % 15000);   // not the last boot's ports
    for (int i = 0; i < kTcpConns; i++) {
        TcpConn &c = tcp[i];
        if (c.st != TcpSt::Free) continue;
        c = TcpConn{};
        c.st = TcpSt::SynSent;
        c.accepted = true;                              // never handed to tcp_accept
        c.ip = ip; c.rport = port; memcpy(c.mac, mac, 6);
        c.lport = next_port; next_port = next_port >= 65000 ? 49152 : next_port + 1;
        c.iss = tmu_us() * 2654435761u;
        c.snd_una = c.iss; c.snd_nxt = c.iss + 1;
        c.mss = 536; c.wnd = 1;
        c.rto = 300000; c.t_sent = c.t_heard = tmu_us();
        tcp_out(c, c.iss, SYN, 0, 0);
        return i;
    }
    return -2;                                          // all slots busy
}

// 1 open, 0 still connecting, -1 refused, failed or gone.
extern "C" int tcp_state(int i)
{
    if (i < 0 || i >= kTcpConns) return -1;
    const TcpConn &c = tcp[i];
    return c.st == TcpSt::Open ? 1 : c.st == TcpSt::SynSent ? 0 : -1;
}

extern "C" int tcp_accept(uint16_t port)
{
    for (int i = 0; i < kTcpConns; i++)
        if (tcp[i].st == TcpSt::Open && !tcp[i].accepted && tcp[i].lport == port) { tcp[i].accepted = true; return i; }
    return -1;
}

extern "C" int tcp_recv(int i, void *buf, int max)
{
    if (i < 0 || i >= kTcpConns || tcp[i].st == TcpSt::Free) return -1;
    TcpConn &c = tcp[i];
    if (!c.rx_n) return c.fin_in ? -1 : 0;
    const bool was_full = c.rx_n == kTcpRx;
    const int n = c.rx_n < max ? c.rx_n : max;
    uint8_t *b = static_cast<uint8_t *>(buf);
    for (int k = 0; k < n; k++) b[k] = c.rx[(c.rx_head + k) % kTcpRx];
    c.rx_head = (c.rx_head + n) % kTcpRx; c.rx_n -= n;
    if (was_full && c.st == TcpSt::Open) tcp_out(c, c.snd_nxt, ACK, 0, 0);   // the window opens again
    return n;
}

extern "C" int tcp_send(int i, const void *data, int len)
{
    if (i < 0 || i >= kTcpConns || tcp[i].st != TcpSt::Open || tcp[i].closing) return -1;
    TcpConn &c = tcp[i];
    const int n = len < kTcpTx - c.tx_n ? len : kTcpTx - c.tx_n;
    const uint8_t *d = static_cast<const uint8_t *>(data);
    for (int k = 0; k < n; k++) c.tx[(c.tx_head + c.tx_n + k) % kTcpTx] = d[k];
    c.tx_n += n;
    tcp_push(c);
    return n;
}

extern "C" int tcp_unsent(int i)
{
    return i < 0 || i >= kTcpConns || tcp[i].st == TcpSt::Free ? 0 : tcp[i].tx_n;
}

extern "C" void tcp_close(int i)
{
    if (i < 0 || i >= kTcpConns || tcp[i].st == TcpSt::Free) return;
    TcpConn &c = tcp[i];
    if (c.st == TcpSt::SynRcvd || c.st == TcpSt::SynSent) { c.st = TcpSt::Free; return; }
    c.closing = true;
    tcp_push(c);                                        // the slot frees when both FINs are acknowledged (tcp_in), or idles out
}

extern "C" uint32_t udp_drops(void) { return udp_dropped; }

// Why a peer isn't heard (nfsc prints it when a READ gives up).
extern "C" void net_diag(uint32_t ip)
{
    bool known = false;
    for (auto &e : arp) if (e.ip == ip) known = true;
    int act = 0;
    for (int i = 0; i < kTx; i++) act += (txd[i].d0 & ACT) ? 1 : 0;
    int queued = 0;
    for (auto &k : socks) if (k.open) queued += k.count;
    con_printf("net: arp %s, tx busy %d/%d, queued %d, udp dropped %u, rx %u frames, fifo over %u, no desc %u; tx full %u, err %u (TFS %x)\n", known ? "known" : "MISSING", act, kTx,
               queued, static_cast<unsigned>(udp_dropped), static_cast<unsigned>(rx_frames), static_cast<unsigned>(rx_fifo_over), static_cast<unsigned>(rx_no_desc),
               static_cast<unsigned>(tx_full), static_cast<unsigned>(tx_err), static_cast<unsigned>(tx_errbits));
}
extern "C" uint32_t udp_age_us(int s)
{
    return s >= 0 && s < kSockets && socks[s].count ? tmu_us() - socks[s].q[socks[s].head].t_us : 0;
}

extern "C" int udp_ready(int s) { return s >= 0 && s < kSockets && socks[s].count > 0; }

// freedj-esp's net:: (p4/deck/main/net.h) on this stack.
namespace net {
void begin() {}
uint32_t ip() { return our_ip; }
uint32_t netmask() { return our_mask; }
void mac(uint8_t out[6]) { memcpy(out, our_mac, 6); }
bool linkUp() { return BOARD_ETH_LMON_LOW ? !(reg(PSR) & 1) : (reg(PSR) & 1); }   // LMON's sense is per board (board.h)
} // namespace net
