// The XDJ-1000MK2's DSP (a TI C6747) from the main board: boot our program
// (dsp/audio_c6747.s) through its host port (UHPI) and feed it PCM.  See
// docs/audio.md.
//
// The host port sits on the SH7724's area 6 (CS6, 0x18000000; 0xB8000000
// uncached), four 32-bit registers 256 KB apart: HPIC, HPIA (the DSP address
// of the next data access), HPID with HPIA moving on by 4 after each access,
// HPID with HPIA left alone.  The bus is 16 bits wide, so a write to HPIC
// carries its half-word twice.  To start the DSP: our program into L2, its
// entry in the boot word (0x11800000), then DSPINT.  As cdj-nxs2-qemu's
// board model and TI's UHPI guide (SPRUFL8) have it.
#include "dsp.h"
#include "tmu.h"
#include "con.h"
#include <string.h>
#include <stdio.h>

extern "C" const uint8_t dsp_image[], dsp_image_end[];   // build/dsp_c6747.bin (main/dsp_blob.S)
extern "C" const uint8_t dsp_monitor[], dsp_monitor_end[];   // build/dsp_monitor.bin

namespace dsp {
namespace {
constexpr uint32_t kHpi = 0xB8000000u;          // area 6, P2
volatile uint32_t &hpic() { return *reinterpret_cast<volatile uint32_t *>(kHpi); }
volatile uint32_t &hpia() { return *reinterpret_cast<volatile uint32_t *>(kHpi + 0x40000); }
volatile uint32_t &hpid_inc() { return *reinterpret_cast<volatile uint32_t *>(kHpi + 0x80000); }
volatile uint32_t &hpid() { return *reinterpret_cast<volatile uint32_t *>(kHpi + 0xC0000); }
constexpr uint32_t kHwob = 0x00010001u, kDspint = 0x00020002u;

constexpr uint32_t kBoot = 0x11800000u, kLoad = 0x11818400u, kCtl = 0x11818F00u, kRing = 0x11819000u;
constexpr uint32_t kMonitor = 0x11818000u, kMbox = 0x11818100u;   // dsp/monitor_c6747.s
constexpr uint32_t kMonMagic = 0x4D4A4446u, kStop = 0x504F5453u;  // 'FDJM' (waiting), 'STOP'
constexpr uint32_t kInt15Vec = 0x118001E0u, kStockVecMvkh = 0x006002EAu;   // stock's ISTP + 15 * 32; its MVKH 0xC005 (at +8)
constexpr uint32_t kMagic = 0x314A4446u, kMask = 8191;

uint32_t rd(uint32_t a) { hpia() = a; return hpid(); }
void wr(uint32_t a, uint32_t v) { hpia() = a; hpid() = v; }
} // namespace

// Without our program on the DSP (a deck after a takeover: see boot()),
// nothing on the host port is ours: the words at the control block are
// stock's, changing under us, and the playhead (engine heardMs, from
// queued()) jumped about with them. Then a silent sink stands in: it takes
// 44.1 kHz of frames by the clock, so a deck still plays, scrolls and keeps
// time, just without sound.
namespace {
bool running;
struct Sink {
    int q = 0;                                  // frames queued
    uint64_t played = 0;                        // frames taken
    int64_t at = 0;
    void tick()
    {
        const int64_t now = tmu_us64();
        if (!at) at = now;
        const int64_t n = (now - at) * 44100 / 1000000;
        if (n <= 0) return;
        at += n * 1000000 / 44100;
        played += static_cast<uint64_t>(n);
        q = n >= q ? 0 : q - static_cast<int>(n);
    }
} sink;
constexpr int kSinkFrames = (kMask + 1) / 2 - 1;
} // namespace

namespace {
void load(uint32_t at, const uint8_t *p, uint32_t n)
{
    hpia() = at;
    for (uint32_t i = 0; i < n; i += 4) {
        uint32_t w = 0;
        memcpy(&w, p + i, n - i < 4 ? n - i : 4);
        hpid_inc() = w;
    }
}

bool waitFor(uint32_t a, uint32_t v, int ms)
{
    const int64_t until = tmu_us64() + ms * 1000;
    while (tmu_us64() < until) if (rd(a) == v) return true;
    return false;
}

// Our programs start from a resident monitor (dsp/monitor_c6747.s) at the
// start of the L2 stock leaves unused: it waits in its mailbox for an entry
// address, so a program of ours can be loaded and started again with no
// power cycle (resetting the chip from the host port hangs MAIN's bus).
// To get the monitor waiting:
// - stock's program running (after a takeover; its INT15 vector at
//   0x118001E0 holds MVKH 0xC005 at +8): load the monitor and point
//   INT15's vector at it (MVK/MVKH into B0, B B0, NOP 5); DSPINT, which
//   stock takes as INT15 (INTMUX3 event 0x22), then starts it;
// - our program running ('FDJ1' in its control block): ask it to stop, and
//   it goes back to the monitor;
// - nothing running (the boot ROM: power-on, the emulator): the boot word.
// All of L2 below 0x11818000 is stock's live state: loading over it
// wrecked stock's program and then locked up the host port.
bool monitor()
{
    if (rd(kMbox) == kMonMagic) return true;
    if (rd(kCtl) == kMagic) {
        wr(kCtl + 16, kStop);
        if (waitFor(kMbox, kMonMagic, 200)) return true;
    }
    load(kMonitor, dsp_monitor, static_cast<uint32_t>(dsp_monitor_end - dsp_monitor));
    if (rd(kInt15Vec + 8) == kStockVecMvkh) {
        const uint32_t vec[8] = {
            0x0000002Au | (kMonitor & 0xFFFFu) << 7,   // mvk  .S2 entry, b0
            0x0000006Au | (kMonitor >> 16) << 7,       // mvkh .S2 entry, b0
            0x00000362u,                               // b    .S2 b0
            0x00008000u,                               // nop  5
            0, 0, 0, 0,                                // nop
        };
        hpia() = kInt15Vec;
        for (uint32_t w : vec) hpid_inc() = w;
    } else {
        wr(kBoot, kMonitor);
    }
    hpic() = kHwob | kDspint;
    return waitFor(kMbox, kMonMagic, 500);
}
} // namespace

// How fast the host port moves words, each way (for the stems: pages to
// the DSP, PCM back): 16 KB into the ring and back, its write index left
// alone, so nothing of it plays.
uint32_t portWriteKBs, portReadKBs, portBad;
void measure()
{
    constexpr uint32_t kWords = 4096;
    int64_t t0 = tmu_us64();
    hpia() = kRing;
    for (uint32_t i = 0; i < kWords; i++) hpid_inc() = i;
    const int64_t tw = tmu_us64() - t0;
    t0 = tmu_us64();
    hpia() = kRing;
    uint32_t bad = 0;
    for (uint32_t i = 0; i < kWords; i++) bad += hpid_inc() != i;
    const int64_t tr = tmu_us64() - t0;
    portWriteKBs = static_cast<uint32_t>(16000000 / (tw ? tw : 1));
    portReadKBs = static_cast<uint32_t>(16000000 / (tr ? tr : 1));
    portBad = bad;
}

bool boot()
{
    hpic() = kHwob;                             // half-words in order, as the firmware sets it
    if (!monitor()) return running = false;
    load(kLoad, dsp_image, static_cast<uint32_t>(dsp_image_end - dsp_image));
    wr(kCtl, 0);                                // no stale magic from before
    wr(kMbox + 4, kLoad);                       // go
    const int64_t until = tmu_us64() + 500000;
    while (tmu_us64() < until) if (rd(kCtl) == kMagic) { measure(); return running = true; }
    return running = false;
}

int room()
{
    if (!running) { sink.tick(); return kSinkFrames - sink.q; }
    const uint32_t w = rd(kCtl + 4), r = rd(kCtl + 8);
    return static_cast<int>(((r - w - 1) & kMask) / 2);
}

int queued()
{
    if (!running) { sink.tick(); return sink.q; }
    const uint32_t w = rd(kCtl + 4), r = rd(kCtl + 8);
    return static_cast<int>(((w - r) & kMask) / 2);
}

void push(const int16_t *lr, int frames)
{
    if (!running) { sink.tick(); sink.q += frames; return; }
    uint32_t w = rd(kCtl + 4);
    hpia() = kRing + 4 * w;
    for (int i = 0; i < 2 * frames; i++) {
        hpid_inc() = static_cast<uint32_t>(static_cast<uint16_t>(lr[i])) << 16;
        w = (w + 1) & kMask;
        if (w == 0) hpia() = kRing;             // the ring wraps: the host port's address doesn't
    }
    wr(kCtl + 4, w);                            // after the samples: the DSP sees them whole
}

void flush() { if (!running) { sink.q = 0; return; } wr(kCtl + 4, rd(kCtl + 8)); }

const char *port_speed()
{
    static char b[64];
    if (!portWriteKBs) return "";
    snprintf(b, sizeof b, ", host port w %u r %u KB/s%s", (unsigned)portWriteKBs, (unsigned)portReadKBs, portBad ? " BAD" : "");
    return b;
}

uint32_t halves() { if (!running) { sink.tick(); return static_cast<uint32_t>(sink.played / 16); } return rd(kCtl + 12); }
} // namespace dsp
