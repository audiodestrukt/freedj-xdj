/* The XDJ-1000MK2 playback screen's layout: one table of rects that the
 * drawing (common/deck_draw.c, draw_xdj) and the touch routing
 * (main/engine.cpp) both read, so a key is pressed where it is drawn.
 *
 * Measured by freedj-3000 off a photograph of the unit (its
 * crates/app/src/screen.rs `layout()`, as fractions of the screen; and
 * docs/reference/xdj-1000mk2-screens.md), here in pixels at 800 x 480.
 * Plain C, usable from C++. */
#pragma once

typedef struct { short x0, y0, x1, y1; } xdj_rect;   /* [x0, x1) x [y0, y1) */

#define XDJ_W 800
#define XDJ_H 480
/* fractions of the screen to pixels */
#define XX(f) ((short)((f) * XDJ_W + 0.5))
#define XY(f) ((short)((f) * XDJ_H + 0.5))
#define XR(a, b, c, d) { XX(a), XY(b), XX(c), XY(d) }

/* The left column's right edge and the right column's left edge. */
#define XDJ_LC 0.092
#define XDJ_RC 0.805

/* What a touch can land on. */
enum xdj_hit {
    XDJ_NONE = 0,
    XDJ_LINK, XDJ_USB, XDJ_SLIP,
    XDJ_KEY_BROWSE, XDJ_KEY_TAGLIST, XDJ_KEY_INFO, XDJ_KEY_MENU, XDJ_KEY_PERFORM,
    XDJ_PHASE, XDJ_WAVE, XDJ_ZOOM,
    XDJ_DELETE, XDJ_MEMORY, XDJ_CALL_PREV, XDJ_CALL_NEXT,
    XDJ_TIME, XDJ_MT, XDJ_SYNC, XDJ_MASTER,
    XDJ_OVERVIEW, XDJ_RANGE,
    XDJ_LIST,                       /* the browse / menu list in the middle band */
    XDJ_STEM,                       /* + 0..3: DRUMS, VOCAL, HARMONICS, FULL MIX (PERFORM) */
    /* The XDJ-700's PERFORM keys. */
    XDJ_HOT = XDJ_STEM + 4,         /* + 0..2: HOT CUE A, B, C */
    XDJ_HOT_REC = XDJ_HOT + 3, XDJ_HOT_CALL, XDJ_REV, XDJ_QUANTIZE,
    XDJ_BEATLOOP,                   /* + 0..5: 1/2, 1, 2, 4, 8, 16 beats */
};

/* The XDJ-700's PERFORM takes the middle band over with the unit's own keys
 * (its manual, page 16); on the XDJ-1000MK2 PERFORM puts the stem pads beside
 * the waveform. */
#ifdef BOARD_XDJ700
#define XDJ_PERFORM_KEYS 1
#else
#define XDJ_PERFORM_KEYS 0
#endif

/* What the middle band shows: the drawing and the touch routing both ask
 * xdj_mode(). */
enum xdj_mode { XDJ_M_PLAY = 0, XDJ_M_LIST, XDJ_M_PERFORM, XDJ_M_PERFORM_STEMS /* with the stem column */ };
static inline int xdj_mode(int listing, int perform, int stems)
{
    if (listing) return XDJ_M_LIST;
    if (!XDJ_PERFORM_KEYS || !perform) return XDJ_M_PLAY;
    return stems ? XDJ_M_PERFORM_STEMS : XDJ_M_PERFORM;
}

static const xdj_rect
    xdj_logo     = XR(0.004, 0.010, XDJ_LC - 0.004, 0.225),
    xdj_link     = XR(0.004, 0.240, XDJ_LC - 0.004, 0.440),
    xdj_usb      = XR(0.004, 0.452, XDJ_LC - 0.004, 0.655),
    xdj_player   = XR(0.004, 0.690, XDJ_LC - 0.004, 0.830),
    xdj_slip     = XR(0.004, 0.865, XDJ_LC - 0.004, 0.985),
    xdj_keys     = XR(XDJ_LC + 0.006, 0.010, 0.996, 0.120),
    xdj_title    = XR(XDJ_LC + 0.006, 0.130, 0.996, 0.200),
    xdj_phase    = XR(0.305, 0.232, 0.595, 0.308),
    xdj_bars     = XR(0.610, 0.232, XDJ_RC, 0.308),
    xdj_wave     = XR(0.190, 0.340, 0.785, 0.660),
    xdj_cueloop  = XR(XDJ_RC + 0.006, 0.318, 0.996, 0.440),
    xdj_call     = XR(XDJ_RC + 0.006, 0.478, 0.996, 0.600),
    xdj_zoom     = XR(XDJ_RC + 0.030, 0.622, 0.972, 0.655),
    xdj_track    = XR(0.125, 0.690, 0.215, 0.830),
    xdj_acue     = XR(0.230, 0.768, 0.320, 0.808),
    xdj_time     = XR(0.350, 0.690, 0.600, 0.830),
    xdj_tempo    = XR(0.630, 0.690, 0.790, 0.830),
    xdj_sync     = XR(XDJ_RC + 0.006, 0.692, 0.897, 0.808),
    xdj_master   = XR(0.903, 0.692, 0.996, 0.808),
    xdj_overview = XR(0.127, 0.846, 0.776, 0.934),
    xdj_needle   = XR(0.127, 0.948, 0.776, 0.982),
    xdj_range    = XR(0.806, 0.853, 0.867, 0.892),
    xdj_bpm      = XR(0.885, 0.846, 0.996, 0.945),
    /* The band BROWSE / MENU take over: under the title bar, above the info
     * row, between the columns (the CUE/LOOP and CALL keys stay up). */
    xdj_band     = XR(XDJ_LC + 0.006, 0.212, XDJ_RC - 0.008, 0.672),
    /* PERFORM's stem pads: a column in the gap left of the waveform. */
    xdj_stems    = XR(XDJ_LC + 0.008, 0.232, 0.182, 0.660),
    /* MT: a pill right of the TEMPO caption. */
    xdj_mt       = { XX(0.630) + 46, XY(0.690) + 2, XX(0.630) + 70, XY(0.690) + 16 };

/* The top row's five keys, equal widths with a 2 px gap. */
#define XDJ_KEYS 5
static inline xdj_rect xdj_key(int i)
{
    const int gap = 2, w = (xdj_keys.x1 - xdj_keys.x0 - gap * (XDJ_KEYS - 1)) / XDJ_KEYS;
    xdj_rect r = xdj_keys;
    r.x0 = (short)(xdj_keys.x0 + i * (w + gap));
    r.x1 = (short)(i == XDJ_KEYS - 1 ? xdj_keys.x1 : r.x0 + w);
    return r;
}

/* The stem pads, top to bottom: DRUMS, VOCAL, HARMONICS, FULL MIX. */
#define XDJ_STEM_PADS 4
static inline xdj_rect xdj_stem(int i)
{
    const int gap = 4, h = (xdj_stems.y1 - xdj_stems.y0 - gap * (XDJ_STEM_PADS - 1)) / XDJ_STEM_PADS;
    xdj_rect r = xdj_stems;
    r.y0 = (short)(xdj_stems.y0 + i * (h + gap));
    r.y1 = (short)(r.y0 + h);
    return r;
}

/* The XDJ-700's PERFORM, as the unit's: the phase meter keeps its place; under
 * it REV and a short waveform, then BEAT LOOP's six keys, then HOT CUE's A, B,
 * C, REC and CALL. Ours besides: the stem pads, a column at the right while
 * the track has stems (mode XDJ_M_PERFORM_STEMS), the rest narrower for it. */
#define XDJ_P_X0 150                    /* the keys' left edge; the rows' names are left of it */
#define XDJ_P_X1(mode) ((mode) == XDJ_M_PERFORM_STEMS ? 552 : 636)
static const xdj_rect
    xdj_rev      = { 82, 154, 142, 204 },
    xdj_quantize = { 649, 296, 797, 326 };  /* the right column, where ZOOM - GRID is on the playback screen */
static inline xdj_rect xdj_strip(int mode) { const xdj_rect r = { XDJ_P_X0, 154, (short)XDJ_P_X1(mode), 204 }; return r; }
#define XDJ_LOOP_KEYS 6
static inline xdj_rect xdj_loop_key(int i, int mode)
{
    const int gap = 4, w = (XDJ_P_X1(mode) - XDJ_P_X0 - gap * (XDJ_LOOP_KEYS - 1)) / XDJ_LOOP_KEYS, x = XDJ_P_X0 + i * (w + gap);
    const xdj_rect r = { (short)x, 212, (short)(x + w), 256 };
    return r;
}
/* BEAT LOOP's sizes, in half beats. */
static inline int xdj_loop_half_beats(int i) { return 1 << i; }
/* HOT CUE's row: 0..2 the cues, 3 REC, 4 CALL (these two 3/4 as wide). */
#define XDJ_HOT_PADS 3
static inline xdj_rect xdj_hot_key(int i, int mode)
{
    const int gap = 6, u = (XDJ_P_X1(mode) - XDJ_P_X0 - gap * 4) / 18;      /* 3 x 4 units and 2 x 3 */
    const int x = XDJ_P_X0 + (i < 3 ? i * (4 * u + gap) : 3 * (4 * u + gap) + (i - 3) * (3 * u + gap));
    const xdj_rect r = { (short)x, 266, (short)(x + (i < 3 ? 4 : 3) * u), 320 };
    return r;
}
static inline xdj_rect xdj_perform_stem(int i)
{
    const xdj_rect r = { 560, (short)(154 + i * 42), 636, (short)(154 + i * 42 + 40) };
    return r;
}

/* A two-key rect's halves (DELETE | MEMORY, ◀ | ▶). */
static inline xdj_rect xdj_half(xdj_rect r, int i)
{
    const int w = (r.x1 - r.x0 - 2) / 2;
    r.x0 = (short)(r.x0 + i * (w + 2));
    r.x1 = (short)(r.x0 + w);
    return r;
}

/* The browse / menu list: rows of this height down the band (the title bar
 * above it carries the list's category, as on the unit). */
#define XDJ_LIST_HEAD 0
#define XDJ_LIST_ROW  28
#define XDJ_LIST_ROWS ((xdj_band.y1 - xdj_band.y0 - XDJ_LIST_HEAD) / XDJ_LIST_ROW)

static inline int xdj_in(xdj_rect r, int x, int y) { return x >= r.x0 && x < r.x1 && y >= r.y0 && y < r.y1; }

/* What (x, y) lands on. `mode`: what has the middle band (xdj_mode). */
static inline int xdj_hit_test(int x, int y, int mode)
{
    if (xdj_in(xdj_link, x, y)) return XDJ_LINK;
    if (xdj_in(xdj_usb, x, y)) return XDJ_USB;
    if (xdj_in(xdj_slip, x, y)) return XDJ_SLIP;
    if (xdj_in(xdj_keys, x, y)) {
        for (int i = 0; i < XDJ_KEYS; i++) if (xdj_in(xdj_key(i), x, y)) return XDJ_KEY_BROWSE + i;
        return XDJ_NONE;
    }
    if (xdj_in(xdj_half(xdj_cueloop, 0), x, y)) return XDJ_DELETE;
    if (xdj_in(xdj_half(xdj_cueloop, 1), x, y)) return XDJ_MEMORY;
    if (xdj_in(xdj_half(xdj_call, 0), x, y)) return XDJ_CALL_PREV;
    if (xdj_in(xdj_half(xdj_call, 1), x, y)) return XDJ_CALL_NEXT;
    if (mode == XDJ_M_LIST) { if (xdj_in(xdj_band, x, y)) return XDJ_LIST; }
    else if (mode >= XDJ_M_PERFORM) {
        if (xdj_in(xdj_phase, x, y)) return XDJ_PHASE;
        if (xdj_in(xdj_strip(mode), x, y)) return XDJ_WAVE;
        if (xdj_in(xdj_rev, x, y)) return XDJ_REV;
        if (xdj_in(xdj_quantize, x, y)) return XDJ_QUANTIZE;
        for (int i = 0; i < XDJ_LOOP_KEYS; i++) if (xdj_in(xdj_loop_key(i, mode), x, y)) return XDJ_BEATLOOP + i;
        for (int i = 0; i < XDJ_HOT_PADS + 2; i++) if (xdj_in(xdj_hot_key(i, mode), x, y)) return XDJ_HOT + i;
        if (mode == XDJ_M_PERFORM_STEMS)
            for (int i = 0; i < XDJ_STEM_PADS; i++) if (xdj_in(xdj_perform_stem(i), x, y)) return XDJ_STEM + i;
    } else {
        if (xdj_in(xdj_phase, x, y)) return XDJ_PHASE;
        if (xdj_in(xdj_wave, x, y)) return XDJ_WAVE;
        if (xdj_in(xdj_zoom, x, y)) return XDJ_ZOOM;
        if (!XDJ_PERFORM_KEYS)
            for (int i = 0; i < XDJ_STEM_PADS; i++) if (xdj_in(xdj_stem(i), x, y)) return XDJ_STEM + i;
    }
    if (xdj_in(xdj_mt, x, y)) return XDJ_MT;
    if (xdj_in(xdj_time, x, y)) return XDJ_TIME;
    if (xdj_in(xdj_sync, x, y)) return XDJ_SYNC;
    if (xdj_in(xdj_master, x, y)) return XDJ_MASTER;
    /* The overview, with a little slack above and below for a finger. */
    if (x >= xdj_overview.x0 && x < xdj_overview.x1 && y >= xdj_overview.y0 - 6 && y < xdj_needle.y1) return XDJ_OVERVIEW;
    if (xdj_in(xdj_range, x, y)) return XDJ_RANGE;
    return XDJ_NONE;
}

/* The list row under y, or -1. */
static inline int xdj_list_row(int y)
{
    const int r = y - xdj_band.y0 - XDJ_LIST_HEAD;
    return r < 0 ? -1 : r / XDJ_LIST_ROW;
}
