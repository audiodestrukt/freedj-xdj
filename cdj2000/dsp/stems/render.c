/* The audio engine's render (docs/xdj-dsp-engine.md): the main board's
 * render commands, a 256-frame block each, into the PCM ring the DAC is fed
 * from (DSPX_RING, words of a sample << 16, two a frame). The same
 * arithmetic as cdj2000/main/engine.cpp's renderPitched, renderScratch and
 * renderKeylock had on the SH-4, reading the track and stem rings here. */
#include <stdint.h>
#include "shared.h"
#include "wsola_glue.h"

#define REG(a) (*(volatile uint32_t *)(a))
#define L2WBAR  0x01844000u
#define L2WWC   0x01844004u
#define L2IBAR  0x01844018u
#define L2IWC   0x0184401Cu

static void wc_wait(uint32_t wc) { while (REG(wc)) { } }
static void wb(const void *p, uint32_t bytes) { REG(L2WBAR) = (uint32_t)p; REG(L2WWC) = (bytes + 3) / 4; wc_wait(L2WWC); }
static void inv(const void *p, uint32_t bytes) { REG(L2IBAR) = (uint32_t)p; REG(L2IWC) = (bytes + 3) / 4; wc_wait(L2IWC); }
static inline uint32_t tscl(void) { uint32_t x; __asm__ volatile("mvc .S2 TSCL, %0" : "=b"(x)); return x; }

static volatile uint32_t *const ctl = (volatile uint32_t *)DSPX_CTL;
static struct dspx_eng_in *const ein = (struct dspx_eng_in *)DSPX_ENG_IN;
static struct dspx_eng_out *const eout = (struct dspx_eng_out *)DSPX_ENG_OUT;

/* The rings' ranges as we last saw them: what changed since is invalidated
   before it is read (the main board writes SDRAM behind our caches). */
static int32_t lo[DSPX_RINGS], hi[DSPX_RINGS], frames;

static void inv_frames(int k, int32_t a, int32_t b)
{
    if (b <= a) return;
    if (b - a > (int32_t)DSPX_RFRAMES) a = b - (int32_t)DSPX_RFRAMES;
    const uint32_t s0 = (uint32_t)a & (DSPX_RFRAMES - 1), n = (uint32_t)(b - a);
    const uint32_t first = n < DSPX_RFRAMES - s0 ? n : DSPX_RFRAMES - s0;
    /* Whole cache lines: a frame is 4 bytes, a line 128. */
    const uint32_t base = DSPX_RING_AT(k);
    uint32_t p0 = (base + 4 * s0) & ~127u, p1 = (base + 4 * (s0 + first) + 127) & ~127u;
    inv((const void *)p0, p1 - p0);
    if (first < n) { p1 = (base + 4 * (n - first) + 127) & ~127u; inv((const void *)base, p1 - base); }
}

extern int32_t stem_lo[3], stem_hi[3];          /* main.c: the stems' rings, which we make here */

static void sync_rings(void)
{
    inv(ein, sizeof *ein);
    frames = (int32_t)ein->frames;
    int k;
    for (k = 1; k < DSPX_RINGS; k++) { lo[k] = stem_lo[k - 1]; hi[k] = stem_hi[k - 1]; }
    for (k = 0; k < 1; k++) {                   /* the track's, from the main board */
        const int32_t nl = ein->lo[k], nh = ein->hi[k];
        if (nl == lo[k] && nh == hi[k]) continue;
        if (nh < lo[k] || nl > hi[k] || nl > lo[k] + (int32_t)DSPX_RFRAMES) inv_frames(k, nl, nh);   /* a new range */
        else { inv_frames(k, nh > hi[k] ? hi[k] : nh, nh); inv_frames(k, nl, nl < lo[k] ? lo[k] : nl); }
        lo[k] = nl; hi[k] = nh;
    }
}

static inline uint32_t ring_word(int k, int32_t f) { return ((const uint32_t *)DSPX_RING_AT(k))[(uint32_t)f & (DSPX_RFRAMES - 1)]; }
static inline int held(int k, int32_t f) { return f >= lo[k] && f < hi[k]; }

/* The mix at frame f: a*track + sum c[s]*stem[s] over the stems in `mask`;
   the original alone where a stem it takes isn't there (as the SH-4's
   fetch: never a gap). Silence outside the track's ring. */
static uint32_t mix_mask;
static float mix_a, mix_c[3];
static uint32_t hits, misses;

static inline void frame_at(int32_t f, float *l, float *r)
{
    if (!held(0, f)) { *l = *r = 0; return; }
    const uint32_t w = ring_word(0, f);
    const float tl = (float)(int16_t)(w & 0xFFFF), tr = (float)(int16_t)(w >> 16);
    if (!mix_mask) { *l = mix_a * tl; *r = mix_a * tr; return; }
    float sl = mix_a * tl, sr = mix_a * tr;
    int s;
    for (s = 0; s < 3; s++) {
        if (!(mix_mask >> s & 1)) continue;
        if (!held(1 + s, f)) { *l = tl; *r = tr; misses++; return; }
        const uint32_t v = ring_word(1 + s, f);
        sl += mix_c[s] * (float)(int16_t)(v & 0xFFFF);
        sr += mix_c[s] * (float)(int16_t)(v >> 16);
    }
    hits++;
    *l = sl; *r = sr;
}

static inline int16_t clamp16(float v) { return (int16_t)(v > 32767.0f ? 32767.0f : v < -32768.0f ? -32768.0f : v); }

static void set_mix(const struct dspx_cmd *c, float t)
{
    if (t > 1) t = 1;
    mix_mask = c->mask;
    mix_a = c->a0 + (c->a1 - c->a0) * t;
    int s;
    for (s = 0; s < 3; s++) mix_c[s] = c->c0[s] + (c->c1[s] - c->c0[s]) * t;
}

/* Two neighbouring frames, mixed, then the linear interpolation between
   them at fraction fr: the SH-4's renderPitched arithmetic (it mixed to
   int16 first, then interpolated). */
static inline void lerp_at(int32_t i0, float fr, int16_t *l, int16_t *r)
{
    float l0, r0, l1, r1;
    frame_at(i0, &l0, &r0);
    frame_at(i0 + 1, &l1, &r1);
    const int16_t a = clamp16(l0), b = clamp16(r0), c = clamp16(l1), d = clamp16(r1);
    *l = (int16_t)(a + fr * (c - a));
    *r = (int16_t)(b + fr * (d - b));
}

static int16_t blk[2 * DSPX_BLOCK];

static void render_pitch(const struct dspx_cmd *c)
{
    double pos = c->pos;
    const double step = c->step;
    int i;
    for (i = 0; i < (int)DSPX_BLOCK; i++) {
        const int32_t i0 = (int32_t)pos;
        if (pos < 0 || i0 + 1 >= frames) { blk[2 * i] = blk[2 * i + 1] = 0; continue; }
        set_mix(c, (float)i / DSPX_BLOCK);
        lerp_at(i0, (float)(pos - i0), &blk[2 * i], &blk[2 * i + 1]);
        pos += step;
        if (c->flags & DSPX_C_LOOP) {
            if (!(c->flags & DSPX_C_REVERSE) && pos >= c->loop_end) pos -= c->loop_end - c->loop_start;
            else if ((c->flags & DSPX_C_REVERSE) && pos < c->loop_start) pos += c->loop_end - c->loop_start;
        }
    }
}

static void render_scratch(const struct dspx_cmd *c)
{
    static int16_t hold_l, hold_r;
    double pos = c->pos;
    int i;
    for (i = 0; i < (int)DSPX_BLOCK; i++) {
        double step = (c->target - pos) / c->chase;
        if (step > c->max_speed) step = c->max_speed;
        if (step < -c->max_speed) step = -c->max_speed;
        const double d = c->target - pos;
        if (d < 0.5 && d > -0.5) step = 0;
        const int32_t i0 = (int32_t)pos;
        if (step == 0 || i0 + 1 >= frames) { blk[2 * i] = hold_l; blk[2 * i + 1] = hold_r; continue; }
        set_mix(c, (float)i / DSPX_BLOCK);
        lerp_at(i0, (float)(pos - i0), &blk[2 * i], &blk[2 * i + 1]);
        hold_l = blk[2 * i]; hold_r = blk[2 * i + 1];
        pos += step;
        if (pos < 0) pos = 0;
    }
}

/* MASTER TEMPO: the track resampled to the DAC's rate (step), then WSOLA
   to `speed`. Our own input cursor (WSOLA holds input): started from the
   command's position on KLSYNC. */
static double kl_pos;
static int kl_live;

static void render_keylock(const struct dspx_cmd *c)
{
    enum { kFeed = 512 };
    static int16_t feed[2 * kFeed];
    const double step = c->step;
    if ((c->flags & DSPX_C_KLSYNC) || !kl_live) { wsola_reset(); kl_pos = c->pos; kl_live = 1; }
    wsola_set_speed(c->speed);
    int got = 0;
    while (got < (int)DSPX_BLOCK) {
        got += wsola_pull(blk + 2 * got, (int)DSPX_BLOCK - got);
        if (got >= (int)DSPX_BLOCK) break;
        if ((c->flags & DSPX_C_LOOP) && kl_pos >= c->loop_end) kl_pos -= c->loop_end - c->loop_start;
        const int32_t base = (int32_t)kl_pos;
        int n = wsola_input_capacity();
        if (n > kFeed) n = kFeed;
        const double frac = kl_pos - base;
        const int fit = (int)((frames - 1 - base - frac) / step);
        if (n > fit) n = fit;
        if (c->flags & DSPX_C_LOOP) { const int to_end = (int)((c->loop_end - kl_pos) / step) + 1; if (n > to_end) n = to_end; }
        if (n <= 0) { int i; for (i = 2 * got; i < 2 * (int)DSPX_BLOCK; i++) blk[i] = 0; break; }
        set_mix(c, (float)got / DSPX_BLOCK);
        int i;
        for (i = 0; i < n; i++) {
            const double x = frac + i * step;
            const int32_t j = (int32_t)x;
            lerp_at(base + j, (float)(x - j), &feed[2 * i], &feed[2 * i + 1]);
        }
        kl_pos += wsola_push(feed, n) * step;
    }
}

/* Render what's waiting, while the PCM ring has room for a block. */
void render_poll(void)
{
    static uint32_t cmd_r;
    static int ready;
    if (!ready) {
        cmd_r = 0;
        eout->version = DSPX_VERSION; eout->cmd_r = 0; eout->hits = eout->misses = 0;
        eout->kl_pos = 0; eout->kl_held = 0; eout->render_cycles = 0;
        wb(eout, sizeof *eout);
        wsola_init();
        ready = 1;
    }
    static uint32_t flushed;
    for (;;) {
        inv(ein, sizeof *ein);
        if (ein->flush_to != flushed) {             /* a cue: what's queued goes */
            flushed = ein->flush_to;
            if ((int32_t)(flushed - cmd_r) > 0) cmd_r = flushed;
            ctl[1] = ctl[2];
            kl_live = 0;
        }
        if (ein->cmd_w == cmd_r) { eout->cmd_r = cmd_r; return; }
        const uint32_t w = ctl[1], r = ctl[2];
        if (((r - w - 1) & 8191u) < 2 * DSPX_BLOCK) return;     /* no room for a block yet */
        const uint32_t t0 = tscl();
        sync_rings();
        struct dspx_cmd *c = (struct dspx_cmd *)DSPX_CMD(cmd_r);
        inv(c, sizeof *c);
        switch (c->mode) {
        case DSPX_M_PITCH: kl_live = 0; render_pitch(c); break;
        case DSPX_M_SCRATCH: kl_live = 0; render_scratch(c); break;
        case DSPX_M_KEYLOCK: render_keylock(c); break;
        default: { int i; kl_live = 0; for (i = 0; i < 2 * (int)DSPX_BLOCK; i++) blk[i] = 0; }
        }
        volatile uint32_t *ring = (volatile uint32_t *)DSPX_RING;
        uint32_t i, ww = w;
        for (i = 0; i < 2 * DSPX_BLOCK; i++) { ring[ww] = (uint32_t)(uint16_t)blk[i] << 16; ww = (ww + 1) & 8191u; }
        ctl[1] = ww;
        cmd_r++;
        eout->cmd_r = cmd_r;
        eout->hits = hits; eout->misses = misses;
        eout->kl_pos = kl_pos;
        eout->kl_held = c->mode == DSPX_M_KEYLOCK ? wsola_held() : 0;
        eout->render_cycles += tscl() - t0;
        wb(eout, sizeof *eout);
    }
}
