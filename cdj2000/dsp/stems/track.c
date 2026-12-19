/* The track's decode on the DSP (docs/xdj-dsp-engine.md, stage 3): the
 * main board's jobs of MP3 frames (backspin-dj/mpeg-decoders, as
 * p4/deck/main/stream.cpp's Mp3Source used on the SH-4), FLAC frames
 * (lossless-decoders, the stems' decoder: FlacSource) or PCM, into the
 * track ring the renderer reads; a peak byte a 128 frames back for the
 * waveform. A job is decoded a frame a call, between the audio's turns. */
#include <stdint.h>
#include "shared.h"
#include "mp3.h"
#include "lossless_flac.h"

#define REG(a) (*(volatile uint32_t *)(a))
#define L2WBAR  0x01844000u
#define L2WWC   0x01844004u
#define L2IBAR  0x01844018u
#define L2IWC   0x0184401Cu
static void wb(const void *p, uint32_t bytes) { REG(L2WBAR) = (uint32_t)p; REG(L2WWC) = (bytes + 3) / 4; while (REG(L2WWC)) { } }
static void inv(const void *p, uint32_t bytes) { REG(L2IBAR) = (uint32_t)p; REG(L2IWC) = (bytes + 3) / 4; while (REG(L2IWC)) { } }
static inline uint32_t tscl(void) { uint32_t x; __asm__ volatile("mvc .S2 TSCL, %0" : "=b"(x)); return x; }

int32_t track_lo, track_hi;                     /* what the ring holds (render.c) */

static struct mpeg_mp3_state st;
static struct mpeg_mp3_scratch scr;
static float pl[MPEG_MP3_MAX_FRAME_SAMPLES], pr[MPEG_MP3_MAX_FRAME_SAMPLES];
static struct lossless_flac_stream_info fsi;   /* a FLAC job's STREAMINFO */
static int32_t fl[DSPX_TFLAC_BLOCK], fr[DSPX_TFLAC_BLOCK];
static struct dspx_tjob *const job = (struct dspx_tjob *)DSPX_TJOB;
static uint8_t *const peaks = (uint8_t *)DSPX_TPEAKS;
static int busy;
static uint32_t at_fr, skip, kept, nbins, t0;
static int32_t t, bin0;
static int32_t back, bk_lo, bk_hi;              /* DSPX_T_BACK: the job is one; the frames made before the ring's */

static inline int16_t s16(float v)
{
    const float x = v * 32768.0f;
    if (x >= 32767.0f) return 32767;
    if (x <= -32768.0f) return -32768;
    return (int16_t)(x >= 0 ? x + 0.5f : x - 0.5f);
}

/* A FLAC sample to 16 bits: 24-bit (or more than 16) rounded, fewer shifted up. */
static inline int16_t f16(int32_t v)
{
    const int b = fsi.bits_per_sample;
    if (b > 16) {
        const int s = b - 16;
        v = (v + (1 << (s - 1))) >> s;
        if (v > 32767) v = 32767;
    } else if (b < 16) {
        v <<= 16 - b;
    }
    return (int16_t)v;
}

static inline void put(int16_t l, int16_t r)
{
    if (skip) { skip--; return; }
    if (kept >= job->count) return;
    ((uint32_t *)DSPX_TRACK)[(uint32_t)t & (DSPX_TFRAMES - 1)] = (uint16_t)l | (uint32_t)(uint16_t)r << 16;
    const int a0 = l < 0 ? -l : l, a1 = r < 0 ? -r : r, a = a0 > a1 ? a0 : a1;
    const uint8_t v = a >= 32640 ? 255 : (uint8_t)(a >> 7);
    uint8_t *pk = &peaks[(t >> 7) - bin0];
    if (v > *pk) *pk = v;
    t++; kept++;
}

/* The frames written, [first, t), out to SDRAM: the main board reads some
   back (stem alignment), past our caches. */
static void wb_frames(int32_t a, int32_t b)
{
    if (b <= a) return;
    const uint32_t s0 = (uint32_t)a & (DSPX_TFRAMES - 1), n = (uint32_t)(b - a);
    const uint32_t first = n < DSPX_TFRAMES - s0 ? n : DSPX_TFRAMES - s0;
    wb((const void *)(DSPX_TRACK + 4 * s0), 4 * first);
    if (first < n) wb((const void *)DSPX_TRACK, 4 * (n - first));
}

static void done(uint32_t state, uint32_t err)
{
    wb_frames(job->first, t);
    wb(peaks, nbins);
    if (back) {
        bk_hi = t;
        if (state == DSPX_DONE && bk_lo < track_lo && bk_hi >= track_lo) track_lo = bk_lo;
    } else {
        track_hi = t;
        if (track_hi - track_lo > (int32_t)DSPX_TFRAMES) track_lo = track_hi - (int32_t)DSPX_TFRAMES;
    }
    job->made = kept; job->err = err; job->cycles = tscl() - t0;
    wb(job, 64);
    job->state = state;
    wb(job, 4);
    busy = 0;
}

/* True while a job is part done. */
int track_poll(void)
{
    if (!busy) {
        inv(job, 4);
        if (job->state != DSPX_POSTED) return 0;
        inv(job, sizeof *job);
        t0 = tscl();
        back = (job->flags & DSPX_T_BACK) != 0;
        t = back ? bk_hi : track_hi; kept = nbins = 0;       /* refused: nothing made */
        if (job->len > DSPX_TIN_BYTES || job->nfr > DSPX_TMAXFR) { done(DSPX_ERROR, 1000 + __LINE__); return 0; }
        inv((const void *)DSPX_TIN, job->len);
        if ((job->flags & DSPX_T_FLAC) && (job->len < DSPX_TFLAC_INFO
                || lossless_flac_parse_stream_info((const uint8_t *)DSPX_TIN, 34, &fsi) != LOSSLESS_FLAC_OK
                || fsi.max_block_size > DSPX_TFLAC_BLOCK)) { done(DSPX_ERROR, 1000 + __LINE__); return 0; }
        if (job->flags & DSPX_T_RESET) {
            if (back) {                          /* their room, from the ring's far end */
                bk_lo = bk_hi = job->first;
                if (track_hi - bk_lo > (int32_t)DSPX_TFRAMES) track_hi = bk_lo + (int32_t)DSPX_TFRAMES;
            } else if ((job->flags & DSPX_T_KEEP) && job->first >= track_lo && job->first <= track_hi) track_hi = job->first;
            else track_lo = track_hi = job->first;
            if (job->flags & DSPX_T_MP3) mpeg_mp3_init(&st);
        } else if (job->first != (back ? bk_hi : track_hi)) { done(DSPX_ERROR, 1000 + __LINE__); return 0; }   /* doesn't follow on */
        t = job->first; skip = job->skip; kept = 0; at_fr = 0;
        bin0 = t >> 7;
        nbins = job->count ? (uint32_t)(((t + (int32_t)job->count - 1) >> 7) - bin0 + 1) : 0;
        memset(peaks, 0, nbins);
        job->state = DSPX_BUSY;
        wb(job, 4);
        busy = 1;
        return 1;
    }
    const int mono = (job->flags & DSPX_T_MONO) != 0;
    if (job->flags & DSPX_T_PCM) {               /* 16-bit PCM: 4096 frames a call */
        const int16_t *in = (const int16_t *)(DSPX_TIN + (mono ? 2 : 4) * at_fr);
        uint32_t i, n = job->count - kept;
        if (n > 4096) n = 4096;
        for (i = 0; i < n; i++, in += mono ? 1 : 2) put(in[0], mono ? in[0] : in[1]);
        at_fr += n;
        if (kept >= job->count) done(DSPX_DONE, 0);
        return 1;
    }
    if (at_fr >= job->nfr || kept >= job->count) { done(DSPX_DONE, 0); return 1; }
    const uint32_t o = job->off[at_fr++];
    if (o >= job->len) { done(DSPX_ERROR, 1000 + __LINE__); return 1; }
    if (job->flags & DSPX_T_FLAC) {              /* a FLAC frame a call */
        const int fm = mono || fsi.channels == 1;
        struct lossless_flac_frame_info fi;
        const uint32_t st = lossless_flac_decode_frame(&fsi, (const uint8_t *)DSPX_TIN + o, job->len - o, fl,
                                                       fsi.channels == 2 ? fr : 0, DSPX_TFLAC_BLOCK, &fi);
        uint32_t i;
        if (st != LOSSLESS_FLAC_OK) {            /* keep time: the frame's length, from the next one's start */
            struct lossless_flac_frame_header h;
            const uint32_t n = lossless_flac_parse_frame_header(&fsi, (const uint8_t *)DSPX_TIN + o, job->len - o, &h)
                               == LOSSLESS_FLAC_OK ? h.block_size : fsi.max_block_size;
            for (i = 0; i < n; i++) put(0, 0);
            return 1;
        }
        for (i = 0; i < fi.block_size; i++) put(f16(fl[i]), f16(fm ? fl[i] : fr[i]));
        return 1;
    }
    struct mpeg_mp3_frame_info info;
    uint32_t n = mpeg_mp3_decode_planar(&st, &scr, (const uint8_t *)DSPX_TIN + o, job->len - o, pl, pr, &info);
    uint32_t i;
    if (!n) { n = job->spf; for (i = 0; i < n; i++) put(0, 0); return 1; }   /* keep time */
    const int m = mono || info.channels == 1;
    for (i = 0; i < n; i++) put(s16(pl[i]), s16(m ? pl[i] : pr[i]));
    return 1;
}
