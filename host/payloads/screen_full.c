/* The REAL firmware deck screen on the XDJ panel: calls common/deck_draw.c's
 * dd_draw() with the dd_xdj1000mk2 layout and a demo frame, drawing the full
 * UI (title, waveform, beat grid, cues, overview, REMAIN/TEMPO/BPM text with
 * the real font) into the live framebuffers. Peaks are synthesised at runtime
 * so no large data is uploaded. Holds REP redraws, then returns (rts).
 *
 * Linked at a staging base in the verified-free DRAM region; entry _start.
 * Framebuffers are the P2 uncached aliases of the live LDSA1R values, so
 * dd_draw's stores reach DRAM where the LCDC scans.
 */
#include <stdint.h>
#include "deck_draw.h"
#include "screen_link.h"

#define FB0  ((uint16_t *)0xB4600000u)
#define FB1  ((uint16_t *)0xB46BB800u)
#define REP  3
#define MBOX ((volatile uint32_t *)0xA8080F00u)
#define MAGIC 0x4A444631u

#define PEAKS_N 124000u
static uint8_t peaks[PEAKS_N];

static const sl_track tr = {
    .length_ms = 360000, .first_beat_ms = 0, .beat_us = 468750,   /* 128 BPM */
    .peak_frames = 128, .rate = 44100, .peaks = PEAKS_N,
    .title = "FREEDJ \xe2\x80\x94 XDJ-1000MK2",
};
static const sl_state st = {
    .pos_ms = 96000, .cue_ms = 64000, .loop_in_ms = 0, .loop_out_ms = 0,
    .speed_ppm = 1000000, .tempo_c = 0, .bpm_c = 12800,
    .flags = SL_LOADED | SL_PLAYING, .beat_in_bar = 1, .range = 10,
    .hot_ms = {32000u, 128000u, 0xFFFFFFFFu},
};

void _start(void)
{
    for (uint32_t i = 0; i < PEAKS_N; i++) {
        uint32_t h = i * 2654435761u; h ^= h >> 15; h *= 2246822519u; h ^= h >> 13;
        uint32_t t = i & 1023, tri = t < 512 ? t : 1024 - t;
        uint32_t v = 40 + (tri * 150u >> 9) + ((h >> 24) & 0x1f);
        peaks[i] = v > 255 ? 255 : (uint8_t)v;
    }
    dd_frame f0 = {FB0, &dd_xdj1000mk2, &st, &tr, peaks, PEAKS_N, 1};
    dd_frame f1 = {FB1, &dd_xdj1000mk2, &st, &tr, peaks, PEAKS_N, 1};
    for (int r = 0; r < REP; r++) { dd_draw(&f0, st.pos_ms); dd_draw(&f1, st.pos_ms); }
    *MBOX = MAGIC;
}
