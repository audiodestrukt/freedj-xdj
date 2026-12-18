// RTP L24 out (main/aes67.h).
#include "aes67.h"
#include "con.h"
#include "dsp.h"
#include "net_hw.h"
#include "prolink.h"
#include "tmu.h"
#include <stdio.h>
#include <string.h>

namespace aes67 {
namespace {
uint16_t player_port();
constexpr int kFrames = 192;                     // 4.35 ms a packet at kRate
constexpr uint32_t kRate = 44100;                // the DAC's, as engine.cpp
constexpr int kFifo = 8192;                      // frames tapped, not yet sent (a power of two)
int16_t fifo[2 * kFifo];
uint32_t fifo_w, fifo_r;                         // frame counts, free-running
// The one destination: the shell's `aes67 <ip> [port]` (no lease), or a
// listener's ODAS request on UDP 5002 (below), held for a lease it renews.
uint32_t dst;                                    // network order; 0 = nobody: the stream is off
uint16_t dport;                                  // 0: by player number (player_port())
int64_t expires;                                 // tmu_us64(); 0 = no lease (the shell's)
int sock = -1, rsock = -1;                       // sending (from 5004), and the requests' (5002)
bool on;                                         // a destination: the stream runs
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
    if (udp_send(sock, dst, __builtin_bswap16(dport ? dport : player_port()), p, sizeof p) < 0) failed++;
    packets++;
    seq++;
    sent += kFrames;
}

void ipstr(char *b, int n, uint32_t ip, uint16_t port)
{
    snprintf(b, n, "%u.%u.%u.%u:%u%s", ip & 255, ip >> 8 & 255, ip >> 16 & 255, ip >> 24,
             port ? port : player_port(), port ? "" : " (by player number)");
}

// The stream to ip:port from now (lease_us 0: no lease). A switch keeps the
// fifo, sequence and RTP clock going: only where it goes changes, and the
// new listener locks on from its first packet.
void take(uint32_t ip, uint16_t port, int64_t lease_us, const char *who)
{
    char b[48];
    ipstr(b, sizeof b, ip, port);
    if (!on) {
        if (sock < 0 && (sock = udp_open()) >= 0) udp_bind(sock, __builtin_bswap16(5004));   // from 5004, as AES67 devices send
        if (sock < 0) { con_printf("aes67: no socket\n"); return; }
        fifo_r = fifo_w;
        sent = dac_frames();
        packets = silent = failed = 0;
        con_printf("aes67: L24/%u/2 to %s, %d frames a packet (%s)\n", kRate, b, kFrames, who);
    } else if (ip != dst || port != dport) {
        con_printf("aes67: now to %s (%s)\n", b, who);
    }
    dst = ip; dport = port;
    expires = lease_us ? tmu_us64() + lease_us : 0;
    on = true;
}

void stop(const char *why)
{
    if (on) con_printf("aes67: stopped (%s) after %u packets (%u silent, %u not sent)\n", why, packets, silent, failed);
    on = false;
    dst = 0; dport = 0; expires = 0;
}

// An ODAS request (Overdeck's stream_req.rs), 12 bytes to our port 5002:
//   0-3 "ODAS", 4 version 1, 5 kind, 6-7 port (BE; 0 by player number),
//   8-9 lease in seconds (BE), 10 player number (ours, or not for us), 11 0.
// "Me" is the sender. kind 2 take: the stream is mine, whoever had it.
// 1 keep: from the holder, renew; from anyone else, take it only if nobody
// holds it (so two mixers don't pull it back and forth). 0 stop: from the
// holder only. A lease that runs out stops it (service()).
void requests()
{
    if (rsock < 0) {
        static bool tried;
        if (tried) return;
        tried = true;
        if ((rsock = udp_open()) < 0 || udp_bind(rsock, __builtin_bswap16(5002))) { con_printf("aes67: no socket for requests on 5002\n"); rsock = -1; return; }
    }
    uint8_t m[64];
    uint32_t ip;
    uint16_t from;
    for (int n; (n = udp_recv(rsock, m, sizeof m, &ip, &from)) >= 0;) {
        if (n < 12 || memcmp(m, "ODAS", 4) || m[4] != 1) continue;
        if (!prolink::player() || m[10] != prolink::player()) continue;
        const uint16_t port = static_cast<uint16_t>(m[6] << 8 | m[7]);
        uint32_t lease = static_cast<uint32_t>(m[8] << 8 | m[9]);
        if (lease > 60) lease = 60;
        if (!lease) lease = 6;
        const int64_t lease_us = static_cast<int64_t>(lease) * 1000000;
        const bool holder = on && ip == dst && port == dport;
        char b[48];
        switch (m[5]) {
        case 2:                                          // take
            take(ip, port, lease_us, "taken");
            break;
        case 1:                                          // keep
            if (holder) { if (expires) expires = tmu_us64() + lease_us; }
            else if (!on) take(ip, port, lease_us, "free, asked");
            else {
                static uint32_t told;                    // the same refusal once, not every 2 s
                if (told != ip) { told = ip; ipstr(b, sizeof b, ip, port); con_printf("aes67: %s asks, the stream is held: ignored\n", b); }
            }
            break;
        case 0:                                          // stop
            if (holder) stop("its listener asked");
            break;
        }
    }
}
} // namespace

bool running() { return on; }

void start(uint32_t ip, uint16_t port)
{
    if (!ip) { stop("off"); return; }
    take(ip, port, 0, "shell");                          // a take with no lease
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
    requests();
    if (on && expires && tmu_us64() >= expires) stop("lease over");
    if (!on) return;
    static uint16_t lastPort;
    if (lastPort != player_port()) {                  // the player number changed: a by-number port follows it
        if (lastPort && !dport) con_printf("aes67: player %u, now port %u\n", prolink::player(), player_port());
        lastPort = player_port();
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
