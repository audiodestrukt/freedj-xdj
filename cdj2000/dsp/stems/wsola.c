/* src/wsola.cpp (the deck's MASTER TEMPO: WSOLA time stretching) in C, for
 * the DSP, whose toolchain has no C++: the same algorithm and constants,
 * stereo only, one instance. Kept line for line with the original so the
 * two sound the same; see it for the why of each step. */
#include <stdint.h>
#include "wsola_glue.h"

void *memset(void *d, int c, uint32_t n);
void *memcpy(void *d, const void *s, uint32_t n);
void *memmove(void *d, const void *s, uint32_t n);

enum { FRAME_N = 1024, HOP_SYN = 256, SEARCH = 128, IN_CAP = 4096, OLA_LEN = FRAME_N - HOP_SYN, OUT_CAP = FRAME_N };

static float speed_ = 1.0f;
static int16_t in_buf[IN_CAP * 2], in_mono[IN_CAP];
static int in_fill;
static double ana_pos;
static int prev_ana_start = -1;
static int32_t ola[OLA_LEN * 2];
static int16_t out_buf[OUT_CAP * 2];
static int out_head, out_fill;
static int16_t hann[FRAME_N];
static int16_t windowed[FRAME_N * 2];

static inline int16_t sat16(int32_t x) { return (int16_t)(x > 32767 ? 32767 : x < -32768 ? -32768 : x); }

/* cos for the window, once: range-reduced Taylor series. */
static float cos_(float x)
{
    const float pi = 3.14159265358979f;
    while (x > pi) x -= 2 * pi;
    while (x < -pi) x += 2 * pi;
    float sign = 1;
    if (x > pi / 2) { x = pi - x; sign = -1; } else if (x < -pi / 2) { x = -pi - x; sign = -1; }
    const float x2 = x * x;
    return sign * (1 - x2 / 2 * (1 - x2 / 12 * (1 - x2 / 30 * (1 - x2 / 56 * (1 - x2 / 90 * (1 - x2 / 132))))));
}

void wsola_reset(void)
{
    in_fill = 0; ana_pos = 0; prev_ana_start = -1; out_head = out_fill = 0;
    memset(ola, 0, sizeof ola);
}

void wsola_init(void)
{
    int i;
    for (i = 0; i < FRAME_N; i++) {
        const float w = 0.5f * (0.5f - 0.5f * cos_(2.0f * 3.14159265358979f * (float)i / (float)FRAME_N));
        int32_t q = (int32_t)(w * 32767.0f + 0.5f);
        hann[i] = (int16_t)(q > 32767 ? 32767 : q < 0 ? 0 : q);
    }
    speed_ = 1.0f;
    wsola_reset();
}

void wsola_set_speed(float s) { speed_ = s < 0.25f ? 0.25f : s > 4.0f ? 4.0f : s; }
int wsola_input_capacity(void) { return IN_CAP - in_fill; }
static int output_available(void) { return out_fill - out_head; }

int wsola_push(const int16_t *in, int frames)
{
    const int cap = wsola_input_capacity();
    if (frames > cap) frames = cap;
    if (frames <= 0) return 0;
    memcpy(in_buf + in_fill * 2, in, (uint32_t)frames * 4);
    int i;
    for (i = 0; i < frames; i++) in_mono[in_fill + i] = (int16_t)(((int32_t)in[2 * i] + in[2 * i + 1]) >> 1);
    in_fill += frames;
    return frames;
}

static int can_produce(void)
{
    const int nominal = (int)ana_pos;
    if (nominal + SEARCH + FRAME_N > in_fill) return 0;
    if (out_fill + HOP_SYN > OUT_CAP) return 0;
    return 1;
}

static int best_offset(int nominal)
{
    if (prev_ana_start < 0) return 0;
    const int ref = prev_ana_start + HOP_SYN;
    if (ref < 0 || ref + HOP_SYN > in_fill) return 0;
    int lo = -SEARCH, hi = SEARCH;
    if (nominal + lo < 0) lo = -nominal;
    if (nominal + hi + HOP_SYN > in_fill) hi = in_fill - HOP_SYN - nominal;
    if (hi < lo) return 0;
    int best = 0, off, i;
    int32_t best_score = 0x7FFFFFFF;
    const int16_t *refp = in_mono + ref;
    for (off = lo; off <= hi; off++) {
        const int16_t *c = in_mono + nominal + off;
        int32_t score = 0;
        for (i = 0; i < HOP_SYN; i++) {
            const int32_t d = (int32_t)c[i] - refp[i];
            score += d < 0 ? -d : d;
            if (score >= best_score) break;
        }
        if (score < best_score) { best_score = score; best = off; }
    }
    return best;
}

static void produce(void)
{
    const int nominal = (int)ana_pos, start = nominal + best_offset(nominal);
    const int16_t *src = in_buf + start * 2;
    int i;
    for (i = 0; i < FRAME_N; i++) {
        const int32_t w = hann[i];
        windowed[2 * i] = (int16_t)(((int32_t)src[2 * i] * w) >> 15);
        windowed[2 * i + 1] = (int16_t)(((int32_t)src[2 * i + 1] * w) >> 15);
    }
    int16_t *o = out_buf + out_fill * 2;
    for (i = 0; i < HOP_SYN; i++) {
        o[2 * i] = sat16(ola[2 * i] + windowed[2 * i]);
        o[2 * i + 1] = sat16(ola[2 * i + 1] + windowed[2 * i + 1]);
    }
    out_fill += HOP_SYN;
    memmove(ola, ola + HOP_SYN * 2, (OLA_LEN - HOP_SYN) * 2 * sizeof(int32_t));
    memset(ola + (OLA_LEN - HOP_SYN) * 2, 0, HOP_SYN * 2 * sizeof(int32_t));
    for (i = 0; i < OLA_LEN; i++) {
        ola[2 * i] += windowed[(HOP_SYN + i) * 2];
        ola[2 * i + 1] += windowed[(HOP_SYN + i) * 2 + 1];
    }
    prev_ana_start = start;
    ana_pos += (double)HOP_SYN * (double)speed_;
    const int keep_behind = HOP_SYN + SEARCH + 128;
    int shift = (int)ana_pos - keep_behind;
    if (shift > IN_CAP / 4) {
        if (shift > in_fill) shift = in_fill;
        const int remaining = in_fill - shift;
        memmove(in_buf, in_buf + shift * 2, (uint32_t)remaining * 4);
        memmove(in_mono, in_mono + shift, (uint32_t)remaining * 2);
        in_fill -= shift; ana_pos -= shift; prev_ana_start -= shift;
    }
}

int wsola_pull(int16_t *out, int frames)
{
    int produced = 0;
    while (produced < frames) {
        const int ready = output_available();
        if (ready > 0) {
            int n = frames - produced;
            if (n > ready) n = ready;
            memcpy(out + produced * 2, out_buf + out_head * 2, (uint32_t)n * 4);
            out_head += n; produced += n;
            if (out_head == out_fill) out_head = out_fill = 0;
            continue;
        }
        if (!can_produce()) break;
        produce();
    }
    return produced;
}

int wsola_held(void)
{
    const int h = IN_CAP - wsola_input_capacity() - FRAME_N / 2;
    return (h > 0 ? h : 0) + (int)(output_available() * speed_);
}
