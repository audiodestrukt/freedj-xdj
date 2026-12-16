// A USB shell for FreeDJ on the SH7724 decks, on the HID interface stock
// enumerated before the takeover (host/xdj_takeover.py). The PC never sees
// the takeover: the function controller (BOARD_SHELL_USB_BASE: USB0 on the
// XDJ-1000MK2, USB1 on the XDJ-700) keeps its address and pipes, so FreeDJ
// only serves the data pipes, polled from the main loop: commands arrive on pipe 6 (EP6 OUT, read through D1FIFO as
// stock and host/payloads/fastload.c do), replies leave on pipe 7 (EP7 IN,
// written through CFIFO). No control transfers: stock answered those.
//
// One command per 64-byte report, text ending in CR, stock-shell style
// (arguments in hex, then the two-letter command); every reply ends in CRLF:
//   ?V              "FREEDJ"
//   a,nBR           n+1 bytes from a, as hex pairs          (stock's BR)
//   aRL / aRW       a 32 / 16-bit read: "xxxxxxxx" / "xxxx"
//   a,vLW / a,vWW   a 32 / 16-bit write                     (stock's LW)
//   aDR / a,vDW     a word of the XDJ's DSP memory, read / written
//   ?C              up to 60 bytes of console output, '\n' sent as '|'
//   a,nFL           fast load: the next reports carry n bytes for a, 64 a
//                   report; the reply is "FL hhhhhhhh", checksum.c's hash
//   ip,portAE       RTP L24 audio out to ip (hex a.b.c.d), port; ip 0 stops
//   aGO             jump to a (never returns): with host/payloads/takeover.c,
//                   a new image without a power cycle
// The console (SCIF0) is mirrored into a ring here by scif.c's hidshell_tap.
#include "hidshell.h"
#include "board.h"
#include "panel.h"
#include "engine.h"
#include "aes67.h"
#include <stdint.h>

namespace hidshell {
namespace {
// Writing an OC address-array entry (32 KB: 4 ways of 256 32-byte lines,
// 0xF4000000 | way << 13 | line << 5) with V = 0 writes the line back first
// if it is dirty.
__attribute__((noinline)) void oc_flush()
{
    for (uint32_t w = 0; w < 4; w++)
        for (uint32_t l = 0; l < 256; l++)
            *reinterpret_cast<volatile uint32_t *>(0xF4000000u | w << 13 | l << 5) = 0;
}

constexpr uint32_t kUsb = BOARD_SHELL_USB_BASE;
inline volatile uint16_t &r16(uint32_t o) { return *reinterpret_cast<volatile uint16_t *>(kUsb + o); }
inline volatile uint32_t &d1fifo() { return *reinterpret_cast<volatile uint32_t *>(kUsb + 0x120); }
inline volatile uint32_t &cfifo() { return *reinterpret_cast<volatile uint32_t *>(kUsb + 0x14); }
constexpr uint32_t CFIFOSEL = 0x20, CFIFOCTR = 0x22, D1FIFOSEL = 0x2C, D1FIFOCTR = 0x2E, BRDYSTS = 0x46,
                   PIPE7CTR = 0x70 + 2 * 6;
constexpr uint16_t FRDY = 0x2000, BCLR = 0x4000, PIPE6 = 1u << 6;

char ring[16384];
uint32_t ring_head, ring_tail;          // head: next write; tail: next read

// One OUT report into buf (16 words), or 0 if none is waiting.
int rx(uint32_t *buf)
{
    if (!(r16(BRDYSTS) & PIPE6)) return 0;
    r16(BRDYSTS) = static_cast<uint16_t>(~PIPE6);
    r16(D1FIFOSEL) = 0x0806;                        // pipe 6, 32-bit (stock's)
    uint16_t ctr = 0;
    for (int i = 0; i < 100000 && !((ctr = r16(D1FIFOCTR)) & FRDY); i++) {}
    if (!(ctr & FRDY)) return 0;
    const int n = ctr & 0xFFF;
    if (n == 0) { r16(D1FIFOCTR) = BCLR; return 0; }
    for (int i = 0; i < (n + 3) / 4 && i < 16; i++) buf[i] = d1fifo();
    return n;
}

// One 64-byte IN report; waits (bounded) for the pipe's buffer to be free.
bool tx(const char *s, int len)
{
    uint32_t w[16] = {};
    char *b = reinterpret_cast<char *>(w);
    for (int i = 0; i < len && i < 64; i++) b[i] = s[i];
    r16(CFIFOSEL) = 0x0807;                         // pipe 7, 32-bit
    for (int i = 0; i < 10000 && (r16(CFIFOSEL) & 0xF) != 7; i++) {}
    uint16_t ctr = 0;
    for (int i = 0; i < 2000000 && !((ctr = r16(CFIFOCTR)) & FRDY); i++) {}
    if (!(ctr & FRDY)) return false;                // the host isn't reading
    for (int i = 0; i < 16; i++) cfifo() = w[i];    // a full packet sends itself
    r16(PIPE7CTR) = 1;                              // PID = BUF
    return true;
}

void reply(const char *s)
{
    char b[64];
    int n = 0;
    while (*s && n < 62) b[n++] = *s++;
    b[n++] = '\r'; b[n++] = '\n';
    tx(b, n);
}

int hexval(char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; }

// "a,b,cXX": up to three hex arguments; returns how many.
int args(const char *s, int len, uint32_t *v)
{
    int n = 0, any = 0;
    v[0] = v[1] = v[2] = 0;
    for (int i = 0; i < len; i++) {
        if (s[i] == ',') { if (n < 2) n++; any = 1; continue; }
        const int h = hexval(s[i]);
        if (h < 0) break;
        v[n] = v[n] << 4 | static_cast<uint32_t>(h);
        any = 1;
    }
    return any ? n + 1 : 0;
}

char *hex(char *p, uint32_t v, int digits)
{
    for (int i = digits - 1; i >= 0; i--) *p++ = "0123456789abcdef"[(v >> (4 * i)) & 15];
    return p;
}

void fast_load(uint32_t addr, uint32_t n)
{
    volatile uint32_t *dst = reinterpret_cast<volatile uint32_t *>(addr);
    uint32_t got = 0, buf[16];
    int idle = 0;
    while (got < n && idle < 3000000) {
        const int k = rx(buf);
        if (k <= 0) { idle++; continue; }
        idle = 0;
        const uint32_t want = n - got < 64 ? n - got : 64;
        for (uint32_t i = 0; i < want / 4; i++) dst[got / 4 + i] = buf[i];
        got += want;
    }
    uint32_t h = 0;
    for (uint32_t i = 0; i < got / 4; i++) h = ((h << 5) | (h >> 27)) + (dst[i] ^ i);
    char r[32] = "FL ";
    *hex(r + 3, got == n ? h : 0xFFFFFFFFu, 8) = 0;
    reply(r);
}

void command(const char *s, int len)
{
    while (len && (s[len - 1] == '\r' || s[len - 1] == '\n' || s[len - 1] == 0)) len--;
    if (len >= 2 && s[0] == '?' && s[1] == 'V') { reply("FREEDJ"); return; }
    if (len >= 2 && s[0] == '$') { reply(""); return; }
    if (len >= 2 && s[0] == '?' && s[1] == 'C') {
        char b[64];
        int n = 0;
        while (n < 60 && ring_tail != ring_head) {
            const char c = ring[ring_tail++ % sizeof ring];
            b[n++] = c == '\n' ? '|' : c == '\r' ? ' ' : c;
        }
        b[n] = 0;
        reply(b);
        return;
    }
    if (len < 3) { reply("?"); return; }
    const char c0 = s[len - 2], c1 = s[len - 1];
    uint32_t v[3];
    const int na = args(s, len - 2, v);
    char r[64], *p = r;
    if (c0 == 'B' && c1 == 'R' && na >= 1) {
        const uint32_t n = (na >= 2 ? v[1] : 0) + 1;
        for (uint32_t i = 0; i < n && i < 20; i++) {
            p = hex(p, *reinterpret_cast<volatile uint8_t *>(v[0] + i), 2);
            *p++ = ' ';
        }
        *p = 0; reply(r);
    } else if (c0 == 'R' && c1 == 'L' && na >= 1) {
        *hex(r, *reinterpret_cast<volatile uint32_t *>(v[0] & ~3u), 8) = 0; reply(r);
    } else if (c0 == 'R' && c1 == 'W' && na >= 1) {
        *hex(r, *reinterpret_cast<volatile uint16_t *>(v[0] & ~1u), 4) = 0; reply(r);
#if defined(BOARD_SH7724)
    } else if (c0 == 'D' && c1 == 'R' && na >= 1) {
        // A word of the DSP's memory, through the host port in one go
        // (HPIA then HPID: as two LW/RL commands the main loop's own DSP
        // traffic moved HPIA in between).
        *(volatile uint32_t *)0xB8040000u = v[0] & ~3u;
        *hex(r, *(volatile uint32_t *)0xB80C0000u, 8) = 0; reply(r);
    } else if (c0 == 'D' && c1 == 'W' && na >= 2) {
        *(volatile uint32_t *)0xB8040000u = v[0] & ~3u;
        *(volatile uint32_t *)0xB80C0000u = v[1]; reply("");
#endif
    } else if (c0 == 'L' && c1 == 'W' && na >= 2) {
        *reinterpret_cast<volatile uint32_t *>(v[0] & ~3u) = v[1]; reply("");
    } else if (c0 == 'P' && c1 == 'S' && na >= 3) {
        // A byte of the frame sent to the panel: index, value, mask (main/panel.h).
        if (v[0] < static_cast<uint32_t>(cdj::kPayload)) { cdj::force_val[v[0]] = static_cast<uint8_t>(v[1]); cdj::force_mask[v[0]] = static_cast<uint8_t>(v[2]); }
        reply("");
    } else if (c0 == 'B' && c1 == 'W' && na >= 2) {
        // A byte: the SH7724's port data registers (PxDR) take 8-bit writes only.
        *reinterpret_cast<volatile uint8_t *>(v[0]) = static_cast<uint8_t>(v[1]); reply("");
    } else if (c0 == 'W' && c1 == 'W' && na >= 2) {
        *reinterpret_cast<volatile uint16_t *>(v[0] & ~1u) = static_cast<uint16_t>(v[1]); reply("");
    } else if (c0 == 'F' && c1 == 'L' && na >= 2) {
        reply("FL go");
        fast_load(v[0], v[1] & ~3u);
    } else if (c0 == 'E' && c1 == 'V' && na >= 1) {
        // A deck event, as a control would send it: "type,flags,delta EV".
        // flags bit 0 = pressed, bits 8.. = position x 1000; delta: int16.
        deck::Event e;
        e.type = static_cast<deck::Type>(v[0]);
        e.pressed = v[1] & 1;
        e.position = static_cast<float>(v[1] >> 8) / 1000.0f;
        e.delta = static_cast<int16_t>(v[2] & 0xFFFF);
        engine::apply(e);
        reply("EV");
    } else if (c0 == 'A' && c1 == 'E' && na >= 1) {
        // RTP audio out (main/aes67.h): "ip,port AE", ip as hex a.b.c.d
        // (c0a84440 = 192.168.68.64); 0 stops. No port: by player number.
        const uint32_t ip = (v[0] >> 24 & 255) | (v[0] >> 8 & 0xFF00) | (v[0] << 8 & 0xFF0000) | v[0] << 24;
        aes67::start(ip, static_cast<uint16_t>(na >= 2 ? v[1] : 0));
        reply("AE");
    } else if (c0 == 'G' && c1 == 'O' && na >= 1) {
        reply("GO");
        for (volatile int i = 0; i < 200000; i++) {}      // let the reply leave
        // We run with a copy-back operand cache: write every dirty line back
        // and drop it, or one could land later over what the jump target
        // copies into DRAM. Run from P2, as cache-array access wants.
        reinterpret_cast<void (*)()>(reinterpret_cast<uint32_t>(&oc_flush) | 0xA0000000u)();
        reinterpret_cast<void (*)()>(v[0])();
    } else {
        reply("?");
    }
}
} // namespace

void service()
{
    uint32_t buf[16];
    for (int k = 0; k < 8; k++) {                   // a few commands per pass
        const int n = rx(buf);
        if (n <= 0) return;
        command(reinterpret_cast<const char *>(buf), n);
    }
}
} // namespace hidshell

extern "C" void hidshell_tap(char c)
{
    using namespace hidshell;
    if (ring_head - ring_tail >= sizeof ring) ring_tail++;   // full: drop the oldest
    ring[ring_head++ % sizeof ring] = c;
}
