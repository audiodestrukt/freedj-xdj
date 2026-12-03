/* The deck's screen (see deck_draw.h).  Moved here from gui/gui.c, where it
 * was the CDJ-2000's alone; the CDJ-2000's layout keeps every number it had,
 * so that screen is pixel for pixel what it was.  Plain C, no libc. */
#include "deck_draw.h"
#include "font.h"

/* ── colours ── */
#if defined(__SH4__) && defined(DD_SQ)
#define DD_QACR0 (*(volatile unsigned *)0xFF000038u)   /* SH-4 store-queue area control */
#define DD_QACR1 (*(volatile unsigned *)0xFF00003Cu)
#endif

#ifdef DD_RGB565
#define RGB(r, g, b) ((uint16_t)(((r) >> 3) << 11 | ((g) >> 2) << 5 | ((b) >> 3)))
#else
#define RGB(r, g, b) ((uint16_t)(((r) >> 3) << 10 | ((g) >> 3) << 5 | ((b) >> 3)))
#endif
#define C_BG     RGB(0x0d, 0x0d, 0x0d)
#define C_PANEL  RGB(0x1a, 0x1a, 0x1e)
#define C_TEXT   RGB(0xf0, 0xf0, 0xf0)
#define C_DIM    RGB(0x8a, 0x8a, 0x8a)
#define C_LIME   RGB(0xc8, 0xff, 0x00)
#define C_WAVE   RGB(0x2a, 0x6e, 0xff)
#define C_WAVEHI RGB(0x9c, 0xc8, 0xff)
#define C_PLAYED RGB(0x55, 0x55, 0x60)
#define C_HEAD   RGB(0xff, 0x30, 0x30)
#define C_CUE    RGB(0xff, 0x96, 0x00)
#define C_BEAT   RGB(0x70, 0x70, 0x78)
#define C_BAR    RGB(0xe0, 0xe0, 0xe0)
#define C_LOOP   RGB(0x30, 0x60, 0x20)

/* Layout (the CDJ-2000's, 480 x 234 visible):
 *   0-22    the title; PAUSE, REV, LOOP
 *   26-126  the waveform round the playhead (x = 200), the grid, cue, hot cues, loop
 *   132-156 the overview: the whole track, where we are, the cue
 *   164-234 REMAIN, the beat in the bar, TEMPO, BPM
 * The XDJ-1000MK2's 800 x 480 has the same rows, about twice as tall, with
 * its fonts baked at 1.7 times the size. */
const dd_layout dd_cdj2000 = {
    .w = 480, .h = 255, .top_h = 22, .title_x = 8, .title_y = 3, .flag_y = 5,
    .head_x = 200, .wave_y0 = 26, .wave_y1 = 126, .ms_per_px = 9, .tick_bar = 9, .tick_beat = 5, .cue_tri = 6,
    .hot_h = 12, .hot_w = 2, .hot_dx = 3, .hot_dy = -13,
    .ov_y0 = 132, .ov_y1 = 156, .ov_mark = 2,
    .info_y = 164, .remain_x = 8, .big_dy = 14,
    .beat_x = 184, .beat_step = 18, .beat_box = 14, .beat_dy = 24,
    .tempo_x = 272, .tempo_dy = 16, .mt_dy = 36, .reset_dy = 50, .margin = 8,
    .key_x = 184, .key_y = 164,
    .browse_y0 = 26, .browse_row_h = 18, .browse_rows_max = 12,
};
const dd_layout dd_xdj1000mk2 = {
    .w = 800, .h = 480, .top_h = 40, .title_x = 14, .title_y = 6, .flag_y = 10,
    .head_x = 330, .wave_y0 = 48, .wave_y1 = 268, .ms_per_px = 6, .tick_bar = 16, .tick_beat = 9, .cue_tri = 10,
    .hot_h = 22, .hot_w = 3, .hot_dx = 5, .hot_dy = -24,
    .ov_y0 = 282, .ov_y1 = 330, .ov_mark = 3,
    .info_y = 346, .remain_x = 14, .big_dy = 24,
    .beat_x = 300, .beat_step = 32, .beat_box = 26, .beat_dy = 42,
    .tempo_x = 450, .tempo_dy = 28, .mt_dy = 64, .reset_dy = 88, .margin = 14,
    .key_x = 300, .key_y = 346,
    .browse_y0 = 48, .browse_row_h = 34, .browse_rows_max = 12,
};

static uint16_t *dd_fb;
static const dd_layout *dd_L;
static const sl_state *dd_st;
static const sl_track *dd_tr;
static const uint8_t *dd_peaks;
static uint32_t dd_peaks_max;
static const uint16_t *dd_color;
static uint32_t dd_color_max, dd_color_per_sec;
static int dd_browsing, dd_browse_rows, dd_browse_sel, dd_browse_total, dd_browse_base;
static int dd_mspp;   /* effective ms per pixel for the detailed waveform (zoom) */
static const char *dd_list_title; static int dd_time_elapsed;
static const char *const *dd_browse_titles;
static const char *const *dd_browse_keys;

/* Profiling hooks (on-deck profiler, host/payloads/screen_full.c): empty
 * unless built with -DDD_PROF, which supplies dd_prof_mark(stage) at each
 * stage boundary and dd_prof_text(begin) around text(), plus a blend count. */
#ifdef DD_PROF
void dd_prof_mark(int stage);
void dd_prof_text(int begin);
extern uint32_t dd_prof_blends;
#define PROF_MARK(n) dd_prof_mark(n)
#define PROF_TEXT(b) dd_prof_text(b)
#define PROF_BLEND() (dd_prof_blends++)
#else
#define PROF_MARK(n) ((void)0)
#define PROF_TEXT(b) ((void)0)
#define PROF_BLEND() ((void)0)
#endif

static void fill(int x0, int y0, int x1, int y1, uint16_t c)      /* [x0, x1) x [y0, y1) */
{
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x1 > dd_L->w) x1 = dd_L->w;
    if (y1 > dd_L->h) y1 = dd_L->h;
    /* Wide spans are the bulk of a frame (the solid background bands). On the
     * XDJ (SH-4A) they go out through the store queues: 16 pixels burst to DRAM
     * per `pref`, ~8x the naive rate -- enough for 30 fps (docs/performance.md).
     * The caches are off and the MMU is disabled (MMUCR.AT=0), so the SQ target
     * is {QACR[4:2], sqaddr[25:5], 0}; bit 5 selects SQ0/SQ1, hence QACR0==QACR1.
     * Leading/trailing pixels and any non-SH4 build use the 32-bit-pair loop;
     * every path writes identical pixels, so emulator screens are unchanged. */
    const uint32_t cc = ((uint32_t)c << 16) | c;
    for (int y = y0; y < y1; y++) {
        uint16_t *p = dd_fb + y * dd_L->w + x0;
        int n = x1 - x0;
#if defined(__SH4__) && defined(DD_SQ)
        while (n > 0 && ((uintptr_t)p & 31u)) { *p++ = c; n--; }   /* to a 32-byte boundary */
        int blocks = n >> 4;                                       /* 16 px = one 32-byte burst */
        if (blocks) {
            unsigned phys = (unsigned)((uintptr_t)p & 0x1FFFFFFFu);
            DD_QACR0 = ((phys >> 26) & 7u) << 2;                   /* route both queues to this 64 MB region */
            DD_QACR1 = ((phys >> 26) & 7u) << 2;
            for (int b = 0; b < blocks; b++) {
                unsigned a = (unsigned)((uintptr_t)p & 0x1FFFFFFFu);
                unsigned sq = 0xE0000000u | (a & 0x03FFFFE0u);
                volatile uint32_t *qq = (volatile uint32_t *)(uintptr_t)sq;
                qq[0]=cc; qq[1]=cc; qq[2]=cc; qq[3]=cc; qq[4]=cc; qq[5]=cc; qq[6]=cc; qq[7]=cc;
                __asm__ volatile("pref @%0" :: "r"(sq) : "memory");
                p += 16;
            }
            n -= blocks << 4;
            (void)*(volatile uint16_t *)(dd_fb + y * dd_L->w + x0);   /* drain SQ before any overlay store */
        }
#endif
        if (n > 0 && ((uintptr_t)p & 2u)) { *p++ = c; n--; }       /* reach 4-byte alignment */
        uint32_t *q = (uint32_t *)p;
        for (int i = 0; i < n / 2; i++) q[i] = cc;
        if (n & 1) p[n - 1] = c;
    }
}

static uint16_t blend(uint16_t fg, uint16_t bg, unsigned a)          /* a 0..255 */
{
    PROF_BLEND();
#ifdef DD_RGB565
    const unsigned r = ((fg >> 11 & 31) * a + (bg >> 11 & 31) * (255 - a)) / 255;
    const unsigned g = ((fg >> 5 & 63) * a + (bg >> 5 & 63) * (255 - a)) / 255;
    const unsigned b = ((fg & 31) * a + (bg & 31) * (255 - a)) / 255;
    return (uint16_t)(r << 11 | g << 5 | b);
#else
    const unsigned r = ((fg >> 10 & 31) * a + (bg >> 10 & 31) * (255 - a)) / 255;
    const unsigned g = ((fg >> 5 & 31) * a + (bg >> 5 & 31) * (255 - a)) / 255;
    const unsigned b = ((fg & 31) * a + (bg & 31) * (255 - a)) / 255;
    return (uint16_t)(r << 10 | g << 5 | b);
#endif
}

static int text_width(const font *f, const char *s)
{
    int w = 0;
    for (; *s; s++) if (*s >= 32 && *s < 127) w += f->w[*s - 32];
    return w;
}

/* Text at (x, y), its cell's top; on a plain background `bg`.  Returns the x after it. */
static int text(const font *f, int x, int y, const char *s, uint16_t fg, uint16_t bg)
{
    PROF_TEXT(1);
    for (; *s; s++) {
        if (*s < 32 || *s >= 127) continue;
        const int c = *s - 32, w = f->w[c];
        const uint8_t *g = f->data + f->off[c];
        for (int r = 0; r < f->h; r++) {
            if (y + r < 0 || y + r >= dd_L->h) continue;
            uint16_t *p = dd_fb + (y + r) * dd_L->w;
            for (int i = 0; i < w; i++) {
                const unsigned a = g[r * w + i];
                if (a && x + i >= 0 && x + i < dd_L->w) p[x + i] = a == 255 ? fg : blend(fg, bg, a);
            }
        }
        x += w;
    }
    PROF_TEXT(0);
    return x;
}

static void text_right(const font *f, int xr, int y, const char *s, uint16_t fg, uint16_t bg)
{
    text(f, xr - text_width(f, s), y, s, fg, bg);
}

/* ── numbers into text, without a libc ── */
static char *put_u(char *p, uint32_t v, int digits)       /* zero-padded to `digits` */
{
    char t[12];
    int n = 0;
    do { t[n++] = (char)('0' + v % 10); v /= 10; } while (v || n < digits);
    while (n) *p++ = t[--n];
    *p = 0;
    return p;
}

static void fmt_time(char *p, uint32_t ms, int minus)      /* "-3:21.4" */
{
    if (minus) *p++ = '-';
    p = put_u(p, ms / 60000, 1);
    *p++ = ':';
    p = put_u(p, ms / 1000 % 60, 2);
    *p++ = '.';
    put_u(p, ms / 100 % 10, 1);
}

static void fmt_signed_c(char *p, int v, const char *unit)  /* hundredths: "+1.25%" */
{
    *p++ = v < 0 ? '-' : '+';
    if (v < 0) v = -v;
    p = put_u(p, (uint32_t)v / 100, 1);
    *p++ = '.';
    p = put_u(p, (uint32_t)v % 100, 2);
    while (*unit) *p++ = *unit++;
    *p = 0;
}

static void fmt_c(char *p, uint32_t v)                      /* hundredths to one decimal: "126.0" */
{
    p = put_u(p, v / 100, 1);
    *p++ = '.';
    put_u(p, v % 100 / 10, 1);
}

static uint32_t peak_of_ms(uint32_t ms)
{
    return dd_tr->rate ? (uint32_t)((uint64_t)ms * dd_tr->rate / 1000u / (dd_tr->peak_frames ? dd_tr->peak_frames : 128)) : 0;
}

static int floor_div(int64_t a, int64_t b)                 /* b > 0 */
{
    return (int)(a >= 0 ? a / b : -((-a + b - 1) / b));
}

/* x of time `ms` with the playhead at `pos`. Floor division, so a point moves
 * by whole pixels as pos advances (truncating toward zero put things left of
 * the playhead a pixel off from things right of it). */
static int x_of(uint32_t ms, uint32_t pos)
{
    return dd_L->head_x + floor_div((int32_t)(ms - pos), dd_mspp);
}

static void draw_wave(uint32_t pos)
{
    /* Snap the view to whole pixels: every column then samples the same peaks
     * from frame to frame and just moves, instead of being re-sampled at a
     * sub-pixel offset (shimmer); the grid, cues and loop use the same pos, so
     * they move rigidly with the waveform under them. */
    pos -= pos % (uint32_t)dd_mspp;
    const int W = dd_L->w, Y0 = dd_L->wave_y0, Y1 = dd_L->wave_y1, HX = dd_L->head_x, MS = dd_mspp;
    const int mid = (Y0 + Y1) / 2, half = (Y1 - Y0) / 2 - 2;
    fill(0, Y0, W, Y1, C_BG);
    PROF_MARK(2);
    if ((dd_st->flags & SL_LOOPING) && dd_st->loop_out_ms > dd_st->loop_in_ms)
        fill(x_of(dd_st->loop_in_ms, pos), Y0, x_of(dd_st->loop_out_ms, pos), Y1, C_LOOP);
    for (int x = 0; x < W; x++) {
        const int32_t t = (int32_t)pos + (x - HX) * MS;
        if (t < 0 || (uint32_t)t >= dd_tr->length_ms) continue;
        const uint32_t a = peak_of_ms((uint32_t)t), b = peak_of_ms((uint32_t)t + MS);
        unsigned v = 0;
        for (uint32_t i = a; i <= b && i < dd_peaks_max; i++) if (dd_peaks[i] > v) v = dd_peaks[i];
        int h = (int)(v * half / 255);
        uint16_t c = x < HX ? C_PLAYED : C_WAVE, hi = C_WAVEHI;
        if (dd_color && dd_color_per_sec) {               /* PWV5 colour detail: colour and height from rekordbox */
            const uint32_t ci = (uint32_t)((uint64_t)(uint32_t)t * dd_color_per_sec / 1000u);
            if (ci < dd_color_max) {
                const uint16_t w = dd_color[ci];
                int r = (w >> 13) & 7, g = (w >> 10) & 7, bl = (w >> 7) & 7, ph = (w >> 2) & 31;
                h = ph * half / 31;
                const int sh = x < HX ? 3 : 0;            /* the played part, dimmed */
                c = RGB((r * 255 / 7) >> sh, (g * 255 / 7) >> sh, (bl * 255 / 7) >> sh);
                hi = x < HX ? c : RGB((r * 255 / 7 + 510) / 3, (g * 255 / 7 + 510) / 3, (bl * 255 / 7 + 510) / 3);
            }
        }
        if (!h) continue;
        uint16_t *p = dd_fb + (mid - h) * W + x;
        for (int y = -h; y <= h; y++, p += W) *p = (y > -h / 3 && y < h / 3 && x >= HX) ? hi : c;
    }
    PROF_MARK(3);
    /* The grid: a tick at each beat, the bar's first beat brighter and longer. */
    if (dd_tr->beat_us) {
        const int64_t first = dd_tr->first_beat_ms;
        const int64_t view0 = (int64_t)pos - HX * MS, view1 = view0 + W * MS;
        int64_t k = (view0 - first) * 1000 / (int64_t)dd_tr->beat_us;
        if (k < 0) k = 0;
        for (;; k++) {
            /* In microseconds: rounding each beat to whole ms first moved the
             * ticks a pixel against the waveform, differently every frame. */
            const int64_t us = first * 1000 + k * (int64_t)dd_tr->beat_us;
            if (us > view1 * 1000) break;
            const int x = HX + floor_div(us - (int64_t)pos * 1000, (int64_t)MS * 1000);
            const int bar = (k % 4) == 0, len = bar ? dd_L->tick_bar : dd_L->tick_beat;
            fill(x, Y0, x + 1, Y0 + len, bar ? C_BAR : C_BEAT);
            fill(x, Y1 - len, x + 1, Y1, bar ? C_BAR : C_BEAT);
        }
    }
    const int cx = x_of(dd_st->cue_ms, pos), n = dd_L->cue_tri;     /* the cue: a triangle on the top edge */
    for (int i = 0; i < n; i++) fill(cx - (n - 1) + i, Y0 + i, cx + n - i, Y0 + i + 1, C_CUE);
    for (int k = 0; k < 3; k++)
        if (dd_st->hot_ms[k] != 0xFFFFFFFFu) {
            const int hx = x_of(dd_st->hot_ms[k], pos);
            fill(hx, Y1 - dd_L->hot_h, hx + dd_L->hot_w, Y1, C_LIME);
            char l[2] = {(char)('A' + k), 0};
            text(&font_label, hx + dd_L->hot_dx, Y1 + dd_L->hot_dy, l, C_LIME, C_BG);
        }
    if (dd_mspp < dd_L->ms_per_px) {                       /* the zoom factor, when zoomed in */
        char z[8]; z[0] = 'x'; put_u(z + 1, (uint32_t)(dd_L->ms_per_px / dd_mspp), 1);
        text(&font_label, dd_L->margin + 4, Y0 + 4, z, C_DIM, C_BG);
    }
    fill(HX - 1, Y0, HX + 1, Y1, C_HEAD);                  /* the playhead */
}

static void draw_overview(uint32_t pos)
{
    const int W = dd_L->w, Y0 = dd_L->ov_y0, Y1 = dd_L->ov_y1;
    const int mid = (Y0 + Y1) / 2, half = (Y1 - Y0) / 2 - 1;
    fill(0, Y0, W, Y1, C_PANEL);
    if (!dd_tr->length_ms || !dd_tr->peaks) return;
    const uint32_t total = dd_tr->peaks < dd_peaks_max ? dd_tr->peaks : dd_peaks_max;
    const int here = (int)((uint64_t)pos * W / dd_tr->length_ms);
    for (int x = 0; x < W; x++) {
        const uint32_t a = (uint32_t)((uint64_t)x * total / W), b = (uint32_t)((uint64_t)(x + 1) * total / W);
        unsigned v = 0;
        for (uint32_t i = a; i < b; i += 4) if (dd_peaks[i] > v) v = dd_peaks[i];      /* every 4th: fast enough, close enough */
        const int h = (int)(v * half / 255);
        fill(x, mid - h, x + 1, mid + h + 1, x < here ? C_PLAYED : C_WAVE);
    }
    const int cx = (int)((uint64_t)dd_st->cue_ms * W / dd_tr->length_ms);
    fill(cx, Y0, cx + 1, Y1, C_CUE);
    fill(here - 1, Y0 - dd_L->ov_mark, here + 1, Y1 + dd_L->ov_mark, C_TEXT);
}

static void draw_info(uint32_t pos)
{
    const int W = dd_L->w, Y = dd_L->info_y;
    char s[24];
    fill(0, Y, W, dd_L->h, C_BG);
    text(&font_label, dd_L->remain_x, Y, dd_time_elapsed ? "TIME" : "REMAIN", C_DIM, C_BG);
    if (dd_time_elapsed) fmt_time(s, pos, 0);
    else fmt_time(s, dd_tr->length_ms > pos ? dd_tr->length_ms - pos : 0, 1);
    text(&font_big, dd_L->remain_x - 2, Y + dd_L->big_dy, s, C_TEXT, C_BG);
    /* The beat in the bar: four boxes, the current one lit (the first red). */
    for (int i = 0; i < 4; i++) {
        const int x = dd_L->beat_x + i * dd_L->beat_step;
        const int on = dd_st->beat_in_bar == i + 1;
        fill(x, Y + dd_L->beat_dy, x + dd_L->beat_box, Y + dd_L->beat_dy + dd_L->beat_box, on ? (i == 0 ? C_HEAD : C_TEXT) : C_PANEL);
    }
    text(&font_label, dd_L->tempo_x, Y, "TEMPO", C_DIM, C_BG);
    if (dd_st->range) {
        char r[8];
        if (dd_st->range >= 100) { r[0] = 'W'; r[1] = 'I'; r[2] = 'D'; r[3] = 'E'; r[4] = 0; }
        else { char *p = put_u(r, dd_st->range, 1); *p++ = '%'; *p = 0; }
        text(&font_label, dd_L->tempo_x + text_width(&font_label, "TEMPO ") + 2, Y, r, C_DIM, C_BG);
    }
    fmt_signed_c(s, (dd_st->flags & SL_RESET) ? 0 : dd_st->tempo_c, "%");
    text(&font_small, dd_L->tempo_x, Y + dd_L->tempo_dy, s, C_TEXT, C_BG);
    if (dd_st->flags & SL_KEYLOCK) text(&font_label, dd_L->tempo_x, Y + dd_L->mt_dy, "MASTER TEMPO", C_LIME, C_BG);
    if (dd_st->flags & SL_RESET) text(&font_label, dd_L->tempo_x, Y + dd_L->reset_dy, "TEMPO RESET", C_CUE, C_BG);
    text_right(&font_label, W - dd_L->margin, Y, "BPM", C_DIM, C_BG);
    if (dd_st->bpm_c) { fmt_c(s, dd_st->bpm_c); text_right(&font_big, W - dd_L->margin + 2, Y + dd_L->big_dy, s, C_TEXT, C_BG); }
    if (dd_tr->key[0]) {                                       /* the musical key (rekordbox) */
        text(&font_label, dd_L->key_x, dd_L->key_y, "KEY", C_DIM, C_BG);
        text(&font_label, dd_L->key_x + text_width(&font_label, "KEY "), dd_L->key_y, dd_tr->key, C_LIME, C_BG);
    }
}

static void draw_top(int have_track)
{
    const int W = dd_L->w, gap = dd_L->margin + 2;
    fill(0, 0, W, dd_L->top_h, C_PANEL);
    fill(0, 0, 3, dd_L->top_h, C_LIME);                        /* audiodestrukt's lime, a sliver */
    text(&font_small, dd_L->title_x, dd_L->title_y, have_track ? dd_tr->title : "no track", have_track ? C_TEXT : C_DIM, C_PANEL);
    int x = W - dd_L->margin;
    if (dd_st->flags & SL_LOOPING) { x -= text_width(&font_label, "LOOP"); text(&font_label, x, dd_L->flag_y, "LOOP", C_LIME, C_PANEL); x -= gap; }
    if (dd_st->flags & SL_REVERSE) { x -= text_width(&font_label, "REV"); text(&font_label, x, dd_L->flag_y, "REV", C_HEAD, C_PANEL); x -= gap; }
    if (!(dd_st->flags & SL_PLAYING) && (dd_st->flags & SL_LOADED)) { x -= text_width(&font_label, "PAUSE"); text(&font_label, x, dd_L->flag_y, "PAUSE", C_DIM, C_PANEL); }
}

static void draw_browse(void)
{
    const int W = dd_L->w, y0 = dd_L->browse_y0, rh = dd_L->browse_row_h, m = dd_L->margin;
    fill(0, 0, W, dd_L->top_h, C_PANEL);
    fill(0, 0, 3, dd_L->top_h, C_LIME);
    text(&font_small, dd_L->title_x, dd_L->title_y, dd_list_title ? dd_list_title : "BROWSE", C_TEXT, C_PANEL);
    if (dd_browse_total > 0) {
        char c[24]; char *p = put_u(c, (uint32_t)(dd_browse_base + (dd_browse_sel < 0 ? 0 : dd_browse_sel) + 1), 1);
        *p++ = '/'; put_u(p, (uint32_t)dd_browse_total, 1);
        text_right(&font_label, W - m, dd_L->flag_y, c, C_DIM, C_PANEL);
    }
    fill(0, dd_L->top_h, W, dd_L->h, C_BG);
    for (int i = 0; i < dd_browse_rows; i++) {
        const int y = y0 + i * rh, on = (i == dd_browse_sel);
        const uint16_t bg = on ? C_PANEL : C_BG;
        if (on) fill(m, y, W - m, y + rh - 2, C_PANEL);
        text(&font_small, m + 8, y + (rh - 14) / 2, dd_browse_titles[i], on ? C_LIME : C_TEXT, bg);
        if (dd_browse_keys && dd_browse_keys[i] && dd_browse_keys[i][0])
            text_right(&font_label, W - m - 8, y + (rh - 10) / 2, dd_browse_keys[i], C_DIM, bg);
    }
}

void dd_overlay(const char *s)
{
    if (!dd_fb || !dd_L) return;
    text_right(&font_label, dd_L->w - 4, dd_L->h - font_label.h - 2, s, C_DIM, C_BG);
}

void dd_draw(const dd_frame *f, uint32_t pos)
{
    dd_fb = f->fb; dd_L = f->l; dd_st = f->st; dd_tr = f->tr; dd_peaks = f->peaks; dd_peaks_max = f->peaks_max;
    dd_color = f->colors; dd_color_max = f->colors_max; dd_color_per_sec = f->color_per_sec;
    dd_browsing = f->browsing; dd_browse_titles = f->browse_titles; dd_browse_keys = f->browse_keys;
    dd_browse_rows = f->browse_rows; dd_browse_sel = f->browse_sel;
    dd_browse_total = f->browse_total; dd_browse_base = f->browse_base;
    dd_mspp = f->wave_ms_per_px ? f->wave_ms_per_px : f->l->ms_per_px;
    dd_list_title = f->list_title; dd_time_elapsed = f->time_elapsed;
    if (dd_browsing) { draw_browse(); return; }
    PROF_MARK(0);
    draw_top(f->have_track);
    PROF_MARK(1);
    draw_wave(pos);
    PROF_MARK(4);
    fill(0, dd_L->wave_y1, dd_L->w, dd_L->ov_y0, C_BG);
    PROF_MARK(5);
    draw_overview(pos);
    PROF_MARK(6);
    fill(0, dd_L->ov_y1, dd_L->w, dd_L->info_y, C_BG);
    PROF_MARK(7);
    draw_info(pos);
    PROF_MARK(8);
}
