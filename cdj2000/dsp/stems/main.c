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

void *memset(void *d, int c, uint32_t n) { uint8_t *p = d; while (n--) *p++ = (uint8_t)c; return d; }
void *memcpy(void *d, const void *s, uint32_t n) { uint8_t *p = d; const uint8_t *q = s; while (n--) *p++ = *q++; return d; }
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
    for (i = 0; i < 5; i++) ctl[i] = 0;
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

enum { kHalf = 31, kTaps = 16, kBlock = 16384, kSrcFrames = 32768 + 128 };

struct role {
    int phase;                                   /* 0 none, 1 decoding, 2 making output */
    uint32_t at, got;                            /* bytes of IN read, frames decoded */
    int32_t src_base, src_n;                     /* source frames held: [src_base, src_base + src_n) */
    int32_t m;                                   /* the next output frame */
    int32_t out_first;
    uint32_t out_n;
    uint32_t t0;
    struct lossless_flac_stream_info si;
    int16_t src[2 * kSrcFrames];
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
    while (n < 1024 && ro->out_n < DSPX_OUT_FRAMES) {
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
        out[ro->out_n++] = (uint16_t)l | (uint32_t)(uint16_t)rr << 16;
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
    REG(MAR_C1) = 1;                             /* and the track and stem rings (render.c invalidates what the main board writes) */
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
        if (!busy && ctl[3] != seen) { seen = ctl[3]; wait_half(); }
        const uint32_t t0 = tscl();
        audio_poll();
        render_poll();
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
            ((void (*)(void))DSPX_MONITOR)();    /* it turns the interrupts off */
        }
        busy = stems_poll();
        /* The load meter: cycles on anything but waiting, and the clock,
           published every few ms (a write back of the header's line). */
        h->work += tscl() - t0;
        if (tscl() - h->now > 3000000u) { h->now = tscl(); writeback(h, 64); }
    }
}
