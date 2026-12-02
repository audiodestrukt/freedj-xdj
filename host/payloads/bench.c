/* Performance benchmark on the live deck: time a full-screen uncached fill and
 * a full waveform render, using TMU2 (free: TSTR shows only channel 0 running).
 * Reports four words to the mailbox: [fill_ticks, FILLN, wave_ticks, WAVEN].
 * Host converts ticks->us at Pphi/4 = 10.4167 MHz. Short run, returns (rts).
 *
 * Draws to FB0 only (one live buffer); the point is render cost, not display.
 * All framebuffer writes via the P2 uncached alias, as the injected path must.
 */
#include <stdint.h>

#define W 800
#define H 480
#define FB ((volatile uint16_t *)0xB4600000u)
#define FBC ((volatile uint16_t *)0x94600000u)   /* P1 cached alias of the framebuffer */
#define FB32 ((volatile uint32_t *)0xB4600000u)
#define FILLN 8
#define WAVEN 4

/* TMU2 */
#define TMU 0xFFD80000u
#define TSTR  (*(volatile uint8_t  *)(TMU + 0x04))
#define TCOR2 (*(volatile uint32_t *)(TMU + 0x20))
#define TCNT2 (*(volatile uint32_t *)(TMU + 0x24))
#define TCR2  (*(volatile uint16_t *)(TMU + 0x28))
#define QACR0 (*(volatile uint32_t *)0xFF000038u)
#define QACR1 (*(volatile uint32_t *)0xFF00003Cu)
#define FB_PHYS 0x14600000u

#define MBOX ((volatile uint32_t *)0xA8080F00u)
#define MAGIC 0x4A444631u

/* waveform geometry (dd_xdj1000mk2) */
#define WY0 48
#define WY1 268
#define HX 330
#define MSPP 6
#define LEN_MS 360000u
#define POS_MS 96000u
#define RGB(r,g,b) ((uint16_t)(((r)>>3)<<11 | ((g)>>2)<<5 | ((b)>>3)))
#define C_BG   RGB(0x0d,0x0d,0x0d)
#define C_WAVE RGB(0x2a,0x6e,0xff)
#define C_PLAYED RGB(0x55,0x55,0x60)
#define C_HEAD RGB(0xff,0x30,0x30)

static unsigned peak(uint32_t i)
{
    uint32_t h = i * 2654435761u; h ^= h >> 15; h *= 2246822519u; h ^= h >> 13;
    uint32_t t = i & 1023, tri = t < 512 ? t : 1024 - t;
    uint32_t v = 40 + (tri * 150u >> 9) + ((h >> 24) & 0x1f);
    return v > 255 ? 255 : v;
}

static void fill_screen(uint16_t c)
{
    for (int i = 0; i < W * H; i++) FB[i] = c;
}
static void fill_cached(uint16_t c)
{
    for (int i = 0; i < W * H; i++) FBC[i] = c;
}
static void fill32(uint16_t c)
{
    uint32_t cc = ((uint32_t)c << 16) | c;
    for (int i = 0; i < W * H / 2; i++) FB32[i] = cc;
}
static void sq_fill(uint16_t c)
{
    uint32_t cc = ((uint32_t)c << 16) | c;
    uint32_t end = FB_PHYS + (uint32_t)W * H * 2;
    QACR0 = ((FB_PHYS >> 26) & 7u) << 2;     /* route both queues to the FB region */
    QACR1 = QACR0;
    for (uint32_t a = FB_PHYS; a < end; a += 32) {
        uint32_t sq = 0xE0000000u | (a & 0x03FFFFE0u);
        volatile uint32_t *q = (volatile uint32_t *)sq;
        q[0]=cc; q[1]=cc; q[2]=cc; q[3]=cc; q[4]=cc; q[5]=cc; q[6]=cc; q[7]=cc;
        __asm__ volatile("pref @%0" :: "r"(sq) : "memory");
    }
}

static void draw_wave(void)
{
    const int mid = (WY0 + WY1) / 2, half = (WY1 - WY0) / 2 - 2;
    for (int y = WY0; y < WY1; y++) { volatile uint16_t *p = FB + y * W; for (int x = 0; x < W; x++) p[x] = C_BG; }
    for (int x = 0; x < W; x++) {
        int32_t t = (int32_t)POS_MS + (x - HX) * MSPP;
        if (t < 0 || (uint32_t)t >= LEN_MS) continue;
        unsigned v = peak((uint32_t)t * 344u / 1000u);
        int hh = (int)(v * half / 255);
        if (!hh) continue;
        uint16_t c = x < HX ? C_PLAYED : C_WAVE;
        volatile uint16_t *p = FB + (mid - hh) * W + x;
        for (int y = -hh; y <= hh; y++, p += W) *p = c;
    }
    for (int y = WY0; y < WY1; y++) { FB[y * W + HX] = C_HEAD; }
}

void _start(void)
{
    TSTR &= (uint8_t)~0x4u;
    TCR2 = 0;
    TCOR2 = 0xFFFFFFFFu;
    TCNT2 = 0xFFFFFFFFu;
    TSTR |= 0x4u;

    uint32_t t0 = TCNT2;
    for (int i = 0; i < FILLN; i++) fill_screen(i & 1 ? C_BG : C_WAVE);
    uint32_t t1 = TCNT2;
    for (int i = 0; i < WAVEN; i++) draw_wave();
    uint32_t t2 = TCNT2;
    for (int i = 0; i < FILLN; i++) fill_cached(i & 1 ? C_BG : C_WAVE);
    uint32_t t3 = TCNT2;
    for (int i = 0; i < FILLN; i++) fill32(i & 1 ? C_BG : C_WAVE);
    uint32_t t4 = TCNT2;
    for (int i = 0; i < FILLN; i++) sq_fill(i & 1 ? C_BG : C_WAVE);
    uint32_t t5 = TCNT2;

    TSTR &= (uint8_t)~0x4u;        /* restore: stop TMU2 */

    MBOX[1] = t0 - t1;             /* fill ticks (down-counter) */
    MBOX[2] = FILLN;
    MBOX[3] = t1 - t2;             /* wave ticks */
    MBOX[4] = WAVEN;
    MBOX[5] = t2 - t3;             /* cached fill ticks */
    MBOX[6] = FILLN;
    MBOX[7] = t3 - t4;             /* 32-bit-store fill ticks */
    MBOX[8] = FILLN;
    MBOX[9] = t4 - t5;             /* store-queue burst fill ticks */
    MBOX[10] = FILLN;
    MBOX[0] = MAGIC;               /* written last: results ready when seen */
}
