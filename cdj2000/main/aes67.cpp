// RTP L24 out (main/aes67.h).
#include "aes67.h"
#include "con.h"
#include "dsp.h"
#include "net_hw.h"
#include "prolink.h"
#include <string.h>

namespace aes67 {
namespace {
constexpr int kFrames = 192;                     // 4.35 ms a packet at kRate
constexpr uint32_t kRate = 44100;                // the DAC's, as engine.cpp
constexpr int kFifo = 8192;                      // frames tapped, not yet sent (a power of two)
int16_t fifo[2 * kFifo];
uint32_t fifo_w, fifo_r;                         // frame counts, free-running
uint32_t dst;
uint16_t dport;
bool by_player;                                  // no port given: 5002 + 2 x the player number
int sock = -1;
bool on;
uint32_t sent;                                   // frames sent: the RTP timestamp
uint16_t seq;
uint32_t packets, silent, failed;

uint32_t dac_frames() { return dsp::halves() * 16; }

// Each player its own port, as freedj-overdeck's net_input = "auto" listens
// (its config.rs player_port): player 1 on 5004, 2 on 5006, ...
uint16_t player_port() { const uint8_t n = prolink::player(); return static_cast<uint16_t>(5002 + 2 * (n ? n : 1)); }

void send(const int16_t *lr)                     // kFrames frames, or silence when null
{
    static uint8_t p[12 + kFrames * 6];
    p[0] = 0x80; p[1] = 96;
    p[2] = static_cast<uint8_t>(seq >> 8); p[3] = static_cast<uint8_t>(seq);
    p[4] = static_cast<uint8_t>(sent >> 24); p[5] = static_cast<uint8_t>(sent >> 16);
    p[6] = static_cast<uint8_t>(sent >> 8); p[7] = static_cast<uint8_t>(sent);
    p[8] = 0x46; p[9] = 0x44; p[10] = 0x4A; p[11] = 0x01;      // SSRC "FDJ\1"
    uint8_t *o = p + 12;
    if (lr) {
        for (int i = 0; i < 2 * kFrames; i++) {             // 16 bits to 24, big-endian
            const uint16_t s = static_cast<uint16_t>(lr[i]);
            *o++ = static_cast<uint8_t>(s >> 8); *o++ = static_cast<uint8_t>(s); *o++ = 0;
        }
    } else {
        memset(o, 0, kFrames * 6);
        silent++;
    }
    if (udp_send(sock, dst, __builtin_bswap16(dport), p, sizeof p) < 0) failed++;
    packets++;
    seq++;
    sent += kFrames;
}
} // namespace

bool running() { return on; }

void start(uint32_t ip, uint16_t port)
{
    if (!ip) {
        if (on) con_printf("aes67: stopped after %u packets (%u silent, %u not sent)\n", packets, silent, failed);
        on = false;
        return;
    }
    if (sock < 0 && (sock = udp_open()) >= 0) udp_bind(sock, __builtin_bswap16(5004));   // from 5004, as AES67 devices send
    if (sock < 0) { con_printf("aes67: no socket\n"); return; }
    dst = ip;
    by_player = !port;
    dport = port ? port : player_port();
    fifo_r = fifo_w;
    sent = dac_frames();
    packets = silent = failed = 0;
    on = true;
    con_printf("aes67: L24/%u/2 to %u.%u.%u.%u:%u%s, %d frames a packet\n",
               kRate, ip & 255, ip >> 8 & 255, ip >> 16 & 255, ip >> 24, dport, by_player ? " (by player number)" : "", kFrames);
}

void tap(const int16_t *lr, int frames)
{
    if (!on) return;
    if (fifo_w - fifo_r + frames > kFifo) return;          // service fell behind: drop rather than wrap
    for (int i = 0; i < frames; i++) {
        const uint32_t k = (fifo_w + i) & (kFifo - 1);
        fifo[2 * k] = lr[2 * i]; fifo[2 * k + 1] = lr[2 * i + 1];
    }
    fifo_w += frames;
}

void service()
{
    if (!on) return;
    if (by_player && dport != player_port()) {        // the player number changed: its port follows
        dport = player_port();
        con_printf("aes67: player %u, now to port %u\n", prolink::player(), dport);
    }
    static int16_t pkt[2 * kFrames];
    while (fifo_w - fifo_r >= kFrames) {
        for (int i = 0; i < kFrames; i++) {
            const uint32_t k = (fifo_r + i) & (kFifo - 1);
            pkt[2 * i] = fifo[2 * k]; pkt[2 * i + 1] = fifo[2 * k + 1];
        }
        fifo_r += kFrames;
        send(pkt);
    }
    // Nothing going to the DAC: it plays silence, and so do we, on its clock.
    const uint32_t dac = dac_frames();
    for (int n = 0; static_cast<int32_t>(dac - (sent + kFrames)) >= 0 && n < 16; n++) send(nullptr);
    if (static_cast<int32_t>(dac - sent) > static_cast<int32_t>(kRate)) sent = dac;   // a second's stall: catch the clock up, don't burst
    static uint32_t last;
    if (packets - last >= 250 * 5) {                       // every ~5 s
        last = packets;
        con_printf("aes67: %u packets, %u silent, %u not sent\n", packets, silent, failed);
    }
}
} // namespace aes67
