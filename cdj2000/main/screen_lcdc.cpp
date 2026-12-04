// The XDJ-1000MK2's screen: the SH7724's LCD controller (LCDC, 0xFE940000)
// scans an 800x480 RGB565 framebuffer out of DRAM onto the 7" panel, and the
// main board draws the deck into it itself (common/deck_draw.c, the same
// design the CDJ-2000's display processor draws).
//
// Two framebuffers: we draw the one not on screen, put its address in the
// second start-address register and flip bit 1 of LDRCNTR, which swaps the
// scan-out at the next frame, as cdj-nxs2-qemu's LCDC model describes the
// controller (LDSA1R 0x430 and its second at 0x2430, LDMLSR 0x438 the line
// stride, LDCNTR 0x474 = LDCNT2R: bit 0 DO, bit 1 ME (main LCD enable), LDRCNTR 0x478).
//
// ⚠ Only what the emulator reads is set.  A real panel also needs the
// LCDC's clock, its pins, the panel's timings and its data format (LDMT1R
// and the rest, from the SH7724 manual and the panel's sheet), set before
// display on: to do on a deck.  The framebuffers are written through the
// uncached P2 alias: slow on a deck, to change for cached writes and a
// cache flush before each flip.
#include "screen.h"
#include "meter.h"
#include <stdio.h>
#include "screen_state.h"
#include "deck_draw.h"
#include "xdj_skin.h"
#include "engine.h"
#include "tmu.h"
#include "con.h"

namespace screen {
namespace {
constexpr uint32_t kLcdc = 0xFE940000u;
inline volatile uint32_t &reg(uint32_t o) { return *reinterpret_cast<volatile uint32_t *>(kLcdc + o); }
constexpr uint32_t LDSR = 0x46C, LDSA1R = 0x430, LDSA1R_2 = 0x2430, LDMLSR = 0x438, LDCNTR = 0x474, LDRCNTR = 0x478;
constexpr int W = 800, H = 480;
// Above the heap (board.h's BOARD_HEAP_TOP), below the stack's megabyte.
uint16_t *const fbs[2] = {reinterpret_cast<uint16_t *>(0xB7000000u), reinterpret_cast<uint16_t *>(0xB7100000u)};
inline uint32_t bus(const void *p) { return reinterpret_cast<uint32_t>(p) & 0x1FFFFFFFu; }

constexpr uint32_t kPeaksMax = 1u << 20;     // 50 min at 128 frames a peak
uint8_t peaks[kPeaksMax];
uint32_t peaks_have, generation;
sl_track tr;
bool started, have_track;
int shown;
int64_t next_frame;

void start()
{
    dd_frame f{fbs[0], &dd_xdj1000mk2, nullptr, nullptr, peaks, kPeaksMax, nullptr, 0, 0, 0,
               0, nullptr, nullptr, 0, 0, 0, 0, 0, nullptr, 0, nullptr, nullptr, 0};
    static const sl_state idle{};
    f.st = &idle; f.tr = &tr;
    dd_draw(&f, 0);                          // "no track", until one loads
    reg(LDSA1R) = bus(fbs[0]);
    reg(LDSA1R_2) = bus(fbs[1]);
    reg(LDMLSR) = W * 2;
    reg(LDRCNTR) = 0;
    // 0x474 is LDCNT2R on the SH7724 (Linux sh_mobile_lcdc's name): bit 0 DO
    // (display operation), bit 1 ME (main LCD enable), bit 2 SE (sub LCD).
    // Writing a bare 1 cleared ME and switched the panel's signal off on the
    // real deck (the image faded; the emulator only models bit 0). Keep what
    // was set up before us and add DO | ME.
    reg(LDCNTR) = reg(LDCNTR) | 3u;
    shown = 0;
    started = true;
    con_printf("screen: LCDC on, %dx%d RGB565\n", W, H);
}
} // namespace

void service()
{
    if (!started) start();
    const engine::View v = engine::view();
    if (v.loaded && v.generation != generation) {   // a new track: its title, length and grid; its peaks from 0
        tr = track_of(v);
        generation = v.generation;
        peaks_have = 0;
        have_track = true;
    }
    if (have_track) {                               // the peaks as the stream decodes them
        uint32_t ready = engine::peaks_decoded();
        if (ready > v.peaks) ready = v.peaks;
        if (ready > kPeaksMax) ready = kPeaksMax;
        for (; peaks_have < ready; peaks_have++) peaks[peaks_have] = engine::peak(peaks_have);
    }
    const int64_t now = tmu_us64();
    if (now < next_frame) return;
    next_frame = now + 33333;                       // 30 frames a second
    const sl_state st = state_of(v);
    const int next = shown ^ 1;
    dd_frame f{fbs[next], &dd_xdj1000mk2, &st, &tr, peaks, peaks_have,
               engine::colors_data(), engine::colors_count(), tr.color_per_sec, have_track,
               0, nullptr, nullptr, 0, 0, 0, 0, 0, nullptr, 0, nullptr, nullptr, 0};
    // The XDJ skin's extras (common/xdj_skin.h): the keys, SYNC / MASTER, the
    // Link player, the track number, the memory cues.
    static dd_xdj xx;
    xx.sync = v.sync; xx.master = v.master; xx.slip = v.slip; xx.quantize = 1;
    xx.linked = v.linked; xx.auto_cue = v.auto_cue; xx.player = v.player;
    xx.active_key = engine::menu_open() ? 3 : engine::browsing() ? 0 : v.perform ? 4 : -1;
    xx.perform = v.perform; xx.stems = v.stems; xx.stem_on = v.stem_on;
    xx.track_no = v.track_no; xx.mem_n = v.mem_n;
    for (int i = 0; i < v.mem_n; i++) xx.mem_ms[i] = v.mem_ms[i];
    f.xdj = &xx;
    f.preview = engine::preview(&f.preview_n);     // rekordbox's overview: whole at load, as stock draws it
    static const int zf[] = {1, 2, 6};              // zoom factor: ms/px = base / zf
    f.wave_ms_per_px = dd_xdj1000mk2.ms_per_px / zf[engine::wave_zoom() % static_cast<int>(sizeof zf / sizeof *zf)];
    f.time_elapsed = engine::time_elapsed();
    static const char *titles[16], *keys[16];
    if (engine::menu_open()) {                      // the Utility settings overlay
        const int n = engine::menu_count() < 16 ? engine::menu_count() : 16;
        for (int i = 0; i < n; i++) { titles[i] = engine::menu_label(i); keys[i] = engine::menu_value(i); }
        f.browsing = 1; f.browse_titles = titles; f.browse_keys = keys; f.browse_rows = n;
        f.browse_sel = engine::menu_sel(); f.browse_total = n; f.browse_base = 0; f.list_title = "UTILITY";
    } else if (engine::browsing()) {                // the browse list replaces the deck view
        const int total = engine::browse_count(), base = engine::browse_top();
        int cap = XDJ_LIST_ROWS; if (cap > 16) cap = 16;
        int rows = 0;
        for (; rows < cap && base + rows < total; rows++) {
            titles[rows] = engine::browse_title(base + rows);
            keys[rows] = engine::browse_key(base + rows);
        }
        f.browsing = 1; f.browse_titles = titles; f.browse_keys = keys; f.browse_rows = rows;
        f.browse_sel = engine::browse_sel() - base; f.browse_total = total; f.browse_base = base;
    }
    dd_draw(&f, v.pos_ms);
    {   // the frame rate, counted over each second, and the load meters
        // (main/meter.h), bottom right: "30 fps  CPU 62%  DSP 14%"
        static uint32_t t0, frames;
        static char line[40] = "-- fps";
        frames++;
        const uint32_t now_us = tmu_us();
        if (now_us - t0 >= 1000000u) {
            const uint32_t n = frames * 1000000u / (now_us - t0);
            char c[8] = "--", d[8] = "--";
            if (meter::cpu_pct >= 0) snprintf(c, sizeof c, "%d%%", meter::cpu_pct);
            if (meter::dsp_pct >= 0) snprintf(d, sizeof d, "%d%%", meter::dsp_pct);
            snprintf(line, sizeof line, "%2u fps  CPU %s  DSP %s", static_cast<unsigned>(n), c, d);
            t0 = now_us; frames = 0;
        }
        dd_overlay(line);
    }
    reg(next ? LDSA1R_2 : LDSA1R) = bus(fbs[next]);
    reg(LDRCNTR) = next ? 2u : 0u;                  // scan out the one just drawn
    shown = next;
    // The switch latches at the next frame start: until then the other
    // buffer is still on screen, and drawing the next frame into it showed
    // old and new frames by turns (the waveform jumping back and forth once
    // the cached build drew faster than 60 Hz). Wait for the scan line
    // (LDSR bits 24:16) to wrap: a new frame, the switch taken. 25 ms at
    // most (the emulator's line may not move).
    {
        const uint32_t t0 = tmu_us();
        uint32_t last = reg(LDSR) >> 16 & 0x1FF;
        while (tmu_us() - t0 < 25000) {
            const uint32_t line = reg(LDSR) >> 16 & 0x1FF;
            if (line < last) break;
            last = line;
        }
    }
}
} // namespace screen
