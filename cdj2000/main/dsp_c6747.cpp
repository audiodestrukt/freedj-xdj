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
#include <string.h>

extern "C" const uint8_t dsp_image[], dsp_image_end[];   // build/dsp_c6747.bin (main/dsp_blob.S)

namespace dsp {
namespace {
constexpr uint32_t kHpi = 0xB8000000u;          // area 6, P2
volatile uint32_t &hpic() { return *reinterpret_cast<volatile uint32_t *>(kHpi); }
volatile uint32_t &hpia() { return *reinterpret_cast<volatile uint32_t *>(kHpi + 0x40000); }
volatile uint32_t &hpid_inc() { return *reinterpret_cast<volatile uint32_t *>(kHpi + 0x80000); }
volatile uint32_t &hpid() { return *reinterpret_cast<volatile uint32_t *>(kHpi + 0xC0000); }
constexpr uint32_t kHwob = 0x00010001u, kDspint = 0x00020002u;

constexpr uint32_t kBoot = 0x11800000u, kLoad = 0x11802000u, kCtl = 0x11807F00u, kRing = 0x11808000u;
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

bool boot()
{
    hpic() = kHwob;                             // half-words in order, as the firmware sets it
    const uint32_t n = static_cast<uint32_t>(dsp_image_end - dsp_image);
    hpia() = kLoad;
    for (uint32_t i = 0; i < n; i += 4) {
        uint32_t w = 0;
        memcpy(&w, dsp_image + i, n - i < 4 ? n - i : 4);
        hpid_inc() = w;
    }
    wr(kCtl, 0);                                // no stale magic from before a reset
    wr(kBoot, kLoad);                           // from the boot ROM (power-on, the emulator): start here
    // After a takeover the DSP is still running stock's program, which
    // ignores the boot word: it takes DSPINT as its INT15 (INTMUX3 event
    // 0x22), through its vector table in L2 (ISTP 0x00800000 = 0x11800000,
    // set at 0xC0051498 in stock 1.45's DSP program). Point INT15's vector
    // at our entry, so the same DSPINT starts us either way: MVK/MVKH our
    // entry into B0, B B0, NOP 5 (stock's own vector saves B0 and branches
    // to its handler at 0xC0051274). Our program sets its own ISTP, IER and
    // GIE. Resetting the chip from the host port instead hangs MAIN's bus.
    // ⚠ Bring-up (DSP_REDIRECT=1): on the deck this locks up the host port
    // (HPIA stops taking writes), and with the automatic DSPINT below it hung
    // MAIN's bus. Off by default: then a deck plays nothing but runs.
#if XDJ_DSP_REDIRECT
    {
        static const uint32_t vec[8] = {
            0x0000002Au | (kLoad & 0xFFFFu) << 7,   // mvk  .S2 entry, b0
            0x0000006Au | (kLoad >> 16) << 7,       // mvkh .S2 entry, b0
            0x00000362u,                            // b    .S2 b0
            0x00008000u,                            // nop  5
            0, 0, 0, 0,                             // nop
        };
        hpia() = 0x118001E0u;                   // ISTP + 15 * 32
        for (uint32_t w : vec) hpid_inc() = w;
    }
#endif
    hpic() = kHwob | kDspint;
    const int64_t until = tmu_us64() + 500000;
    while (tmu_us64() < until) if (rd(kCtl) == kMagic) return running = true;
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

uint32_t halves() { if (!running) { sink.tick(); return static_cast<uint32_t>(sink.played / 16); } return rd(kCtl + 12); }
} // namespace dsp
