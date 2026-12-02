/* FreeDJ's deck waveform, drawn into the XDJ-1000MK2's live framebuffers.
 *
 * A faithful standalone of common/deck_draw.c's draw_wave + draw_overview:
 * same colours, same dd_xdj1000mk2 geometry, same peaks->column-height logic
 * and centre-highlight-ahead-of-playhead. Peaks are synthesised at runtime
 * (a rolling envelope + hash texture) so there is no font and no data to
 * upload -- the whole demo is a small, self-contained .text blob.
 *
 * Entry _start (first function) fills both live buffers REP times so the
 * image holds on the panel, then returns (rts) to the stock parser.
 * All framebuffer writes go through the P2 uncached alias.
 */
#include <stdint.h>

/* dd_xdj1000mk2 layout */
#define W        800
#define H        480
#define WY0      48
#define WY1      268
#define HX       330
#define MSPP     6
#define TICK_BAR 16
#define TICK_BEAT 9
#define CUE_TRI  10
#define OVY0     282
#define OVY1     330
#define OVMARK   3

/* demo track */
#define LEN_MS   360000u          /* 6:00 */
#define POS_MS   96000u           /* playhead ~1/4 in */
#define BEAT_US  468750u          /* 128 BPM */
#define CUE_MS   64000u

/* RGB565, matching deck_draw.c's RGB() */
#define RGB(r,g,b) ((uint16_t)(((r)>>3)<<11 | ((g)>>2)<<5 | ((b)>>3)))
#define C_BG     RGB(0x0d,0x0d,0x0d)
#define C_PANEL  RGB(0x1a,0x1a,0x1e)
#define C_WAVE   RGB(0x2a,0x6e,0xff)
#define C_WAVEHI RGB(0x9c,0xc8,0xff)
#define C_PLAYED RGB(0x55,0x55,0x60)
#define C_HEAD   RGB(0xff,0x30,0x30)
#define C_CUE    RGB(0xff,0x96,0x00)
#define C_BEAT   RGB(0x70,0x70,0x78)
#define C_BAR    RGB(0xe0,0xe0,0xe0)
#define C_TEXT   RGB(0xf0,0xf0,0xf0)

#define FB0  ((volatile uint16_t *)0xB4600000u)
#define FB1  ((volatile uint16_t *)0xB46BB800u)
#define REP  6
#define MBOX ((volatile uint32_t *)0xA8080F00u)
#define MAGIC 0x4A444631u

/* peaks synthesised per index (~344 peaks/s, like 44100/128) */
static unsigned peak(uint32_t idx)
{
    uint32_t h = idx * 2654435761u; h ^= h >> 15; h *= 2246822519u; h ^= h >> 13;
    unsigned noise = (h >> 24) & 0x1f;                 /* 0..31 texture */
    uint32_t t = idx & 1023;                           /* rolling envelope */
    uint32_t tri = t < 512 ? t : 1024 - t;             /* 0..512 */
    unsigned env = 40 + (tri * 150u >> 9);             /* 40..~190 */
    unsigned v = env + noise;
    return v > 255 ? 255 : v;
}
static uint32_t peak_of_ms(uint32_t ms) { return ms * 344u / 1000u; }

static void fill(volatile uint16_t *fb, int x0, int y0, int x1, int y1, uint16_t c)
{
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > W) x1 = W;
    if (y1 > H) y1 = H;
    for (int y = y0; y < y1; y++) { volatile uint16_t *p = fb + y * W; for (int x = x0; x < x1; x++) p[x] = c; }
}
static int x_of(uint32_t ms, uint32_t pos) { return HX + ((int32_t)(ms - pos)) / MSPP; }

static void draw(volatile uint16_t *fb)
{
    const int mid = (WY0 + WY1) / 2, half = (WY1 - WY0) / 2 - 2;
    fill(fb, 0, 0, W, H, C_BG);
    /* zoomed waveform */
    for (int x = 0; x < W; x++) {
        const int32_t t = (int32_t)POS_MS + (x - HX) * MSPP;
        if (t < 0 || (uint32_t)t >= LEN_MS) continue;
        unsigned v = peak(peak_of_ms((uint32_t)t));
        const int hh = (int)(v * half / 255);
        if (!hh) continue;
        const uint16_t c = x < HX ? C_PLAYED : C_WAVE;
        volatile uint16_t *p = fb + (mid - hh) * W + x;
        for (int y = -hh; y <= hh; y++, p += W) *p = (y > -hh / 3 && y < hh / 3 && x >= HX) ? C_WAVEHI : c;
    }
    /* beat grid */
    const int32_t view0 = (int32_t)POS_MS - HX * MSPP, view1 = view0 + W * MSPP;
    int32_t k = view0 * 1000 / (int32_t)BEAT_US; if (k < 0) k = 0;
    for (;; k++) {
        const int32_t ms = k * (int32_t)BEAT_US / 1000;
        if (ms > view1) break;
        const int x = x_of((uint32_t)ms, POS_MS);
        const int bar = (k % 4) == 0, len = bar ? TICK_BAR : TICK_BEAT;
        fill(fb, x, WY0, x + 1, WY0 + len, bar ? C_BAR : C_BEAT);
        fill(fb, x, WY1 - len, x + 1, WY1, bar ? C_BAR : C_BEAT);
    }
    /* cue triangle + playhead */
    const int cx = x_of(CUE_MS, POS_MS);
    for (int i = 0; i < CUE_TRI; i++) fill(fb, cx - (CUE_TRI - 1) + i, WY0 + i, cx + CUE_TRI - i, WY0 + i + 1, C_CUE);
    fill(fb, HX - 1, WY0, HX + 1, WY1, C_HEAD);
    /* overview */
    const int omid = (OVY0 + OVY1) / 2, ohalf = (OVY1 - OVY0) / 2 - 1;
    fill(fb, 0, OVY0, W, OVY1, C_PANEL);
    const uint32_t total = peak_of_ms(LEN_MS);
    const int here = (int)(POS_MS * (uint32_t)W / LEN_MS);
    for (int x = 0; x < W; x++) {
        const uint32_t a = (uint32_t)x * total / W, b = (uint32_t)(x + 1) * total / W;
        unsigned v = 0;
        for (uint32_t i = a; i < b; i += 4) { unsigned pv = peak(i); if (pv > v) v = pv; }
        const int hh = (int)(v * ohalf / 255);
        fill(fb, x, omid - hh, x + 1, omid + hh + 1, x < here ? C_PLAYED : C_WAVE);
    }
    const int ocx = (int)(CUE_MS * (uint32_t)W / LEN_MS);
    fill(fb, ocx, OVY0, ocx + 1, OVY1, C_CUE);
    fill(fb, here - 1, OVY0 - OVMARK, here + 1, OVY1 + OVMARK, C_TEXT);
}

void _start(void)
{
    for (int r = 0; r < REP; r++) { draw(FB0); draw(FB1); }
    *MBOX = MAGIC;
}
