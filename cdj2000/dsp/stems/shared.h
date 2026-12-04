/* What the XDJ's main board (SH-4) and our C6747 program share: addresses
 * and the stems' page jobs. Included by dsp/stems/main.c (the DSP) and
 * main/dsp_c6747.cpp (FreeDJ). See dsp/stems/main.c. */
#pragma once
#include <stdint.h>

#define DSPX_ENTRY      0xC0100000u     /* the program, linked here (SDRAM) */
#define DSPX_CTL        0x11818F00u     /* audio control block (as dsp/audio_c6747.s) */
#define DSPX_RING       0x11819000u     /* PCM from the main board: 8192 words */
#define DSPX_PP         0x11821000u     /* ping-pong buffer for McASP1 (L2) */
#define DSPX_HALF       512u            /* frames a half */
#define DSPX_MONITOR    0x11818000u

/* Stems: a job per role (drums, vocal, harmonics, full mix). The main board
 * writes a page's FLAC into IN(r), fills the job and sets state POSTED; we
 * decode it, halve its rate (the Q14 half-band of p4/deck/main/
 * stemstream.cpp, its taps given in the header), put the frames we can
 * make so far into OUT(r), and set DONE (or ERROR). The rate halving keeps
 * its history between a role's pages, so its output runs on across them;
 * RESET starts it again at a page (a seek). */
#define DSPX_SHARED     0xC0800000u
#define DSPX_HDR        DSPX_SHARED                     /* struct dspx_hdr */
#define DSPX_JOB(r)     (DSPX_SHARED + 0x100u + 0x80u * (r))
#define DSPX_IN(r)      (DSPX_SHARED + 0x10000u + 0x40000u * (r))   /* 256 KB each */
#define DSPX_OUT(r)     (DSPX_SHARED + 0x110000u + 0x20000u * (r))  /* 128 KB: 32768 frames */
#define DSPX_ROLES      4
#define DSPX_IN_BYTES   0x40000u
#define DSPX_OUT_FRAMES 32768u
#define DSPX_MAGIC      0x584A4446u     /* 'FDJX': the stems program runs */

enum { DSPX_IDLE = 0, DSPX_POSTED = 1, DSPX_BUSY = 2, DSPX_DONE = 3, DSPX_ERROR = 4 };
enum { DSPX_RESET = 1, DSPX_LAST = 2, DSPX_HALVE = 4 };

struct dspx_hdr {
    uint32_t magic;                     /* DSPX_MAGIC once ready */
    uint32_t now;                       /* TSCL (cycles), as of work's last update */
    uint32_t busy_cycles;               /* TSCL cycles spent on jobs (for the console) */
    uint32_t work;                      /* TSCL cycles spent on anything but waiting: the load meter */
    int32_t  tapq[16];                  /* the half-band's odd taps, Q14 (main board) */
};

struct dspx_job {
    uint32_t state;
    uint32_t flags;                     /* DSPX_RESET | DSPX_LAST | DSPX_HALVE */
    uint32_t in_len;                    /* bytes of FLAC frames in IN */
    uint32_t page_frames;               /* frames the page holds */
    int32_t  src_base;                  /* RESET: the page's first source frame */
    int32_t  out_first;                 /* RESET: the first output frame wanted;
                                           then (ours) the first in OUT */
    uint32_t out_count;                 /* (ours) frames in OUT */
    uint32_t err;                       /* (ours) the decoder's status, or a line number */
    uint32_t cycles;                    /* (ours) TSCL cycles the job took */
    uint32_t in_sum;                    /* (ours) the sum of IN's words as we read them (a check) */
    uint32_t err_at;                    /* (ours) the byte of IN a decode failed at */
    uint32_t pad[5];
    uint8_t  streaminfo[36];            /* the role's STREAMINFO body (34 bytes) */
};
