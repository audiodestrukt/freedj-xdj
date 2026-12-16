/* FreeDJ's program for the XDJ-1000MK2's DSP (a TI C6747): the deck's audio
 * out, as dsp/audio_c6747.s did, and the stems' FLAC pages decoded and
 * brought to the track's rate here rather than on the main board's SH-4
 * (which can make one stem in real time; this makes all four).
 *
 * Started by the monitor (dsp/monitor_c6747.s) after the main board loads
 * us into SDRAM. Stock's program is gone by then, but what it set going in
 * the EDMA is not: first we stop all of it, so its transfers don't run on
 * into memory that is now ours.
 *
 * Audio: as dsp/audio_c6747.s, with halves of DSPX_HALF frames (the main
 * loop decodes between them, a FLAC frame at a time). The control block's
 * halves count stays in 16-frame units, as FreeDJ expects.
 * Stems: dsp/stems/shared.h. */
#include <stdint.h>
#include "shared.h"
#include "lossless_flac.h"

#define REG(a) (*(volatile uint32_t *)(a))

/* EDMA3 channel controller and McASP1 (SPRUGP9, SPRUFM1). */
#define ECR     0x01C01008u
#define ECRH    0x01C0100Cu
#define EECR    0x01C01028u
#define EECRH   0x01C0102Cu
#define EESR    0x01C01030u
#define SECR    0x01C01040u
#define SECRH   0x01C01044u
#define IECR    0x01C01058u
#define IECRH   0x01C0105Cu
#define IESR    0x01C01060u
#define IPR     0x01C01068u
#define ICR     0x01C01070u
#define ICRH    0x01C01074u
#define QEECR   0x01C01088u
#define QSECR   0x01C01094u
#define SET3    0x01C04060u
#define SET64   0x01C04800u
#define SET65   0x01C04820u
#define XGBLCTL1 0x01D040A0u
#define XSTAT1  0x01D040C0u
#define MCASP1_DAT 0x01D06000u
/* Cache: block operations on L2 (and L1D with it), and SDRAM's MAR. */
#define L2WBAR  0x01844000u
#define L2WWC   0x01844004u
#define L2IBAR  0x01844018u
#define L2IWC   0x0184401Cu
#define MAR_C0  0x01848300u
#define MAR_C1  0x01848304u

void render_poll(void);                          /* dsp/stems/render.c */
int track_poll(void);                            /* dsp/stems/track.c */
#define MAR_C2  0x01848308u
#define MAR_C3  0x0184830Cu

/* (Words where both ends allow: the MP3 decoder clears and copies kilobytes a frame.) */
void *memset(void *d, int c, uint32_t n)
{
    uint8_t *p = d;
    if (!(((uint32_t)p | n) & 3)) { uint32_t *w = d, v = (uint8_t)c * 0x01010101u; n >>= 2; while (n--) *w++ = v; return d; }
    while (n--) *p++ = (uint8_t)c;
    return d;
}
void *memcpy(void *d, const void *s, uint32_t n)
{
    if (!(((uint32_t)d | (uint32_t)s | n) & 3)) { uint32_t *p = d; const uint32_t *q = s; n >>= 2; while (n--) *p++ = *q++; return d; }
    uint8_t *p = d; const uint8_t *q = s;
    while (n--) *p++ = *q++;
    return d;
}
void *memmove(void *d, const void *s, uint32_t n)
{
    uint8_t *p = d; const uint8_t *q = s;
    if (p < q) while (n--) *p++ = *q++; else { p += n; q += n; while (n--) *--p = *--q; }
    return d;
}

static void wc_wait(uint32_t wc) { while (REG(wc)) { } }
static void writeback(const void *p, uint32_t bytes) { REG(L2WBAR) = (uint32_t)p; REG(L2WWC) = (bytes + 3) / 4; wc_wait(L2WWC); }
static void invalidate(const void *p, uint32_t bytes) { REG(L2IBAR) = (uint32_t)p; REG(L2IWC) = (bytes + 3) / 4; wc_wait(L2IWC); }

static inline uint32_t tscl(void) { uint32_t x; __asm__ volatile("mvc .S2 TSCL, %0" : "=b"(x)); return x; }

/* ---- audio out ---------------------------------------------------------- */

static volatile uint32_t *const ctl = (volatile uint32_t *)DSPX_CTL;
static uint32_t half_free;                       /* halves finished: its low bit is the free half */

static void param(uint32_t set, uint32_t src, uint32_t link)
{
    REG(set + 0) = 0x00103000u;                  /* TCINTEN, TCC 3, A-synchronised */
    REG(set + 4) = src;
    REG(set + 8) = (2u * DSPX_HALF) << 16 | 4u;  /* BCNT words, ACNT 4 bytes */
    REG(set + 12) = MCASP1_DAT;
    REG(set + 16) = 4;                           /* SRCBIDX 4, DSTBIDX 0 */
    REG(set + 20) = (2u * DSPX_HALF) << 16 | link;
    REG(set + 24) = 0;
    REG(set + 28) = 1;
}

static void audio_start(void)
{
    uint32_t i;
    for (i = 0; i < 14; i++) if (i != 5) ctl[i] = 0;   /* ctl[5]: the monitor's address (main board) */
    for (i = 0; i < 4u * DSPX_HALF; i++) REG(DSPX_PP + 4 * i) = 0;
    param(SET3, DSPX_PP, 0x4820);
    param(SET64, DSPX_PP, 0x4820);
    param(SET65, DSPX_PP + 8u * DSPX_HALF, 0x4800);
    REG(ICR) = 8;
    REG(IESR) = 8;
    /* McASP1's transmitter, started again in TI's order (SPRUFM1): it went
       unfed while stock's EDMA was stopped, and a McASP that underran
       asks for no more data until it is. Its clocks and format are stock's,
       left as they are. Clocks (XHCLKRST, XCLKRST), its status cleared,
       the EDMA's event on, the serialisers cleared (XSRCLR: their first
       request, which a later clear of the event would lose), then the
       state machine (XSMRST) and frame sync (XFRST). */
    REG(XGBLCTL1) = 0;
    REG(XGBLCTL1) = 0x0300;
    for (i = 0; i < 100000 && (REG(XGBLCTL1) & 0x0300) != 0x0300; i++) { }
    REG(XSTAT1) = 0xFFFF;
    REG(ECR) = 8;                                /* stale requests out, then the channel on: */
    REG(EESR) = 8;                               /* releasing the serialisers asks for the first word */
    REG(XGBLCTL1) = 0x0700;
    for (i = 0; i < 100000 && (REG(XGBLCTL1) & 0x0700) != 0x0700; i++) { }
    REG(XGBLCTL1) = 0x0F00;
    REG(XGBLCTL1) = 0x1F00;
}

static void audio_poll(void)
{
    if (!(REG(IPR) & 8)) return;
    uint32_t *pp = (uint32_t *)(DSPX_PP + ((half_free & 1) ? 8u * DSPX_HALF : 0));
    const volatile uint32_t *ring = (const volatile uint32_t *)DSPX_RING;
    uint32_t w = ctl[1], r = ctl[2], i;
    for (i = 0; i < 2u * DSPX_HALF; i++) {
        if (r == w) { pp[i] = 0; continue; }
        pp[i] = ring[r];
        r = (r + 1) & 8191u;
    }
    ctl[2] = r;
    ctl[3] += DSPX_HALF / 16;
    half_free++;
    REG(ICR) = 8;
}

/* ---- stems -------------------------------------------------------------- */

enum { kHalf = 31, kTaps = 16, kBlock = 16384, kSrcFrames = 32768 + 128, kMidFrames = DSPX_OUT_FRAMES + 64 };

/* What each stem's ring holds (DIRECT): track frames [stem_lo, stem_hi),
   for render.c. */
int32_t stem_lo[3], stem_hi[3];

struct role {
    int phase;                                   /* 0 none, 1 decoding, 2 making output, 3 to the track's rate (DIRECT) */
    uint32_t at, got;                            /* bytes of IN read, frames decoded */
    int32_t src_base, src_n;                     /* source frames held: [src_base, src_base + src_n) */
    int32_t m;                                   /* the next output frame */
    int32_t out_first;
    uint32_t out_n;
    uint32_t t0;
    struct lossless_flac_stream_info si;
    int16_t src[2 * kSrcFrames];
    /* DIRECT: mid-rate frames [mid_base, mid_base + mid_n), and the next
       track frame t, at mid frame k + rem / track_rate. */
    int direct, ended;
    int32_t mid_base, mid_n, t, offset;
    int64_t k;
    uint32_t rem, mr, tr;
    uint32_t mid[kMidFrames];
};
static struct role roles[DSPX_ROLES];
static int32_t L[kBlock], R[kBlock];
static int32_t tapq[kTaps];
static int next_role;

static struct dspx_job *job(int r) { return (struct dspx_job *)DSPX_JOB(r); }

static void finish(int r, uint32_t state, uint32_t err)
{
    struct role *ro = &roles[r];
    struct dspx_job *j = job(r);
    ro->phase = 0;
    j->out_first = ro->out_first;
    j->out_count = ro->out_n;
    j->err = err;
    j->cycles = tscl() - ro->t0;
    writeback(j, sizeof *j);
    j->state = state;
    writeback(j, sizeof *j);
    ((struct dspx_hdr *)DSPX_HDR)->busy_cycles += j->cycles;
    writeback((void *)DSPX_HDR, 64);
}

static int32_t at_src(const struct role *ro, int32_t f, int c, int last)
{
    if (f < 0 || f < ro->src_base || (last && f >= ro->src_base + ro->src_n)) return 0;
    return ro->src[2 * (f - ro->src_base) + c];
}

/* DIRECT: mid frame j, or 0 if it isn't here yet (silence before the
   bank and after its end). */
static int mid_at(const struct role *ro, int64_t j, int32_t *l, int32_t *r)
{
    const int64_t end = ro->mid_base + ro->mid_n;
    if (j < 0 || (ro->ended && j >= end)) { *l = *r = 0; return 1; }
    if (j < ro->mid_base || j >= end) return 0;
    const uint32_t w = ro->mid[j - ro->mid_base];
    *l = (int16_t)(w & 0xFFFF); *r = (int16_t)(w >> 16);
    return 1;
}

static inline int16_t clampf16(float v) { return (int16_t)(v >= 32767.f ? 32767 : v <= -32768.f ? -32768 : (int32_t)(v + (v < 0 ? -0.5f : 0.5f))); }
static inline float cr(float f, float a, float b, float c, float d) { return b + 0.5f * f * (c - a + f * (2 * a - 5 * b + 4 * c - d + f * (3 * (b - c) + d - a))); }

static int32_t track_len(void)
{
    const struct dspx_eng_in *e = (const struct dspx_eng_in *)DSPX_ENG_IN;
    invalidate(&e->frames, 4);
    return (int32_t)e->frames;
}

/* DIRECT, a step: up to 1024 track frames by Catmull-Rom from mid (as
   Conv::pull), into the role's ring; done when mid runs out. */
static void pull(int r)
{
    struct role *ro = &roles[r];
    uint32_t *ring = (uint32_t *)DSPX_RING_AT(1 + r);
    const int32_t limit = ro->ended ? track_len() : 0x7FFFFFFF;
    int n = 0, stop = 0;
    while (n < 1024) {
        if (ro->t >= limit) { stop = 1; break; }
        int32_t l0, r0, l1, r1, l2, r2, l3, r3;
        if (!mid_at(ro, ro->k - 1, &l0, &r0) || !mid_at(ro, ro->k, &l1, &r1) ||
            !mid_at(ro, ro->k + 1, &l2, &r2) || !mid_at(ro, ro->k + 2, &l3, &r3)) { stop = 1; break; }
        const float f = (float)ro->rem / (float)ro->tr;
        const int16_t l = clampf16(cr(f, l0, l1, l2, l3)), rr = clampf16(cr(f, r0, r1, r2, r3));
        ring[(uint32_t)ro->t & (DSPX_RFRAMES - 1)] = (uint16_t)l | (uint32_t)(uint16_t)rr << 16;
        ro->t++;
        ro->rem += ro->mr;
        while (ro->rem >= ro->tr) { ro->rem -= ro->tr; ro->k++; }
        n++;
    }
    stem_hi[r] = ro->t;
    if (stem_hi[r] - stem_lo[r] > (int32_t)(DSPX_RFRAMES - 65536)) stem_lo[r] = stem_hi[r] - (int32_t)(DSPX_RFRAMES - 65536);
    if (!stop) return;
    /* Mid frames behind the next one's taps are done with. */
    const int64_t keep = ro->k - 2;
    if (keep > ro->mid_base) {
        int32_t drop = keep - ro->mid_base < ro->mid_n ? (int32_t)(keep - ro->mid_base) : ro->mid_n;
        memmove(ro->mid, ro->mid + drop, 4u * (uint32_t)(ro->mid_n - drop));
        ro->mid_base += drop;
        ro->mid_n -= drop;
    }
    job(r)->t_next = ro->t;
    finish(r, DSPX_DONE, 0);
}

/* A step of role r's job: a FLAC frame, or up to 1024 output frames. */
static void step(int r)
{
    struct role *ro = &roles[r];
    struct dspx_job *j = job(r);
    if (ro->phase == 1) {
        if (ro->at < j->in_len && ro->got < j->page_frames) {
            struct lossless_flac_frame_info fi;
            const uint8_t *in = (const uint8_t *)DSPX_IN(r);
            const uint32_t st = lossless_flac_decode_frame(&ro->si, in + ro->at, j->in_len - ro->at, L, R, kBlock, &fi);
            if (st != LOSSLESS_FLAC_OK) { j->err_at = ro->at; finish(r, DSPX_ERROR, st); return; }
            if (fi.channels != 2 || ro->src_n + (int32_t)fi.block_size > kSrcFrames) { finish(r, DSPX_ERROR, 1000 + __LINE__); return; }
            int16_t *o = ro->src + 2 * ro->src_n;
            uint32_t k;
            for (k = 0; k < fi.block_size; k++) { o[2 * k] = (int16_t)L[k]; o[2 * k + 1] = (int16_t)R[k]; }
            ro->src_n += (int32_t)fi.block_size;
            ro->got += fi.block_size;
            ro->at += fi.bytes_consumed;
            return;
        }
        if (ro->got != j->page_frames) { finish(r, DSPX_ERROR, 1000 + __LINE__); return; }
        ro->phase = 2;
        return;
    }
    /* Output, as p4/deck/main/stemstream.cpp's makeMid: frame m centres on
       source 2m when halving; beyond the bank's ends is silence. */
    const int last = (j->flags & DSPX_LAST) != 0, halve = (j->flags & DSPX_HALVE) != 0;
    const int32_t src_end = ro->src_base + ro->src_n;
    uint32_t *out = (uint32_t *)DSPX_OUT(r);
    int n = 0;
    if (ro->phase == 3) { pull(r); return; }
    while (n < 1024 && ro->out_n < DSPX_OUT_FRAMES && (!ro->direct || ro->mid_n < kMidFrames)) {
        int16_t l, rr;
        if (!halve) {
            if (ro->m >= src_end) break;
            l = ro->src[2 * (ro->m - ro->src_base)]; rr = ro->src[2 * (ro->m - ro->src_base) + 1];
        } else {
            if (last ? ro->m >= (src_end + 1) / 2 : 2 * ro->m + kHalf >= src_end) break;
            const int32_t c0 = 2 * ro->m;
            int c;
            int32_t v[2];
            for (c = 0; c < 2; c++) {
                int32_t acc = at_src(ro, c0, c, last) * 8192 + 8192;
                int i;
                if (c0 - kHalf >= ro->src_base && c0 + kHalf < src_end) {
                    const int16_t *p = &ro->src[2 * (c0 - ro->src_base) + c];
                    for (i = 0; i < kTaps; i++) { const int k = 2 * (2 * i + 1); acc += tapq[i] * (p[-k] + p[k]); }
                } else {
                    for (i = 0; i < kTaps; i++) acc += tapq[i] * (at_src(ro, c0 - (2 * i + 1), c, last) + at_src(ro, c0 + (2 * i + 1), c, last));
                }
                acc >>= 14;
                v[c] = acc > 32767 ? 32767 : acc < -32768 ? -32768 : acc;
            }
            l = (int16_t)v[0]; rr = (int16_t)v[1];
        }
        const uint32_t w = (uint16_t)l | (uint32_t)(uint16_t)rr << 16;
        if (ro->direct) { ro->mid[ro->mid_n++] = w; ro->out_n++; }
        else out[ro->out_n++] = w;
        ro->m++;
        n++;
    }
    if (n == 1024) return;
    /* Done: drop source the next output frame won't need. */
    int32_t keep = halve ? 2 * ro->m - kHalf - 1 : ro->m;
    if (keep > ro->src_base) {
        int32_t drop = keep - ro->src_base < ro->src_n ? keep - ro->src_base : ro->src_n;
        memmove(ro->src, ro->src + 2 * drop, 4u * (uint32_t)(ro->src_n - drop));
        ro->src_base += drop;
        ro->src_n -= drop;
    }
    if (ro->direct) { ro->phase = 3; return; }
    writeback(out, 4u * ro->out_n);
    finish(r, DSPX_DONE, 0);
}

static void take(int r)
{
    struct role *ro = &roles[r];
    struct dspx_job *j = job(r);
    ro->t0 = tscl();
    if (lossless_flac_parse_stream_info(j->streaminfo, 34, &ro->si) != LOSSLESS_FLAC_OK) { finish(r, DSPX_ERROR, 1000 + __LINE__); return; }
    if (j->in_len > DSPX_IN_BYTES) { finish(r, DSPX_ERROR, 1000 + __LINE__); return; }
    invalidate((const void *)DSPX_IN(r), j->in_len);
    {
        const uint32_t *w = (const uint32_t *)DSPX_IN(r);
        uint32_t s = 0, i;
        for (i = 0; i < j->in_len / 4; i++) s += w[i];
        j->in_sum = s;
    }
    if (j->flags & DSPX_RESET) {
        ro->src_base = j->src_base;
        ro->src_n = 0;
        ro->m = j->out_first;
    }
    ro->direct = r < 3 && (j->flags & DSPX_DIRECT) != 0;
    ro->ended = (j->flags & DSPX_LAST) != 0;
    if (ro->direct && (j->flags & DSPX_RESET)) {
        ro->mid_base = j->out_first; ro->mid_n = 0;
        ro->t = j->t0; ro->offset = j->offset; ro->mr = j->mid_rate; ro->tr = j->track_rate;
        if (!ro->mr || !ro->tr) { finish(r, DSPX_ERROR, 1000 + __LINE__); return; }
        /* mid frame of track frame t: (t + offset) * mr / tr, floored */
        /* (32-bit steps: libgcc's 64-bit division brings its unwinder) */
        int32_t x = ro->t + ro->offset, q = x / (int32_t)ro->tr, ra = x - q * (int32_t)ro->tr;
        if (ra < 0) { q--; ra += (int32_t)ro->tr; }                 /* floored: 0 <= ra < tr */
        const uint32_t p = (uint32_t)ra * ro->mr;                   /* < 2^32 for rates up to 96 kHz */
        ro->k = (int64_t)q * ro->mr + p / ro->tr;
        ro->rem = p % ro->tr;
        stem_lo[r] = stem_hi[r] = ro->t;
    }
    ro->out_first = ro->m;
    ro->out_n = 0;
    ro->at = ro->got = 0;
    ro->phase = 1;
    j->state = DSPX_BUSY;
    writeback(j, sizeof *j);
}

void wait_half(void);                            /* start.s: until IPR bit 3 */

/* True while a job is part done (then the loop doesn't wait for audio). */
static int stems_poll(void)
{
    int k;
    for (k = 0; k < DSPX_ROLES; k++) {
        const int r = (next_role + k) % DSPX_ROLES;
        if (roles[r].phase) { step(r); next_role = (r + 1) % DSPX_ROLES; return 1; }
    }
    for (k = 0; k < DSPX_ROLES; k++) {
        struct dspx_job *j = job(k);
        invalidate(j, 4);
        if (j->state == DSPX_POSTED) { invalidate(j, sizeof *j); take(k); return 1; }
    }
    return 0;
}

/* ---- start, and the loop ------------------------------------------------ */

extern uint8_t __bss_start[], __bss_end[];

int main(void)
{
    uint8_t *p;
    /* Stock's EDMA: every event, interrupt and QDMA channel off, every
       pending one dropped. */
    REG(EECR) = 0xFFFFFFFFu; REG(EECRH) = 0xFFFFFFFFu;
    REG(IECR) = 0xFFFFFFFFu; REG(IECRH) = 0xFFFFFFFFu;
    REG(QEECR) = 0xFFu; REG(QSECR) = 0xFFu;
    REG(ECR) = 0xFFFFFFFFu; REG(ECRH) = 0xFFFFFFFFu;
    REG(SECR) = 0xFFFFFFFFu; REG(SECRH) = 0xFFFFFFFFu;
    REG(ICR) = 0xFFFFFFFFu; REG(ICRH) = 0xFFFFFFFFu;
    for (p = __bss_start; p < __bss_end; p += 4) *(uint32_t *)p = 0;   /* (8-aligned, link.ld) */
    REG(MAR_C0) = 1;                             /* our SDRAM through the caches */
    REG(MAR_C1) = 1;
    REG(MAR_C2) = 1; REG(MAR_C3) = 1;            /* the track ring (track.c writes it back for the main board) */                             /* and the track and stem rings (render.c invalidates what the main board writes) */
    __asm__ volatile("mvc .S2 %0, TSCL" : : "b"(0));

    struct dspx_hdr *h = (struct dspx_hdr *)DSPX_HDR;
    invalidate(h, sizeof *h);
    int i;
    for (i = 0; i < kTaps; i++) tapq[i] = h->tapq[i];
    for (i = 0; i < DSPX_ROLES; i++) { job(i)->state = DSPX_IDLE; writeback(job(i), sizeof(struct dspx_job)); }
    h->busy_cycles = 0; h->work = 0; h->now = tscl();
    h->magic = DSPX_MAGIC;
    writeback(h, sizeof *h);

    audio_start();
    ctl[0] = 0x314A4446u;                        /* 'FDJ1': audio running */
    int busy = 0;
    uint32_t seen = 0;
    for (;;) {
        /* Nothing to decode: wait for the next half (11.6 ms), but only
           while halves are seen finishing; a stalled McASP would hold the
           wait for good, and 'STOP' would never be read. */
        /* Where the loop is (ctl[6]) and how often it went round (ctl[7]):
           the main board logs them if our halves stop. */
        ctl[7]++;
        ctl[6] = 1;
        if (!busy && ctl[3] != seen) { seen = ctl[3]; wait_half(); }
        const uint32_t t0 = tscl();
        ctl[6] = 2;
        audio_poll();
        ctl[6] = 3;
        render_poll();
        ctl[6] = 4;
        if (ctl[4] == 0x504F5453u) {             /* 'STOP': back to the monitor */
            REG(EECR) = 8;
            /* Our dirty cache lines out now, while SDRAM still holds us: the
               main board loads the next program over ours once the monitor
               answers, and lines written back after that (the monitor's
               own flush) landed on it (its CRC tables: every page refused). */
            REG(0x01845044u) = 1;                /* L1DWBINV */
            while (REG(0x01845044u)) { }
            REG(0x01845004u) = 1;                /* L2WBINV */
            while (REG(0x01845004u)) { }
            /* Where the main board says the monitor is (ctl[5]: it sits
               elsewhere on the XDJ-700), or where it was before. */
            ((void (*)(void))(ctl[5] ? ctl[5] : DSPX_MONITOR))();   /* it turns the interrupts off */
        }
        ctl[6] = 5;
        busy = stems_poll();
        ctl[6] = 6;
        busy |= track_poll();
        ctl[6] = 7;
        /* The load meter: cycles on anything but waiting, and the clock,
           published every few ms (a write back of the header's line). */
        h->work += tscl() - t0;
        if (tscl() - h->now > 3000000u) { h->now = tscl(); writeback(h, 64); }
    }
}
