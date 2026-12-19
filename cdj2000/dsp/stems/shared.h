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
enum { DSPX_RESET = 1, DSPX_LAST = 2, DSPX_HALVE = 4, DSPX_DIRECT = 8 };
/* DSPX_DIRECT (roles 0-2, with the render engine): the page's frames go on
   to the track's rate (as stemstream.cpp's Conv::pull) and into the role's
   ring, DSPX_RING_AT(1 + role), not to OUT; t_next says how far. */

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
    uint32_t mid_rate, track_rate;      /* DIRECT: the page's frame rate (after halving) and the track's */
    int32_t  t0, offset;                /* DIRECT + RESET: the first track frame to make; stem frame = track frame + offset */
    int32_t  t_next;                    /* (ours) DIRECT: the next track frame the ring lacks */
};

/* ---- the audio engine (docs/xdj-dsp-engine.md) ----------------------------
 * The main board sends a render command per 256-frame block instead of
 * PCM; we render it (varispeed, scratch or key lock, the stems mixed in)
 * into the PCM ring (DSPX_RING) the DAC is fed from. The track and the
 * stems sit in rings here, indexed by track frame (slot = frame & mask),
 * uploaded by the main board; it publishes the range each holds, after the
 * frames (we invalidate what changed before reading). What the main board
 * writes and what we write are on separate cache lines: a write-back of a
 * line of ours never carries a stale copy of its words over them. */
#define DSPX_VERSION    2u                              /* in dspx_eng_out.version: render commands */
#define DSPX_ENG_IN     (DSPX_SHARED + 0x400u)          /* struct dspx_eng_in: the main board writes */
#define DSPX_ENG_OUT    (DSPX_SHARED + 0x480u)          /* struct dspx_eng_out: we write */
#define DSPX_CMDS       0xC0A00000u                     /* DSPX_NCMD x 128 bytes */
#define DSPX_NCMD       64u
#define DSPX_CMD(i)     (DSPX_CMDS + 128u * ((i) & (DSPX_NCMD - 1)))
#define DSPX_RFRAMES    (1u << 20)                      /* frames a ring holds (23.8 s at 44.1 kHz) */
#define DSPX_RINGS      4                               /* 0 the track (at DSPX_TRACK since stage 3), 1-3 the stems (drums, vocal, harmonics) */
#define DSPX_RING_AT(k) (0xC1000000u + 0x400000u * (k)) /* stereo int16 frames, L in the low half */
#define DSPX_BLOCK      256u                            /* frames a command renders */

enum { DSPX_M_SILENCE = 0, DSPX_M_PITCH = 1, DSPX_M_SCRATCH = 2, DSPX_M_KEYLOCK = 3 };
enum { DSPX_C_KLSYNC = 1, DSPX_C_LOOP = 2, DSPX_C_REVERSE = 4 };

struct dspx_eng_in {
    uint32_t cmd_w;                     /* commands written (the next goes to DSPX_CMD(cmd_w)) */
    uint32_t frames;                    /* the track's length */
    int32_t  lo[DSPX_RINGS], hi[DSPX_RINGS];   /* each ring holds frames [lo, hi) */
    uint32_t flush_to;                  /* a cue: commands before this one are dropped, and the PCM queued */
    uint32_t pad[21];
};

struct dspx_eng_out {
    uint32_t version;                   /* DSPX_VERSION */
    uint32_t cmd_r;                     /* commands rendered */
    uint32_t hits, misses;              /* stem reads served / missed (the original played) */
    double   kl_pos;                    /* key lock's input cursor after the last command */
    int32_t  kl_held;                   /* frames key lock holds (input and output), for sync */
    uint32_t render_cycles;             /* TSCL spent rendering (the console) */
    uint32_t pad[24];
};

struct dspx_cmd {
    uint32_t seq, mode, flags, mask;    /* mask: the stems the mix takes */
    double   pos, step;                 /* the block's first frame; frames per output frame */
    double   loop_start, loop_end;      /* DSPX_C_LOOP */
    double   target;                    /* scratch: where the playhead chases to */
    float    speed;                     /* key lock */
    float    a0, a1, c0[3], c1[3];      /* the mix at the block's start and end: a*track + sum c*stem */
    float    chase, max_speed;          /* scratch */
    uint32_t pad[3];
};

/* ---- the track's decode (docs/xdj-dsp-engine.md, stage 3) --------------
   The main board reads the track's file and sends its bytes a job at a
   time: whole MP3 or FLAC frames (their offsets in TIN), or 16-bit PCM (a
   WAV). A FLAC job's TIN starts with the stream's STREAMINFO body (34
   bytes, in DSPX_TFLAC_INFO). We decode into the track ring, and give back
   a peak a 128 frames. */
#define DSPX_TJOB       (DSPX_SHARED + 0x500u)          /* struct dspx_tjob */
#define DSPX_TIN        0xC0A10000u                     /* the job's bytes */
#define DSPX_TIN_BYTES  0x10000u
#define DSPX_TPEAKS     0xC0A20000u                     /* the job's peaks: a byte per 128 frames from first / 128 */
/* The track ring: stereo int16 frames, L in the low half. The XDJ-700's
   C6747 has 32 MB of SDRAM (stock's loader sets up and clears just that),
   where 0xC2000000 is 0xC0000000 again: the ring wrote over this program
   from 6 s into the track. There it takes 8 MB below the stems' rings
   (DSPX_RING_AT(0) is unused since stage 3), and engine.cpp's window
   shrinks to match. */
#if defined(BOARD_XDJ700) || defined(DSPX_SDRAM_32MB)
#define DSPX_TRACK      0xC0C00000u
#define DSPX_TFRAMES    (1u << 21)                      /* 8 MB: 47 s at 44.1 kHz */
#define DSPX_SDRAM_END  0xC2000000u                     /* 32 MB from 0xC0000000 */
#else
#define DSPX_TRACK      0xC2000000u
#define DSPX_TFRAMES    (1u << 23)                      /* 32 MB: 190 s at 44.1 kHz */
#define DSPX_SDRAM_END  0xC4000000u                     /* 64 MB (the XDJ-1000MK2) */
#endif
#define DSPX_TWINDOW    (DSPX_TFRAMES * 4u)             /* bytes: engine.cpp's decode window, which the ring holds */
/* Past DSPX_SDRAM_END an address wraps round onto the program (tools/
   test_dsp_layout.py checks the whole map; these, every build). */
#ifdef __cplusplus
#define DSPX_ASSERT static_assert
#else
#define DSPX_ASSERT _Static_assert
#endif
DSPX_ASSERT(DSPX_TRACK + DSPX_TWINDOW <= DSPX_SDRAM_END, "the track ring ends inside the DSP's SDRAM");
DSPX_ASSERT(DSPX_RING_AT(DSPX_RINGS - 1) + DSPX_RFRAMES * 4u <= DSPX_SDRAM_END, "the stems' rings end inside the DSP's SDRAM");
DSPX_ASSERT(DSPX_TRACK + DSPX_TWINDOW <= DSPX_RING_AT(1) || DSPX_TRACK >= DSPX_RING_AT(DSPX_RINGS - 1) + DSPX_RFRAMES * 4u,
            "the track ring clear of the stems' rings");

/* Where a sample sits in the 32-bit word McASP1 sends (DSPX_RING): the top
   16 bits, left justified, on both decks. Stock 1.15 on the XDJ-700 fills
   its McASP1 buffer with 24-bit samples in bits 31..8 (read off the deck
   while it played), whatever its DAC's register 18 = 0x00 means there. */
#define DSPX_DAC_SHIFT  16
#define DSPX_DAC_WORD(s)  ((uint32_t)(uint16_t)(s) << DSPX_DAC_SHIFT)
#define DSPX_DAC_SAMPLE(w) ((int16_t)((w) >> DSPX_DAC_SHIFT))
#define DSPX_TMAXFR     48u                             /* MP3 frames a job */
enum { DSPX_T_RESET = 1, DSPX_T_MP3 = 2, DSPX_T_PCM = 4, DSPX_T_MONO = 8, DSPX_T_FLAC = 16,
       DSPX_T_KEEP = 32,       /* with RESET: what the ring holds before `first` stays */
       DSPX_T_BACK = 64 };     /* frames before the ring's (reverse): the ring's too once they reach its start */
#define DSPX_TFLAC_INFO 36u                             /* FLAC: STREAMINFO's room at TIN's start */
#define DSPX_TFLAC_BLOCK 16384u                         /* FLAC: the largest block (FLAC's subset) */

struct dspx_tjob {
    uint32_t state;                     /* DSPX_IDLE .. DSPX_ERROR, as a stem job */
    uint32_t flags;                     /* DSPX_T_* */
    uint32_t len;                       /* bytes in TIN */
    uint32_t nfr;                       /* MP3 or FLAC frames */
    uint32_t skip;                      /* decoded frames to drop first (a seek's pre-roll) */
    int32_t  first;                     /* the track frame the first kept one is */
    uint32_t count;                     /* frames to keep */
    uint32_t spf;                       /* MP3: samples a frame (a lost frame is that much silence) */
    uint32_t made, err, cycles;         /* (ours) */
    uint32_t pad[5];
    uint32_t off[DSPX_TMAXFR];          /* MP3, FLAC: each frame's offset in TIN */
};
