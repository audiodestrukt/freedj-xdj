/* The REAL firmware deck screen on the XDJ panel: common/deck_draw.c's
 * dd_draw() with the dd_xdj1000mk2 layout and a demo track, drawn into the
 * stock firmware's live framebuffers, the playhead advancing each frame so the
 * waveform scrolls. Every dd_draw is timed with TMU2 (free under stock:
 * only channel 0 runs), so the run measures the real per-frame cost.
 *
 * Linked at STAGING (host/payloads/Makefile), entry _start. The stock
 * firmware is frozen while this holds the CPU, so the hold is bounded by a
 * tick budget as well as a frame count -- a multi-second hold once wedged the
 * stock shell. Clears its own .bss first: staging RAM reads 0xAA, and
 * deck_draw keeps zero-initialised statics.
 *
 * Arguments (written by the host into the scratch gap before the run):
 *   A[0] frames wanted   A[1] tick budget (TMU2 at Pphi/4 = 10.4167 MHz)
 * Results (R[]): [0] frames drawn, [1] total draw ticks, [2] min, [3] max,
 *   [4] ticks over the whole hold, [5] LDRCNTR, [6] LDSA1R, [7] LDSA1R_2,
 *   [8] LDINTR as found, [9] vsync waits that timed out, [10] ticks spent waiting
 *   for vsync; then MBOX = MAGIC.
 */
#include <stdint.h>
#include "deck_draw.h"
#include "screen_link.h"

#define A    ((volatile uint32_t *)0xA8080A00u)
#define R    ((volatile uint32_t *)0xA8080F40u)
#define MBOX ((volatile uint32_t *)0xA8080F00u)
#define MAGIC 0x4A444631u

#define TMU 0xFFD80000u
#define TSTR  (*(volatile uint8_t  *)(TMU + 0x04))
#define TCOR2 (*(volatile uint32_t *)(TMU + 0x20))
#define TCNT2 (*(volatile uint32_t *)(TMU + 0x24))
#define TCR2  (*(volatile uint16_t *)(TMU + 0x28))

#define LCDC 0xFE940000u
#define LDSA1R   (*(volatile uint32_t *)(LCDC + 0x430))
#define LDSA1R_2 (*(volatile uint32_t *)(LCDC + 0x2430))
#define LDINTR   (*(volatile uint32_t *)(LCDC + 0x468))
#define LDSR     (*(volatile uint32_t *)(LCDC + 0x46C))
#define LDRCNTR  (*(volatile uint32_t *)(LCDC + 0x478))
#define FLIP_TIMEOUT 260417u                  /* 25 ms of TMU2 ticks */

#define PEAKS_N 41400u                    /* 120 s at 128 frames a peak */
static uint8_t peaks[PEAKS_N];

/* Profile (deck_draw.c with -DDD_PROF), summed over every frame; the host
 * reads it back by symbol. [1..8] ticks for stage n (mark n-1 -> n):
 * 1 top bar, 2 wave background fill, 3 wave columns, 4 grid/cue/hot cues,
 * 5 gap fill, 6 overview, 7 gap fill, 8 info row; [9] ticks inside text(),
 * [10] text() calls, [11] blend() calls. */
uint32_t dd_prof_res[12];
uint32_t dd_prof_blends;
extern char __bss_start[], _end[];

static const sl_track tr = {
    .length_ms = 120000, .first_beat_ms = 0, .beat_us = 468750,   /* 128 BPM */
    .peak_frames = 128, .rate = 44100, .peaks = PEAKS_N,
    .title = "FREEDJ - XDJ-1000MK2",
};

/* -DCACHED: linked at the P1 (cacheable) alias. Stock already runs with the
 * caches on (CCR = 0x105: ICE, OCE, copy-back; the shell's byte reads show 0),
 * so the operand cache holds stock's dirty lines: NEVER set OCI or clear OCE
 * (that discards them -- it wedged the deck). Instead: invalidate the
 * I-cache (CCR.ICI, from P2; it holds no dirty data), ocbi the lines of our
 * own freshly uploaded image, and ocbwb the profile before returning.
 * The framebuffers, mailbox and args stay P2 (uncached) addresses. */
#ifdef CACHED
static void ccr_ici(void);
#endif

__attribute__((section(".text.startup"))) void _start(void)   /* first in .text: the entry */
{
#ifdef CACHED
    ccr_ici();
    for (char *p = (char *)((uintptr_t)_start & ~31u); p < _end; p += 32)
        __asm__ volatile("ocbi @%0" :: "r"(p) : "memory");
#endif
    for (char *p = __bss_start; p < _end; p++) *p = 0;
    for (uint32_t i = 0; i < PEAKS_N; i++) {
        uint32_t h = i * 2654435761u; h ^= h >> 15; h *= 2246822519u; h ^= h >> 13;
        uint32_t t = i & 1023, tri = t < 512 ? t : 1024 - t;
        uint32_t v = 40 + (tri * 150u >> 9) + ((h >> 24) & 0x1f);
        peaks[i] = v > 255 ? 255 : (uint8_t)v;
    }
    sl_state st = {
        .pos_ms = 32000, .cue_ms = 16000, .speed_ppm = 1000000, .bpm_c = 12800,
        .flags = SL_LOADED | SL_PLAYING, .beat_in_bar = 1, .range = 10,
        .hot_ms = {8000u, 48000u, 0xFFFFFFFFu},
    };
    dd_frame f = {0};
    f.l = &dd_xdj1000mk2; f.st = &st; f.tr = &tr;
    f.peaks = peaks; f.peaks_max = PEAKS_N; f.have_track = 1;

    const uint32_t want = A[0], budget = A[1];
    TSTR &= (uint8_t)~0x4u;
    TCR2 = 0; TCOR2 = 0xFFFFFFFFu; TCNT2 = 0xFFFFFFFFu;
    TSTR |= 0x4u;
    const uint32_t t_start = TCNT2;                 /* counts down */
    uint32_t n = 0, total = 0, lo = 0xFFFFFFFFu, hi = 0;
    /* Double buffering with vsync. Stock leaves BOTH register sets pointing at
     * its front buffer (LDSA1R == LDSA1R_2 == 0x14600000) and loads the hidden
     * set just before a flip, so we use our own pair: 0x14600000 / 0x146BB800.
     * Each frame: draw into the buffer not on screen, load its address into the
     * register set not selected, toggle LDRCNTR.MRS (bit 1), then wait for the
     * vsync status LDINTR.VSS (bit 1, write 0 to clear) so the new set has
     * latched before we touch the old buffer. LDRCNTR.MRC proved useless on the
     * deck (never follows MRS). Bounded waits; stock's registers put back. */
    const uint32_t rc0 = LDRCNTR, sa1 = LDSA1R, sa2 = LDSA1R_2;
    R[5] = rc0; R[6] = sa1; R[7] = sa2; R[8] = LDINTR;
    {   /* vsync hunt: ~50 ms (3 frames) of LDINTR / LDSR, nothing written */
        uint32_t i_or = 0, i_and = ~0u, s_or = 0, s_and = ~0u, i_ch = 0, s_ch = 0;
        uint32_t li = LDINTR, ls = LDSR;
        const uint32_t h0 = TCNT2;
        while (h0 - TCNT2 < 520833u) {
            const uint32_t vi = LDINTR, vs = LDSR;
            i_or |= vi; i_and &= vi; s_or |= vs; s_and &= vs;
            if (vi != li) i_ch++;
            if (vs != ls) s_ch++;
            li = vi; ls = vs;
        }
        R[11] = i_or ^ i_and; R[12] = s_or ^ s_and;  /* bits that moved */
        R[13] = (i_ch << 16) | (s_ch & 0xFFFF);      /* how often they moved */
        R[14] = s_or;
    }
    static const uint32_t fbs[2] = { 0x14600000u, 0x146BB800u };
    uint32_t rc = rc0, timeouts = 0, waited = 0;
    uint32_t front = ((rc0 & 2u) ? sa2 : sa1) == fbs[1];   /* index on screen */
    while (n < want && t_start - TCNT2 < budget) {
        const uint32_t back = front ^ 1;
        f.fb = (uint16_t *)(fbs[back] | 0xA0000000u);
        st.pos_ms = 32000 + (t_start - TCNT2) / 10417u;   /* real time: ticks -> ms */
        st.beat_in_bar = (uint8_t)(st.pos_ms * 1000u / tr.beat_us % 4 + 1);   /* pos <= 120 s: fits 32 bits */
        const uint32_t t0 = TCNT2;
        dd_draw(&f, st.pos_ms);
        const uint32_t dt = t0 - TCNT2;
        total += dt; if (dt < lo) lo = dt; if (dt > hi) hi = dt;
        if (rc & 2u) LDSA1R = fbs[back]; else LDSA1R_2 = fbs[back];   /* the set not selected */
        rc ^= 2u; LDRCNTR = rc;
        /* vsync = the scan line in LDSR[24:16] wrapping to the top: the new
         * register set latches at the frame start. (LDINTR's status bits are
         * cleared by stock's frame-end handler before we can see them.) */
        const uint32_t w0 = TCNT2;
        for (uint32_t prev = (LDSR >> 16) & 0x1FFu;;) {
            const uint32_t line = (LDSR >> 16) & 0x1FFu;
            if (line < prev) break;
            prev = line;
            if (w0 - TCNT2 > FLIP_TIMEOUT) { timeouts++; break; }
        }
        waited += w0 - TCNT2;
        front = back;
        n++;
    }
    LDSA1R = sa1; LDSA1R_2 = sa2; LDRCNTR = rc0;          /* stock's state back */
    R[9] = timeouts; R[10] = waited;
    dd_prof_res[11] = dd_prof_blends;
    R[0] = n; R[1] = total; R[2] = lo; R[3] = hi; R[4] = t_start - TCNT2;
#ifdef CACHED
    for (uintptr_t p = (uintptr_t)dd_prof_res & ~31u; p < (uintptr_t)(dd_prof_res + 12); p += 32)
        __asm__ volatile("ocbwb @%0" :: "r"(p) : "memory");
#endif
    *MBOX = MAGIC;
}

/* After _start: the entry must stay first in .text. */
static uint32_t prof_last, prof_text0;
void dd_prof_mark(int stage)
{
    const uint32_t now = *(volatile uint32_t *)0xFFD80024u;   /* TCNT2, counts down */
    if (stage) dd_prof_res[stage] += prof_last - now;
    prof_last = now;
}
void dd_prof_text(int begin)
{
    const uint32_t now = *(volatile uint32_t *)0xFFD80024u;
    if (begin) prof_text0 = now;
    else { dd_prof_res[9] += prof_text0 - now; dd_prof_res[10]++; }
}

#ifdef CACHED
#define CCR (*(volatile uint32_t *)0xFF00001Cu)
static void __attribute__((noinline)) ccr_ici_p2(void)
{
    CCR = CCR | 0x800u;                   /* ICI only: keep stock's enables */
    __asm__ volatile("nop;nop;nop;nop;nop;nop;nop;nop" ::: "memory");
}
static void ccr_ici(void)
{
    ((void (*)(void))((uintptr_t)ccr_ici_p2 | 0x20000000u))();
}
#endif
