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
static const uint8_t *dd_preview;
static int dd_preview_n;
static uint32_t dd_peaks_max;
static const uint16_t *dd_color;
static uint32_t dd_color_max, dd_color_per_sec;
static int dd_browsing, dd_browse_rows, dd_browse_sel, dd_browse_total, dd_browse_base;
static int dd_mspp;   /* effective ms per pixel for the detailed waveform (zoom) */
static const char *dd_list_title; static int dd_time_elapsed;
static const char *const *dd_browse_titles;
static const char *const *dd_browse_keys;
/* The detailed waveform's box: x range, band, playhead, tick inset, tick
 * lengths, and whether the played part is dimmed. The CDJ layout's is the
 * whole width (dd_draw); the XDJ skin's is its own rect. */
static int dd_wx0, dd_wx1, dd_wy0, dd_wy1, dd_whx, dd_winset, dd_wbar, dd_wbeat, dd_wdim;
static uint16_t dd_wbg;   /* its ground */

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

/* fill, kept inside the detailed waveform's x range. */
static void fillc(int x0, int y0, int x1, int y1, uint16_t c)
{
    if (x0 < dd_wx0) x0 = dd_wx0;
    if (x1 > dd_wx1) x1 = dd_wx1;
    if (x0 < x1) fill(x0, y0, x1, y1, c);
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
    return dd_whx + floor_div((int32_t)(ms - pos), dd_mspp);
}

static void draw_wave(uint32_t pos)
{
    /* Snap the view to whole pixels: every column then samples the same peaks
     * from frame to frame and just moves, instead of being re-sampled at a
     * sub-pixel offset (shimmer); the grid, cues and loop use the same pos, so
     * they move rigidly with the waveform under them. */
    pos -= pos % (uint32_t)dd_mspp;
    const int X0 = dd_wx0, X1 = dd_wx1, Y0 = dd_wy0, Y1 = dd_wy1, HX = dd_whx, MS = dd_mspp;
    const int W = dd_L->w, mid = (Y0 + Y1) / 2, half = (Y1 - Y0) / 2 - 2 - dd_winset;
    fill(X0, Y0, X1, Y1, dd_wbg);
    if (dd_winset) {                                       /* the rulers the ticks stand on */
        fill(X0, Y0 + dd_wbar + 1, X1, Y0 + dd_wbar + 2, RGB(0x4a, 0x52, 0x5c));
        fill(X0, Y1 - dd_wbar - 2, X1, Y1 - dd_wbar - 1, RGB(0x4a, 0x52, 0x5c));
    }
    PROF_MARK(2);
    if ((dd_st->flags & SL_LOOPING) && dd_st->loop_out_ms > dd_st->loop_in_ms)
        fillc(x_of(dd_st->loop_in_ms, pos), Y0, x_of(dd_st->loop_out_ms, pos), Y1, C_LOOP);
    for (int x = X0; x < X1; x++) {
        const int32_t t = (int32_t)pos + (x - HX) * MS;
        if (t < 0 || (uint32_t)t >= dd_tr->length_ms) continue;
        const uint32_t a = peak_of_ms((uint32_t)t), b = peak_of_ms((uint32_t)t + MS);
        unsigned v = 0;
        for (uint32_t i = a; i <= b && i < dd_peaks_max; i++) if (dd_peaks[i] > v) v = dd_peaks[i];
        int h = (int)(v * half / 255);
        uint16_t c = x < HX && dd_wdim ? C_PLAYED : C_WAVE, hi = C_WAVEHI;
        if (dd_color && dd_color_per_sec) {               /* PWV5 colour detail: colour and height from rekordbox */
            const uint32_t ci = (uint32_t)((uint64_t)(uint32_t)t * dd_color_per_sec / 1000u);
            if (ci < dd_color_max) {
                const uint16_t w = dd_color[ci];
                int r = (w >> 13) & 7, g = (w >> 10) & 7, bl = (w >> 7) & 7, ph = (w >> 2) & 31;
                h = ph * half / 31;
                const int sh = x < HX && dd_wdim ? 3 : 0;  /* the played part, dimmed */
                c = RGB((r * 255 / 7) >> sh, (g * 255 / 7) >> sh, (bl * 255 / 7) >> sh);
                hi = x < HX && dd_wdim ? c : RGB((r * 255 / 7 + 510) / 3, (g * 255 / 7 + 510) / 3, (bl * 255 / 7 + 510) / 3);
            }
        }
        if (!h) continue;
        uint16_t *p = dd_fb + (mid - h) * W + x;
        for (int y = -h; y <= h; y++, p += W) *p = (y > -h / 3 && y < h / 3 && (x >= HX || !dd_wdim)) ? hi : c;
    }
    PROF_MARK(3);
    /* The grid: a tick at each beat, the bar's first beat brighter and longer. */
    if (dd_tr->beat_us) {
        const int64_t first = dd_tr->first_beat_ms;
        const int64_t view0 = (int64_t)pos - (HX - X0) * MS, view1 = view0 + (X1 - X0) * MS;
        int64_t k = (view0 - first) * 1000 / (int64_t)dd_tr->beat_us;
        if (k < 0) k = 0;
        for (;; k++) {
            /* In microseconds: rounding each beat to whole ms first moved the
             * ticks a pixel against the waveform, differently every frame. */
            const int64_t us = first * 1000 + k * (int64_t)dd_tr->beat_us;
            if (us > view1 * 1000) break;
            const int x = HX + floor_div(us - (int64_t)pos * 1000, (int64_t)MS * 1000);
            const int bar = (k % 4) == 0, len = bar ? dd_wbar : dd_wbeat;
            const uint16_t tc = dd_winset ? (bar ? RGB(0xe0, 0x2a, 0x2a) : RGB(0xc0, 0xc4, 0xca)) : (bar ? C_BAR : C_BEAT);
            fillc(x, Y0, x + 1, Y0 + len, tc);
            fillc(x, Y1 - len, x + 1, Y1, tc);
        }
    }
    const int cx = x_of(dd_st->cue_ms, pos), n = dd_L->cue_tri;     /* the cue: a triangle on the top edge */
    for (int i = 0; i < n; i++) fillc(cx - (n - 1) + i, Y0 + i, cx + n - i, Y0 + i + 1, C_CUE);
    for (int k = 0; k < 3; k++)
        if (dd_st->hot_ms[k] != 0xFFFFFFFFu) {
            const int hx = x_of(dd_st->hot_ms[k], pos);
            if (hx < X0 || hx + dd_L->hot_w > X1) continue;
            fill(hx, Y1 - dd_L->hot_h, hx + dd_L->hot_w, Y1, C_LIME);
            char l[2] = {(char)('A' + k), 0};
            if (hx + dd_L->hot_dx + 16 < X1) text(&font_label, hx + dd_L->hot_dx, Y1 + dd_L->hot_dy, l, C_LIME, dd_wbg);
        }
    if (dd_mspp < dd_L->ms_per_px) {                       /* the zoom factor, when zoomed in */
        char z[8]; z[0] = 'x'; put_u(z + 1, (uint32_t)(dd_L->ms_per_px / dd_mspp), 1);
        text(&font_label, X0 + (dd_winset ? 4 : dd_L->margin + 4), Y0 + 4 + dd_winset, z, C_DIM, dd_wbg);
    }
    fill(HX - 1, Y0, HX + 1, Y1, C_HEAD);                  /* the playhead */
}

/* The whole track across [X0, X1) x [Y0, Y1), on `bg`; `head`: the playhead's colour. */
static void overview_in(uint32_t pos, int X0, int X1, int Y0, int Y1, uint16_t bg, uint16_t head, int mark)
{
    const int W = X1 - X0, mid = (Y0 + Y1) / 2, half = (Y1 - Y0) / 2 - 1;
    if (!dd_tr->length_ms || (!dd_tr->peaks && !dd_preview_n)) { fill(X0, Y0, X1, Y1, bg); return; }
    /* Columns over the whole track: those not decoded yet stay empty, so
     * it fills in from the left (scaling the decoded part to the full
     * width squeezed it leftwards as it grew). With rekordbox's preview
     * there is nothing to wait for: it is all there at load. */
    const uint32_t total = dd_tr->peaks, have = dd_peaks_max;
    const int here = (int)((uint64_t)pos * W / dd_tr->length_ms);
    /* Each column whole, ground and bar together: never cleared first, so a
     * strip redrawn while it is on screen (a flip not yet taken) shows no
     * blank band, only the old columns turning into the new. */
    for (int x = 0; x < W; x++) {
        const uint32_t a = (uint32_t)((uint64_t)x * total / W), b = (uint32_t)((uint64_t)(x + 1) * total / W);
        unsigned v = 0;
        int h;
        if (dd_preview_n) {
            const int p0 = x * dd_preview_n / W, p1 = (x + 1) * dd_preview_n / W;
            for (int i = p0; i <= p1 && i < dd_preview_n; i++) if ((dd_preview[i] & 31u) > v) v = dd_preview[i] & 31u;
            h = (int)(v * half / 31);
        } else {
            if (b > have) { fill(X0 + x, Y0, X0 + x + 1, Y1, bg); continue; }
            for (uint32_t i = a; i < b; i += 4) if (dd_peaks[i] > v) v = dd_peaks[i];      /* every 4th: fast enough, close enough */
            h = (int)(v * half / 255);
        }
        fill(X0 + x, Y0, X0 + x + 1, mid - h, bg);
        fill(X0 + x, mid - h, X0 + x + 1, mid + h + 1, x < here ? C_PLAYED : C_WAVE);
        fill(X0 + x, mid + h + 1, X0 + x + 1, Y1, bg);
    }
    const int cx = (int)((uint64_t)dd_st->cue_ms * W / dd_tr->length_ms);
    fill(X0 + cx, Y0, X0 + cx + 1, Y1, C_CUE);
    fill(X0 + here - 1, Y0 - mark, X0 + here + 1, Y1 + mark, head);
}

static void draw_overview(uint32_t pos)
{
    overview_in(pos, 0, dd_L->w, dd_L->ov_y0, dd_L->ov_y1, C_PANEL, C_TEXT, dd_L->ov_mark);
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

#ifdef FONT_XDJ
/* ── the XDJ-1000MK2 skin ─────────────────────────────────────────────────
 * The unit's normal playback screen (common/xdj_skin.h has the rects and
 * where they come from; freedj-3000's crates/app/src/screen.rs is the
 * reference drawing). Each region is redrawn only when what it shows has
 * changed in the buffer being drawn: a signature per region per buffer.
 * The enlarged waveform moves every frame and is always drawn. */
#include "xdj_skin.h"

#define X_BG     RGB(0x03, 0x04, 0x06)
#define X_BAR    RGB(0x1a, 0x27, 0x3d)
#define X_KEY    RGB(0x3a, 0x46, 0x58)
#define X_KEY_LO RGB(0x2a, 0x33, 0x40)
#define X_TEXT   RGB(0xf6, 0xf7, 0xf8)
#define X_DIM    RGB(0x9a, 0xa3, 0xae)
#define X_FAINT  RGB(0x4a, 0x52, 0x5c)
#define X_BLUE   RGB(0x2f, 0x7f, 0xe0)
#define X_BLUE_D RGB(0x24, 0x3a, 0x5c)
#define X_ORANGE RGB(0xf0, 0x8a, 0x1e)
#define X_RED    RGB(0xe0, 0x2a, 0x2a)
#define X_GREEN  RGB(0x3c, 0xc8, 0x50)
#define X_GOLD   RGB(0xf0, 0xb0, 0x20)
#define X_BLACK  RGB(0, 0, 0)

enum { RG_MODE, RG_BAND, RG_LEFT, RG_KEYS, RG_TITLE, RG_RIGHT, RG_PHASE, RG_INFO, RG_BOTTOM, RG_OVERVIEW, RG_STEMS, RG_PERFORM, RG_N };
static uint16_t *xd_bufs[2];
static uint32_t xd_sig[2][RG_N];
static int xd_b;                                     /* the buffer being drawn: 0 or 1 */

static uint32_t mix(uint32_t h, uint32_t v) { return (h ^ v) * 16777619u; }
static uint32_t mix_s(uint32_t h, const char *s) { while (s && *s) h = mix(h, (uint8_t)*s++); return h; }

/* Whether region `rg` needs drawing for signature `h`; it then counts as drawn. */
static int changed(int rg, uint32_t h)
{
    h |= 1;                                          /* 0 is "never drawn" */
    if (xd_sig[xd_b][rg] == h) return 0;
    xd_sig[xd_b][rg] = h;
    return 1;
}

static void rfill(xdj_rect r, uint16_t c) { fill(r.x0, r.y0, r.x1, r.y1, c); }
static void frame_rect(xdj_rect r, uint16_t c)
{
    fill(r.x0, r.y0, r.x1, r.y0 + 1, c); fill(r.x0, r.y1 - 1, r.x1, r.y1, c);
    fill(r.x0, r.y0, r.x0 + 1, r.y1, c); fill(r.x1 - 1, r.y0, r.x1, r.y1, c);
}
static void text_cc(const font *f, int cx, int cy, const char *s, uint16_t fg, uint16_t bg)   /* centred on (cx, cy) */
{
    text(f, cx - text_width(f, s) / 2, cy - f->h / 2, s, fg, bg);
}
static void tri(int cx, int cy, int r, int dir, uint16_t c)     /* a filled triangle: dir -1 left, 1 right, 2 up, -2 down */
{
    for (int i = 0; i <= r; i++) {
        const int w = dir == 1 || dir == -1 ? i : r - i;
        if (dir == 1)       fill(cx - r / 2 + i, cy - (r - i), cx - r / 2 + i + 1, cy + (r - i) + 1, c);
        else if (dir == -1) fill(cx + r / 2 - i, cy - (r - i), cx + r / 2 - i + 1, cy + (r - i) + 1, c);
        else if (dir == 2)  fill(cx - i, cy - r / 2 + i, cx + i + 1, cy - r / 2 + i + 1, c);
        else                fill(cx - i, cy + r / 2 - i, cx + i + 1, cy + r / 2 - i + 1, c);
        (void)w;
    }
}
static void disc(int cx, int cy, int r0, int r1, uint16_t c)    /* a ring r0..r1 (r0 = 0: a disc) */
{
    for (int y = -r1; y <= r1; y++)
        for (int x = -r1; x <= r1; x++) {
            const int d = x * x + y * y;
            if (d <= r1 * r1 && d >= r0 * r0) fill(cx + x, cy + y, cx + x + 1, cy + y + 1, c);
        }
}

/* A touch key: face, a main label, an optional "- sub" line under it. */
static void xkey(xdj_rect r, const char *main, const char *sub, uint16_t face)
{
    rfill(r, face);
    const int cx = (r.x0 + r.x1) / 2, cy = (r.y0 + r.y1) / 2;
    if (!sub || !*sub) { text_cc(&xf_key, cx, cy, main, X_TEXT, face); return; }
    text_cc(&xf_key, cx, cy - 7, main, X_TEXT, face);
    char t[24] = "- "; int i = 2; for (; *sub && i < 23; sub++) t[i++] = *sub; t[i] = 0;
    text_cc(&xf_cap, cx, cy + 10, t, X_TEXT, face);
}

/* "CUE / LOOP" with bracket ticks out to the rect's ends, over it. */
static void bracket(xdj_rect r, const char *s)
{
    const int y = r.y0 - 8, cx = (r.x0 + r.x1) / 2, tw = text_width(&xf_cap, s) / 2 + 5;
    fill(r.x0, y - 7, r.x1, y + 7, X_BG);
    text_cc(&xf_cap, cx, y, s, X_DIM, X_BG);
    fill(r.x0, y, cx - tw, y + 1, X_FAINT); fill(cx + tw, y, r.x1, y + 1, X_FAINT);
    fill(r.x0, y, r.x0 + 1, y + 4, X_FAINT); fill(r.x1 - 1, y, r.x1, y + 4, X_FAINT);
}

static void xd_left(const dd_xdj *x)
{
    if (!changed(RG_LEFT, mix(mix(mix(mix(mix(7, x->slip), x->linked), x->player), x->source), x->browse_src))) return;
    fill(0, 0, xdj_keys.x0, XDJ_H, X_BG);
    /* The logo cell: a ring and a dot (the unit's rekordbox mark's place), "freedj". */
    rfill(xdj_logo, X_KEY_LO);
    const int cx = (xdj_logo.x0 + xdj_logo.x1) / 2, cy = (xdj_logo.y0 + xdj_logo.y1) / 2 - 9;
    disc(cx, cy, 8, 11, X_TEXT);
    disc(cx, cy, 0, 4, X_TEXT);
    text_cc(&xf_cap, cx, xdj_logo.y1 - 12, "freedj", X_TEXT, X_KEY_LO);
    xkey(xdj_link, "LINK", "", x->browse_src == 2 ? X_BLUE : X_KEY);   /* lit: the list browses it */
    xkey(xdj_usb, "USB", "", x->browse_src == 1 ? X_BLUE : X_KEY);
    if (x->source) {                        /* the source in use: our stick, or a linked player's media */
        const xdj_rect *s = x->source == 2 ? &xdj_link : &xdj_usb;
        fill(s->x0, s->y0, s->x0 + 4, s->y1, X_GREEN);
    }
    /* PLAYER n: dim alone, a blue box once another player is on the link. */
    const uint16_t pb = x->linked ? X_BLUE : X_BG, pc = x->linked ? X_TEXT : X_FAINT;
    rfill(xdj_player, pb);
    const int px = (xdj_player.x0 + xdj_player.x1) / 2;
    text_cc(&xf_cap, px, xdj_player.y0 + 9, "PLAYER", pc, pb);
    char n[4]; put_u(n, x->player, 1);
    text_cc(&xf_big, px, xdj_player.y0 + 40, n, pc, pb);
    xkey(xdj_slip, "SLIP", "", x->slip ? X_BLUE : X_KEY);
}

static void xd_keys(const dd_xdj *x)
{
    if (!changed(RG_KEYS, mix(11, (uint32_t)(x->active_key + 1)))) return;
    static const char *const main[XDJ_KEYS] = {"BROWSE", "TAG LIST", "INFO", "MENU", "PERFORM"};
    static const char *const sub[XDJ_KEYS] = {"SEARCH", "", "LINK INFO", "UTILITY", ""};
    fill(xdj_keys.x0, 0, XDJ_W, xdj_title.y0, X_BG);
    for (int i = 0; i < XDJ_KEYS; i++) xkey(xdj_key(i), main[i], sub[i], x->active_key == i ? X_BLUE : X_KEY);
    const xdj_rect p = xdj_key(XDJ_KEYS - 1);                       /* PERFORM's expand mark */
    const int ex = p.x1 - 14, ey = p.y0 + 6, face = x->active_key == XDJ_KEYS - 1 ? X_BLUE : X_KEY;
    fill(ex, ey, ex + 8, ey + 1, X_TEXT); fill(ex + 7, ey, ex + 8, ey + 8, X_TEXT);
    for (int i = 0; i < 6; i++) fill(ex + 6 - i, ey + 1 + i, ex + 7 - i, ey + 2 + i, X_TEXT);
    (void)face;
}

/* PERFORM's stem pads: lit while the stem plays, dark muted; dim until the
 * track's stems are aligned, the last pad saying why. */
static void xd_stems(const dd_xdj *x)
{
    if (!changed(RG_STEMS, mix(mix(mix(23, x->perform), x->stems), x->stem_on))) return;
#if XDJ_PERFORM_KEYS                        /* PERFORM's own screen (xd_perform): its column, for a track with stems */
    if (!x->perform || !x->stems) return;
#else
    rfill(xdj_stems, X_BG);
    if (!x->perform) return;
#endif
    static const char *const name[XDJ_STEM_PADS] = {"DRUMS", "VOCAL", "HARMONICS", "FULL MIX"};
    const int ready = x->stems == 2;
    for (int i = 0; i < XDJ_STEM_PADS; i++) {
        const xdj_rect r = XDJ_PERFORM_KEYS ? xdj_perform_stem(i) : xdj_stem(i);
        const char *t = name[i];
        uint16_t face = X_KEY_LO, ink = X_FAINT;
        if (i == 3 && !ready) t = x->stems == 1 ? "LOADING" : x->stems == 3 ? "NO MATCH" : "NO STEMS";
        else if (ready && i < 3) { const int on = x->stem_on >> i & 1; face = on ? X_BLUE : X_KEY_LO; ink = on ? X_TEXT : X_DIM; }
        else if (ready) { face = X_KEY; ink = X_TEXT; }
        rfill(r, face);
        const int cx = (r.x0 + r.x1) / 2, cy = (r.y0 + r.y1) / 2;
        const font *f = text_width(&xf_key, t) <= r.x1 - r.x0 - 4 ? &xf_key : &xf_cap;
        text_cc(f, cx, cy, t, ink, face);
    }
}

#if XDJ_PERFORM_KEYS
/* A PERFORM key: its face, a lamp along its top edge (as the unit's), its name. */
static void xlamp_key(xdj_rect r, const char *s, uint16_t face, uint16_t ink, uint16_t lamp)
{
    rfill(r, face);
    fill(r.x0 + 4, r.y0 + 3, r.x1 - 4, r.y0 + 6, lamp);
    text_cc(&xf_key, (r.x0 + r.x1) / 2, (r.y0 + r.y1) / 2 + 2, s, ink, face);
}

/* The XDJ-700's PERFORM keys (its manual, pages 16 and 21). HOT CUE's lamps:
 * green a cue, orange a loop, dark empty; red while REC is on, flashing once
 * recorded; while CALL is on, those still to call flash and the rest are dark. */
static void xd_perform(const dd_xdj *x, int mode)
{
    const int rev = (dd_st->flags & SL_REVERSE) != 0;
    const int flash = x->hot_call || x->hot_new ? x->flash : 0;
    uint32_t h = mix(mix(mix(41, (uint32_t)mode), (uint32_t)rev), x->loop_half_beats);
    h = mix(mix(mix(mix(mix(h, x->hot_rec), x->hot_call), x->hot_loop), x->hot_new), x->hot_saved);
    h = mix(h, (uint32_t)flash);
    for (int i = 0; i < 3; i++) h = mix(h, dd_st->hot_ms[i] != 0xFFFFFFFFu);
    if (!changed(RG_PERFORM, h)) return;
    const uint16_t dark = X_KEY_LO;
    xlamp_key(xdj_rev, "REV", rev ? X_BLUE : X_KEY, X_TEXT, rev ? X_TEXT : dark);
    const int cx = (xdj_rev.x0 + xdj_rev.x1) / 2;
    static const char *const size[XDJ_LOOP_KEYS] = {"1/2", "1", "2", "4", "8", "16"};
    for (int i = 0; i < XDJ_LOOP_KEYS; i++) {
        const xdj_rect r = xdj_loop_key(i, mode);
        const int on = x->loop_half_beats == xdj_loop_half_beats(i);
        rfill(r, on ? X_ORANGE : X_KEY);
        frame_rect(r, X_ORANGE);
        text_cc(&xf_key, (r.x0 + r.x1) / 2, (r.y0 + r.y1) / 2, size[i], on ? X_BLACK : X_TEXT, on ? X_ORANGE : X_KEY);
        if (!i) text_cc(&xf_cap, cx, (r.y0 + r.y1) / 2, "BEAT LOOP", X_DIM, X_BG);
    }
    static const char *const name[XDJ_HOT_PADS + 2] = {"A", "B", "C", "REC", "CALL"};
    for (int i = 0; i < XDJ_HOT_PADS + 2; i++) {
        const xdj_rect r = xdj_hot_key(i, mode);
        uint16_t lamp = dark, face = X_KEY;
        if (i < XDJ_HOT_PADS) {
            const uint16_t kind = x->hot_loop >> i & 1 ? X_ORANGE : X_GREEN;
            if (x->hot_rec) lamp = (x->hot_new >> i & 1) && flash ? dark : X_RED;
            else if (x->hot_call) lamp = (x->hot_saved >> i & 1) && !flash ? kind : dark;
            else if (dd_st->hot_ms[i] != 0xFFFFFFFFu) lamp = kind;
        } else if (i == XDJ_HOT_PADS ? x->hot_rec : x->hot_call) {
            face = i == XDJ_HOT_PADS ? X_RED : X_BLUE; lamp = X_TEXT;
        }
        xlamp_key(r, name[i], face, X_TEXT, lamp);
        if (!i) text_cc(&xf_cap, cx, (r.y0 + r.y1) / 2, "HOT CUE", X_DIM, X_BG);
    }
}
#endif

static void note_glyph(int x, int y, uint16_t c)                /* ♪ at (x, y) its top left, 12 px tall */
{
    disc(x + 3, y + 10, 0, 3, c);
    fill(x + 5, y, x + 7, y + 10, c);
    fill(x + 7, y, x + 11, y + 2, c);
}

static void xd_title(const dd_xdj *x, int have_track, int listing)
{
    const char *t = listing ? (dd_list_title ? dd_list_title : "BROWSE") : have_track ? dd_tr->title : "";
    uint32_t h = mix_s(mix(mix(13, (uint32_t)listing), (uint32_t)have_track), t);
    if (!listing && have_track) h = mix_s(h, dd_tr->key);
    if (!changed(RG_TITLE, h)) return;
    (void)x;
    rfill(xdj_title, X_BAR);
    const int cy = (xdj_title.y0 + xdj_title.y1) / 2;
    if (listing) {                                              /* the list's category, in brackets */
        char b[72] = "[ "; int i = 2; for (const char *s = t; *s && i < 68; s++) b[i++] = *s;
        b[i++] = ' '; b[i++] = ']'; b[i] = 0;
        text(&xf_title, xdj_title.x0 + 10, cy - xf_title.h / 2, b, X_TEXT, X_BAR);
        return;
    }
    if (!have_track) return;
    note_glyph(xdj_title.x0 + 8, cy - 6, X_TEXT);
    text(&xf_title, xdj_title.x0 + 24, cy - xf_title.h / 2, t, X_TEXT, X_BAR);
    if (dd_tr->key[0]) {                                        /* the key, with its badge */
        const int kx = xdj_title.x1 - 10 - text_width(&xf_title, dd_tr->key);
        fill(kx - 24, xdj_title.y0 + (xdj_title.y1 - xdj_title.y0 - 16) / 2, kx - 8, xdj_title.y0 + (xdj_title.y1 - xdj_title.y0 + 16) / 2, X_TEXT);
        text_cc(&xf_cap, kx - 16, cy, "b#", X_BAR, X_TEXT);
        fill(kx - 4, xdj_title.y0 + 2, xdj_title.x1 - 2, xdj_title.y1 - 2, X_BAR);
        text(&xf_title, kx, cy - xf_title.h / 2, dd_tr->key, X_TEXT, X_BAR);
    }
}

/* Bars.beats from `pos` to the next of `ms[0..n)` on the grid; 0 if none ahead. */
static int bars_to(uint32_t pos, const uint32_t *ms, int n, char *out)
{
    uint32_t next = 0xFFFFFFFFu;
    for (int i = 0; i < n; i++) if (ms[i] != 0xFFFFFFFFu && ms[i] > pos && ms[i] < next) next = ms[i];
    if (next == 0xFFFFFFFFu || !dd_tr->beat_us) { out[0] = '-'; out[1] = '-'; out[2] = '.'; out[3] = '-'; out[4] = 0; return 0; }
    const uint32_t beats = (uint32_t)(((uint64_t)(next - pos) * 1000u + dd_tr->beat_us / 2) / dd_tr->beat_us);
    char *p = put_u(out, beats / 4 % 100, 2); *p++ = '.'; put_u(p, beats % 4, 1);
    return 1;
}

static void xd_phase(const dd_xdj *x, uint32_t pos)
{
    /* The bar in the 4-bar phrase, from the grid (beat_in_bar comes with it). */
    int bar = 0;
    if (dd_tr->beat_us && dd_st->beat_in_bar && pos >= dd_tr->first_beat_ms) {
        const uint32_t k = (uint32_t)((uint64_t)(pos - dd_tr->first_beat_ms) * 1000u / dd_tr->beat_us);
        bar = (int)((k + 4 - (dd_st->beat_in_bar - 1)) / 4 % 4) + 1;
    }
    char m[8], hc[8];
    bars_to(pos, x->mem_ms, x->mem_n, m);
    bars_to(pos, dd_st->hot_ms, 3, hc);
    uint32_t h = mix(mix(mix(17, dd_st->beat_in_bar), (uint32_t)bar), x->master);
    h = mix_s(mix_s(h, m), hc);
    if (x->phase_view)
        h = mix(mix(mix(mix(h, 99), x->phase_ours / 8), x->phase_master / 8), (uint32_t)(x->master_bib << 8 | x->master_player));
    if (!changed(RG_PHASE, h)) return;
    const xdj_rect r = xdj_phase;
    fill(r.x0, r.y0, xdj_bars.x1, r.y1, X_BG);
    const int gap = 3, rh = (r.y1 - r.y0 - gap) / 2, cw = (r.x1 - r.x0 - 3 * gap) / 4;
    if (x->phase_view) {
        /* PHASE METER, as freedj-3000's draw_phase_ticks: MASTER PLAYER [n]
           (not when we are the master), then two rows of beat ticks under a
           fixed playhead, 8 beats across: the master's (its beat packets)
           above, ours (the grid) below. A row's downbeat tick is tall, in
           orange (master) or blue (ours); with no phase, a flat line. */
        const int H = r.y1 - r.y0;
        const int lw = text_width(&xf_cap, "MASTER") > text_width(&xf_cap, "PLAYER") ? text_width(&xf_cap, "MASTER") : text_width(&xf_cap, "PLAYER");
        const int tag_w = lw + 4;                          /* the label's width, then the number box */
        if (!x->master) {
            text(&xf_cap, r.x0, r.y0 + 1, "MASTER", X_TEXT, X_BG);
            text(&xf_cap, r.x0, r.y0 + H / 2 + 1, "PLAYER", X_TEXT, X_BG);
            char n[3] = { x->master_player ? (char)('0' + x->master_player % 10) : '-', 0, 0 };
            const xdj_rect gb = { (short)(r.x0 + tag_w), (short)(r.y0 + H / 4 - 2), (short)(r.x0 + tag_w + H / 2 + 4), (short)(r.y0 + H / 4 + H / 2 + 2) };
            rfill(gb, X_GOLD);
            text_cc(&xf_cap, (gb.x0 + gb.x1) / 2, (gb.y0 + gb.y1) / 2, n, X_BLACK, X_GOLD);
        }
        const int x0 = r.x0 + tag_w + H / 2 + 10, w = xdj_bars.x0 - 6 - x0;
        const int beat_px = w / 8, cx = x0 + w / 2;
        const struct { int y; uint16_t ph; int bib; uint16_t col; } rows[2] = {
            { r.y0 + H * 30 / 100 + 4, x->master ? (uint16_t)0xFFFF : x->phase_master, x->master_bib ? x->master_bib : 1, X_ORANGE },
            { r.y0 + H * 78 / 100 + 2, x->phase_ours, dd_st->beat_in_bar ? dd_st->beat_in_bar : 1, X_BLUE },
        };
        for (int k = 0; k < 2; k++) {
            fill(x0, rows[k].y, x0 + w, rows[k].y + 1, X_FAINT);
            if (rows[k].ph == 0xFFFF) continue;
            for (int i = -4; i <= 4; i++) {
                const int tx = cx + (i * 1000 - (int)rows[k].ph) * beat_px / 1000;
                if (tx < x0 || tx > x0 + w - 2) continue;
                const int is_bar = ((i + rows[k].bib - 1) % 4 + 4) % 4 == 0;
                const int len = is_bar ? H * 40 / 100 : H * 22 / 100;
                fill(tx, rows[k].y - len, tx + 2, rows[k].y, is_bar ? rows[k].col : X_DIM);
            }
        }
        fill(cx - 1, r.y0, cx + 1, r.y1, X_TEXT);          /* the playhead */
    } else for (int i = 0; i < 4; i++) {
        const xdj_rect top = { (short)(r.x0 + i * (cw + gap)), r.y0, (short)(r.x0 + i * (cw + gap) + cw), (short)(r.y0 + rh) };
        const xdj_rect bot = { top.x0, (short)(r.y0 + rh + gap), top.x1, (short)(r.y0 + 2 * rh + gap) };
        if (bar == i + 1) rfill(top, X_BLUE); else frame_rect(top, X_BLUE_D);
        if (dd_st->beat_in_bar == i + 1) rfill(bot, x->master ? X_ORANGE : X_BLUE); else frame_rect(bot, X_BLUE);
    }
    const int bx = xdj_bars.x0, row = (xdj_bars.y1 - xdj_bars.y0) / 2;
    text(&xf_key, bx, xdj_bars.y0 + row / 2 - xf_key.h / 2, m, X_ORANGE, X_BG);
    text(&xf_cap, bx + 44, xdj_bars.y0 + row / 2 - xf_cap.h / 2 + 1, "Bars", X_ORANGE, X_BG);
    text(&xf_key, bx, xdj_bars.y0 + row + row / 2 - xf_key.h / 2, hc, X_BLUE, X_BG);
    text(&xf_cap, bx + 44, xdj_bars.y0 + row + row / 2 - xf_cap.h / 2 + 1, "Bars", X_BLUE, X_BG);
}

static void xd_right(const dd_xdj *x, int mode, int zoomed)
{
    const int perform = mode >= XDJ_M_PERFORM;
    if (!changed(RG_RIGHT, mix(mix(19, (uint32_t)zoomed), perform ? 2u + x->quantize + 2u * x->grid : 0u))) return;
    fill(xdj_cueloop.x0 - 4, xdj_title.y1 + 2, XDJ_W, xdj_sync.y0 - 2, X_BG);
    bracket(xdj_cueloop, "CUE / LOOP");
    xkey(xdj_half(xdj_cueloop, 0), "DELETE", "", X_KEY);
    xkey(xdj_half(xdj_cueloop, 1), "MEMORY", "", X_KEY);
    bracket(xdj_call, "CALL");
    const xdj_rect l = xdj_half(xdj_call, 0), r = xdj_half(xdj_call, 1);
    rfill(l, X_KEY); rfill(r, X_KEY);
    tri((l.x0 + l.x1) / 2, (l.y0 + l.y1) / 2, 9, -1, X_TEXT);
    tri((r.x0 + r.x1) / 2, (r.y0 + r.y1) / 2, 9, 1, X_TEXT);
    if (perform) {                                          /* QUANTIZE: red when on, grey for a track without a grid */
        const uint16_t face = x->quantize && x->grid ? X_RED : x->grid ? X_KEY : X_KEY_LO;
        rfill(xdj_quantize, face);
        text_cc(&xf_key, (xdj_quantize.x0 + xdj_quantize.x1) / 2, (xdj_quantize.y0 + xdj_quantize.y1) / 2, "QUANTIZE", x->grid ? X_TEXT : X_FAINT, face);
        return;
    }
    /* ZOOM - GRID: ZOOM lit (GRID ADJUST isn't there yet). */
    const int mid = (xdj_zoom.x0 + xdj_zoom.x1) / 2, cy = (xdj_zoom.y0 + xdj_zoom.y1) / 2;
    fill(xdj_zoom.x0, xdj_zoom.y0, mid, xdj_zoom.y1, X_BLUE);
    fill(mid, xdj_zoom.y0, xdj_zoom.x1, xdj_zoom.y1, X_KEY_LO);
    text_cc(&xf_cap, (xdj_zoom.x0 + mid) / 2, cy, "ZOOM", X_TEXT, X_BLUE);
    text_cc(&xf_cap, (mid + xdj_zoom.x1) / 2, cy, "- GRID", X_DIM, X_KEY_LO);
}

static void xd_info(const dd_xdj *x, uint32_t pos, int have_track)
{
    const uint32_t shown = dd_time_elapsed ? pos : (dd_tr->length_ms > pos ? dd_tr->length_ms - pos : 0);
    char mmss[8], ms[6], tempo[12];
    char *p = put_u(mmss, have_track ? shown / 60000 % 100 : 0, 2); *p++ = ':'; put_u(p, have_track ? shown / 1000 % 60 : 0, 2);
    ms[0] = '.'; put_u(ms + 1, have_track ? shown % 1000 : 0, 3);
    {   /* the tempo: "0.00", "+1.25", "-6.00" */
        const int v = (dd_st->flags & SL_RESET) ? 0 : dd_st->tempo_c;
        char *q = tempo;
        if (v) *q++ = v < 0 ? '-' : '+';
        const uint32_t a = (uint32_t)(v < 0 ? -v : v);
        q = put_u(q, a / 100, 1); *q++ = '.'; put_u(q, a % 100, 2);
    }
    uint32_t h = mix_s(mix_s(mix_s(23, mmss), ms), tempo);
    h = mix(mix(mix(mix(mix(h, x->sync), x->master), x->quantize), x->auto_cue), (uint32_t)dd_time_elapsed);
    h = mix(mix(mix(h, x->track_no), dd_st->flags & SL_KEYLOCK), (uint32_t)have_track);
    if (!changed(RG_INFO, h)) return;
    const int y0 = xdj_track.y0, y1 = xdj_track.y1, base = y1 - 4;
    fill(xdj_keys.x0, y0 - 6, xdj_sync.x0 - 2, y1 + 2, X_BG);   /* (to 400: the overview's own starts at 401) */
    /* TRACK */
    text(&xf_cap, xdj_track.x0, y0 + 3, "TRACK", X_TEXT, X_BG);
    char tn[6]; if (x->track_no) put_u(tn, x->track_no % 1000, 2); else { tn[0] = '-'; tn[1] = '-'; tn[2] = 0; }
    text(&xf_big, xdj_track.x0, base - xf_big.h, tn, X_TEXT, X_BG);
    if (x->auto_cue) { frame_rect(xdj_acue, X_TEXT); text_cc(&xf_cap, (xdj_acue.x0 + xdj_acue.x1) / 2, (xdj_acue.y0 + xdj_acue.y1) / 2, "A.CUE", X_TEXT, X_BG); }
    /* the time, with QUANTIZE over it */
    const int tcx = (xdj_time.x0 + xdj_time.x1) / 2;
    text_cc(&xf_cap, tcx, y0 + 9, x->quantize ? "QUANTIZE : 1" : "QUANTIZE : -", X_ORANGE, X_BG);
    if (!dd_time_elapsed) text(&xf_cap, xdj_time.x0, y0 + 3, "REMAIN", X_TEXT, X_BG);
    const int tw = text_width(&xf_big, mmss) + text_width(&xf_mid, ms);
    const int tx = text(&xf_big, tcx - tw / 2, base - xf_big.h, mmss, X_TEXT, X_BG);
    text(&xf_mid, tx, base - xf_mid.h - 3, ms, X_TEXT, X_BG);
    /* TEMPO, the MT pill, the percentage */
    text(&xf_cap, xdj_tempo.x0, y0 + 3, "TEMPO", X_TEXT, X_BG);
    if (dd_st->flags & SL_KEYLOCK) { rfill(xdj_mt, X_RED); text_cc(&xf_cap, (xdj_mt.x0 + xdj_mt.x1) / 2, (xdj_mt.y0 + xdj_mt.y1) / 2, "MT", X_TEXT, X_RED); }
    else { frame_rect(xdj_mt, X_FAINT); text_cc(&xf_cap, (xdj_mt.x0 + xdj_mt.x1) / 2, (xdj_mt.y0 + xdj_mt.y1) / 2, "MT", X_FAINT, X_BG); }
    text_right(&xf_title, xdj_tempo.x1, base - xf_title.h - 2, "%", X_TEXT, X_BG);
    text_right(&xf_big, xdj_tempo.x1 - 14, base - xf_big.h, tempo, X_TEXT, X_BG);
    /* SYNC / MASTER */
    xkey(xdj_sync, "SYNC", "INST.D.", x->sync ? X_BLUE : X_KEY);
    xkey(xdj_master, "MASTER", "", x->master ? X_GOLD : X_KEY);
    if (x->master) text_cc(&xf_key, (xdj_master.x0 + xdj_master.x1) / 2, (xdj_master.y0 + xdj_master.y1) / 2, "MASTER", X_BLACK, X_GOLD);
}

static void xd_overview(const dd_xdj *x, uint32_t pos, int have_track)
{
    const xdj_rect o = xdj_overview;
    const int W = o.x1 - o.x0;
    const int here = have_track && dd_tr->length_ms ? (int)((uint64_t)pos * W / dd_tr->length_ms) : -1;
    /* the columns whose peaks are in: it fills in as the track decodes */
    const uint32_t cols = dd_preview_n ? (uint32_t)W + 1u   /* rekordbox's: whole at once */
                        : dd_tr->peaks ? (uint32_t)((uint64_t)(dd_peaks_max < dd_tr->peaks ? dd_peaks_max : dd_tr->peaks) * W / dd_tr->peaks) : 0;
    uint32_t h = mix(mix(mix(29, (uint32_t)here), cols), dd_st->cue_ms);
    for (int i = 0; i < x->mem_n; i++) h = mix(h, x->mem_ms[i]);
    for (int i = 0; i < 3; i++) h = mix(h, dd_st->hot_ms[i]);
    h = mix(mix(h, (uint32_t)have_track), dd_tr->length_ms);
    if (!changed(RG_OVERVIEW, h)) return;
    /* Its strip only, y 401..454: the info row ends at 400 and NEEDLE SEARCH
     * starts at 455. (Clearing into them made the two buffers differ there,
     * and the screen flicker as they alternated.) */
    if (!have_track) { fill(o.x0 - 6, o.y0 - 5, o.x1 + 6, o.y1 + 7, X_BG); return; }
    /* The margins round it (the playhead's overhang, the cue triangles);
     * the strip itself paints every pixel (overview_in). */
    fill(o.x0 - 6, o.y0 - 5, o.x1 + 6, o.y0, X_BG);
    fill(o.x0 - 6, o.y1, o.x1 + 6, o.y1 + 7, X_BG);
    fill(o.x0 - 6, o.y0, o.x0, o.y1, X_BG);
    fill(o.x1, o.y0, o.x1 + 6, o.y1, X_BG);
    overview_in(pos, o.x0, o.x1, o.y0, o.y1, X_BG, X_RED, 3);
    /* memory cues: orange triangles under it; hot cues: green, over it */
    for (int i = 0; i < x->mem_n; i++)
        if (dd_tr->length_ms) tri(o.x0 + (int)((uint64_t)x->mem_ms[i] * W / dd_tr->length_ms), o.y1 + 4, 4, 2, X_ORANGE);
    for (int i = 0; i < 3; i++)
        if (dd_st->hot_ms[i] != 0xFFFFFFFFu && dd_tr->length_ms)
            tri(o.x0 + (int)((uint64_t)dd_st->hot_ms[i] * W / dd_tr->length_ms), o.y0 - 3, 4, -2, X_GREEN);
}

static void xd_bottom(const dd_xdj *x)
{
    char b[12];
    if (dd_st->bpm_c) fmt_c(b, dd_st->bpm_c); else { b[0] = '-'; b[1] = '-'; b[2] = '-'; b[3] = '.'; b[4] = '-'; b[5] = 0; }
    uint32_t h = mix(mix(mix_s(31, b), dd_st->range), x->master);
    h = mix(h, x->linked);
    if (!changed(RG_BOTTOM, h)) return;
    /* NEEDLE SEARCH */
    rfill(xdj_needle, X_KEY_LO);
    text_cc(&xf_cap, (xdj_needle.x0 + xdj_needle.x1) / 2, (xdj_needle.y0 + xdj_needle.y1) / 2,
            x->linked ? "NEEDLE COUNTDOWN" : "NEEDLE SEARCH", X_TEXT, X_KEY_LO);
    /* the tempo range: a red badge, "±10" (± drawn: it isn't in the font) */
    fill(xdj_range.x0 - 2, xdj_range.y0 - 2, xdj_range.x1 + 2, xdj_range.y1 + 2, X_BG);
    rfill(xdj_range, X_RED);
    char r[8];
    if (dd_st->range >= 100) { r[0] = 'W'; r[1] = 'I'; r[2] = 'D'; r[3] = 'E'; r[4] = 0; }
    else put_u(r, dd_st->range, 1);
    const int rw = text_width(&xf_key, r) + (dd_st->range >= 100 ? 0 : 10);
    int rx = (xdj_range.x0 + xdj_range.x1 - rw) / 2;
    const int ry = (xdj_range.y0 + xdj_range.y1) / 2;
    if (dd_st->range < 100) {
        fill(rx + 1, ry - 4, rx + 8, ry - 3, X_TEXT); fill(rx + 4, ry - 7, rx + 5, ry, X_TEXT);
        fill(rx + 1, ry + 2, rx + 8, ry + 3, X_TEXT);
        rx += 10;
    }
    text(&xf_key, rx, ry - xf_key.h / 2, r, X_TEXT, X_RED);
    /* BPM: integer large, the tenth smaller, "BPM" (or MASTER) under it */
    const uint16_t face = x->master ? X_GOLD : X_KEY_LO, ink = x->master ? X_BLACK : X_TEXT;
    rfill(xdj_bpm, face);
    int dot = 0; while (b[dot] && b[dot] != '.') dot++;
    char ip[8]; for (int i = 0; i < dot && i < 7; i++) ip[i] = b[i]; ip[dot < 7 ? dot : 7] = 0;
    const int base = xdj_bpm.y1 - 14;
    const int bx = text(&xf_bpm, xdj_bpm.x0 + 6, base - xf_bpm.h, ip, dd_st->bpm_c ? ink : X_DIM, face);
    text(&xf_key, bx, base - xf_key.h - 3, b + dot, dd_st->bpm_c ? ink : X_DIM, face);
    text_right(&xf_cap, xdj_bpm.x1 - 4, xdj_bpm.y1 - 3 - xf_cap.h, x->master ? "MASTER" : "BPM", ink, face);
}

/* The list (BROWSE, MENU) over the middle band. */
static void xd_list(void)
{
    uint32_t h = mix(mix(37, (uint32_t)dd_browse_sel), (uint32_t)dd_browse_rows);
    for (int i = 0; i < dd_browse_rows; i++) { h = mix_s(h, dd_browse_titles[i]); if (dd_browse_keys) h = mix_s(h, dd_browse_keys[i]); }
    h = mix(h, (uint32_t)dd_browse_base);
    if (!changed(RG_BAND, h)) return;
    const xdj_rect b = xdj_band;
    fill(b.x0, b.y0, b.x1 + 6, xdj_track.y0 - 8, X_BG);
    for (int i = 0; i < dd_browse_rows && i < XDJ_LIST_ROWS; i++) {
        const int y = b.y0 + XDJ_LIST_HEAD + i * XDJ_LIST_ROW, on = i == dd_browse_sel;
        const uint16_t bg = on ? X_TEXT : X_BG, fg = on ? X_BAR : X_TEXT;
        if (on) fill(b.x0, y, b.x1, y + XDJ_LIST_ROW - 2, X_TEXT);
        else fill(b.x0, y + XDJ_LIST_ROW - 1, b.x1, y + XDJ_LIST_ROW, X_KEY_LO);   /* a rule under each row */
        int kx = b.x1 - 24;
        if (dd_browse_keys && dd_browse_keys[i] && dd_browse_keys[i][0]) {
            kx -= text_width(&xf_key, dd_browse_keys[i]);
            text(&xf_key, kx, y + (XDJ_LIST_ROW - 2 - xf_key.h) / 2, dd_browse_keys[i], on ? X_BAR : X_DIM, bg);
        }
        /* the title, cut at the key column */
        char t[96]; int n = 0, w = 0;
        for (const char *s = dd_browse_titles[i]; s && *s && n < 95; s++) {
            if (*s < 32 || *s >= 127) continue;
            const int cw = xf_key.w[*s - 32];
            if (b.x0 + 10 + w + cw > kx - 10) break;
            t[n++] = *s; w += cw;
        }
        t[n] = 0;
        text(&xf_key, b.x0 + 10, y + (XDJ_LIST_ROW - 2 - xf_key.h) / 2, t, fg, bg);
        if (on) tri(b.x1 - 10, y + (XDJ_LIST_ROW - 2) / 2, 7, -1, X_BAR);    /* the unit's marker */
    }
}

/* Time spent per part of the XDJ frame (us, summed until the caller clears
 * them), with the clock the caller supplies: none, no timing. */
uint32_t (*dd_clock)(void);
uint32_t dd_xprof[DD_XPROF_N];
static uint32_t xp_t;
static void xp(int i) { if (dd_clock) { const uint32_t t = dd_clock(); dd_xprof[i] += t - xp_t; xp_t = t; } }

static void draw_xdj(const dd_xdj *x, uint32_t pos)
{
    if (dd_clock) xp_t = dd_clock();
    /* Which buffer: a new one is drawn whole, from the ground up. */
    if (dd_fb == xd_bufs[0]) xd_b = 0;
    else if (dd_fb == xd_bufs[1]) xd_b = 1;
    else {
        xd_b = !xd_bufs[0] ? 0 : !xd_bufs[1] ? 1 : 0;
        xd_bufs[xd_b] = dd_fb;
        for (int i = 0; i < RG_N; i++) xd_sig[xd_b][i] = 0;
        fill(0, 0, XDJ_W, XDJ_H, X_BG);
    }
    const int have = dd_st->flags & SL_LOADED, listing = dd_browsing;
    /* The middle band changes hands between the list and the deck view:
     * clear it, and what sits in it is drawn again. */
    const int mode = xdj_mode(listing, x->perform, x->stems != 0);
    if (changed(RG_MODE, mode == XDJ_M_LIST ? 2 : mode == XDJ_M_PLAY ? 4 : mode == XDJ_M_PERFORM ? 8 : 16)) {
        fill(xdj_keys.x0, xdj_title.y1, xdj_cueloop.x0 - 4, xdj_track.y0 - 8, X_BG);
        xd_sig[xd_b][RG_PHASE] = 0;
        xd_sig[xd_b][RG_BAND] = 0;                   /* and the list draws itself next */
        xd_sig[xd_b][RG_STEMS] = 0;
        xd_sig[xd_b][RG_PERFORM] = 0;
    }
    xp(0);
    xd_left(x);
    xd_keys(x);
    xd_title(x, have, listing);
    xd_right(x, mode, dd_mspp < dd_L->ms_per_px);
    xp(1);
    if (listing) xd_list();
    else {
        xd_phase(x, pos);
        xd_stems(x);
#if XDJ_PERFORM_KEYS
        if (mode >= XDJ_M_PERFORM) xd_perform(x, mode);
#endif
        xp(2);
        const int strip = mode >= XDJ_M_PERFORM;            /* PERFORM's waveform is a short strip */
        const xdj_rect w = strip ? xdj_strip(mode) : xdj_wave;
        if (have) {
            dd_wx0 = w.x0; dd_wx1 = w.x1; dd_wy0 = w.y0; dd_wy1 = w.y1;
            dd_whx = (w.x0 + w.x1) / 2;
            dd_winset = strip ? 5 : 14; dd_wbar = strip ? 4 : 12; dd_wbeat = strip ? 2 : 6; dd_wdim = 0; dd_wbg = X_BG;
            draw_wave(pos);
        } else rfill(w, X_BG);
    }
    xp(3);
    xd_info(x, pos, have);
    xp(4);
    xd_overview(x, pos, have);
    xp(5);
    xd_bottom(x);
    xp(6);
}
#endif /* FONT_XDJ */

void dd_overlay(const char *s)
{
    if (!dd_fb || !dd_L) return;
#ifdef FONT_XDJ
    if (xd_bufs[0] && (dd_fb == xd_bufs[0] || dd_fb == xd_bufs[1])) {
        /* as wide as the longest readout (fps and the load meters) */
        const int w = text_width(&xf_cap, "00 fps  CPU 100%  DSP 100%") + 8;
        const int x0 = XDJ_W - w < xdj_bpm.x0 ? XDJ_W - w : xdj_bpm.x0;
        fill(x0, xdj_bpm.y1 + 2, XDJ_W, XDJ_H, X_BG);
        text_right(&xf_cap, XDJ_W - 4, XDJ_H - xf_cap.h - 4, s, X_DIM, X_BG);
        return;
    }
#endif
    const int w = text_width(&font_label, "000 fps");
    fill(dd_L->w - 4 - w, dd_L->h - font_label.h - 2, dd_L->w, dd_L->h, C_BG);
    text_right(&font_label, dd_L->w - 4, dd_L->h - font_label.h - 2, s, C_DIM, C_BG);
}

void dd_draw(const dd_frame *f, uint32_t pos)
{
    dd_fb = f->fb; dd_L = f->l; dd_st = f->st; dd_tr = f->tr; dd_peaks = f->peaks; dd_peaks_max = f->peaks_max;
    dd_preview = f->preview; dd_preview_n = f->preview_n;
    dd_color = f->colors; dd_color_max = f->colors_max; dd_color_per_sec = f->color_per_sec;
    dd_browsing = f->browsing; dd_browse_titles = f->browse_titles; dd_browse_keys = f->browse_keys;
    dd_browse_rows = f->browse_rows; dd_browse_sel = f->browse_sel;
    dd_browse_total = f->browse_total; dd_browse_base = f->browse_base;
    dd_mspp = f->wave_ms_per_px ? f->wave_ms_per_px : f->l->ms_per_px;
    dd_list_title = f->list_title; dd_time_elapsed = f->time_elapsed;
    dd_wx0 = 0; dd_wx1 = dd_L->w; dd_wy0 = dd_L->wave_y0; dd_wy1 = dd_L->wave_y1; dd_whx = dd_L->head_x;
    dd_winset = 0; dd_wbar = dd_L->tick_bar; dd_wbeat = dd_L->tick_beat; dd_wdim = 1; dd_wbg = C_BG;
#ifdef FONT_XDJ
    if (f->xdj) { draw_xdj(f->xdj, pos); return; }
#endif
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
