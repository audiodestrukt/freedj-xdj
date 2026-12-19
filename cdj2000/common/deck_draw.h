/* The deck's screen, drawn into a 16-bit framebuffer: shared by the
 * CDJ-2000's display processor (gui/gui.c, the Blackfin, RGB555 at 480x234)
 * and the XDJ-1000MK2's main board (main/screen_lcdc.cpp, the SH7724's
 * LCDC, RGB565 at 800x480).  One design; each screen gives its layout, its
 * fonts (tools/font.py bakes a set per screen into its build's font.h) and
 * its pixel format (DD_RGB565 defined: RGB565, else RGB555).
 *
 * What it shows: the title and PAUSE/REV/LOOP; the waveform round a fixed
 * playhead with the beat grid, the cue, hot cues A-C and the loop; the whole
 * track's overview with where the playhead is; REMAIN, the beat in the bar,
 * TEMPO and its range, MASTER TEMPO, TEMPO RESET and BPM.  See docs/screen.md. */
#pragma once
#include <stdint.h>
#include "screen_link.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    int w, h;                               /* the framebuffer (its line is w pixels) */
    int top_h, title_x, title_y, flag_y;    /* the title bar */
    int head_x, wave_y0, wave_y1;           /* the waveform: the playhead's x, its band */
    int ms_per_px;                          /* the waveform's zoom */
    int tick_bar, tick_beat;                /* grid ticks' length at the band's edges */
    int cue_tri;                            /* the cue triangle's height */
    int hot_h, hot_w, hot_dx, hot_dy;       /* a hot cue's bar, and its letter from the bar */
    int ov_y0, ov_y1, ov_mark;              /* the overview's band, the playhead marker's overhang */
    int info_y;                             /* the readouts' row */
    int remain_x, big_dy;                   /* REMAIN's x, the big numbers below their labels */
    int beat_x, beat_step, beat_box, beat_dy;   /* the four beat boxes */
    int tempo_x, tempo_dy, mt_dy, reset_dy; /* TEMPO and what goes under it */
    int key_x, key_y;                       /* the musical-key readout */
    int browse_y0, browse_row_h, browse_rows_max;  /* the touch browse list */
    int margin;                             /* from the screen's sides */
} dd_layout;

/* What the XDJ-1000MK2 skin shows beyond the shared state (dd_frame.xdj). */
typedef struct {
    uint8_t sync, master, slip, quantize, linked, auto_cue;
    uint8_t player;                         /* our Link player number */
    int8_t  active_key;                     /* top key lit: 0 BROWSE .. 4 PERFORM, -1 none */
    uint16_t track_no;                      /* the loaded track's number, 0 = none */
    uint8_t source;                         /* read from: 0 nothing, 1 our USB, 2 a linked player (LINK) */
    uint8_t browse_src;                     /* the list browses: 0 none or everything, 1 our USB, 2 LINK (that key lit) */
    uint8_t mem_n;                          /* memory cues (ms), up to 8 */
    uint32_t mem_ms[8];
    uint8_t perform;                        /* PERFORM is up: the stem pads, or the XDJ-700's screen */
    uint8_t stems;                          /* 0 none for this track, 1 aligning, 2 ready, 3 refused */
    uint8_t stem_on;                        /* bit per stem (drums, vocal, harmonics): playing */
    uint8_t hot_rec, hot_call;              /* the XDJ-700's PERFORM: REC / CALL is on */
    uint8_t hot_loop, hot_new, hot_saved;   /* bits A-C: a loop; recorded since REC came on; still to CALL */
    uint8_t loop_half_beats;                /* the beat loop playing, in half beats (0 none) */
    uint8_t grid;                           /* the track has a beat grid (QUANTIZE needs one) */
    uint8_t flash;                          /* 0 / 1 in turn: the flashing pads' phase */
    uint8_t phase_view;                     /* the PHASE METER where the beat count is */
    uint16_t phase_ours, phase_master;      /* thousandths into the beat: ours, the master's; 0xFFFF none */
    uint8_t master_bib, master_player;      /* the master's beat in its bar, its player number */
} dd_xdj;

typedef struct {
    uint16_t *fb;                           /* the buffer drawn into */
    const dd_layout *l;
    const sl_state *st;
    const sl_track *tr;
    const uint8_t *peaks;                   /* the track's peaks, 0-255, tr->peaks of them */
    uint32_t peaks_max;                     /* how many the buffer holds */
    const uint16_t *colors;                 /* PWV5 colour columns, tr->colors of them (may be NULL) */
    uint32_t colors_max;                    /* how many the buffer holds */
    uint32_t color_per_sec;                 /* colour columns per second (0 = no colour) */
    int have_track;
    int browsing;                           /* draw the browse list instead of the deck */
    const char *const *browse_titles;       /* the visible window of row titles */
    const char *const *browse_keys;         /* per-row key (may be NULL / have NULL rows) */
    int browse_rows;                        /* rows in the window */
    int browse_sel;                         /* window index highlighted, -1 none */
    int browse_total, browse_base;          /* total tracks; the window's first index */
    int wave_ms_per_px;                     /* detailed-waveform zoom (0 = layout default) */
    const char *list_title;                 /* browse/menu bar title (NULL = "BROWSE") */
    int time_elapsed;                       /* big readout: elapsed instead of remaining */
    const dd_xdj *xdj;                      /* the XDJ-1000MK2 skin (NULL: the plain layout) */
    const uint8_t *preview;                 /* rekordbox's overview (PWAV, height in bits 0-4), drawn at once; NULL: the peaks */
    int preview_n;                          /* its columns (400) */
} dd_frame;

/* The CDJ-2000's 480x234 and the XDJ-1000MK2's 800x480. */
extern const dd_layout dd_cdj2000, dd_xdj1000mk2;

/* One frame at playhead `pos_ms` (the caller runs it on between updates). */
/* XDJ frame timing: mode, side keys, phase+stems, waveform, info, overview, bottom. */
#define DD_XPROF_N 8
extern uint32_t (*dd_clock)(void);
extern uint32_t dd_xprof[DD_XPROF_N];
void dd_draw(const dd_frame *f, uint32_t pos_ms);
/* A small debug line (the frame rate), bottom right of the frame dd_draw just drew. */
void dd_overlay(const char *s);

#ifdef __cplusplus
}
#endif
