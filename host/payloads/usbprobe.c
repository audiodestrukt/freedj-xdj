/* Read-only probe of the SH7724's USB0 function controller (R8A66597
 * family, 0xA4D80000), which carries the stock HID shell. Interrupts are
 * masked while it runs, so stock's USB handler can't interleave; PIPESEL (a
 * window register) is put back. Output (16-bit values) at OUT:
 *   [0..0x37]  registers 0x00..0x6E
 *   [0x38 + 6*(n-1) ..]  pipe n = 1..9: PIPECFG, PIPEBUF, PIPEMAXP, PIPEPERI, PIPEnCTR, n
 */
#include <stdint.h>
#define USB 0xA4D80000u
#define R16(o) (*(volatile uint16_t *)(USB + (o)))
#define OUT ((volatile uint16_t *)0xA8080D00u)
#define MBOX (*(volatile uint32_t *)0xA8080F00u)

void _start(void)
{
    uint32_t sr, masked;
    __asm__ volatile("stc sr, %0" : "=r"(sr));
    masked = sr | 0xF0u;
    __asm__ volatile("ldc %0, sr" :: "r"(masked));
    for (unsigned o = 0; o < 0x70; o += 2) OUT[o / 2] = R16(o);
    const uint16_t sel = R16(0x64);
    for (unsigned n = 1; n <= 9; n++) {
        R16(0x64) = (uint16_t)n;
        volatile uint16_t *p = OUT + 0x38 + 6 * (n - 1);
        p[0] = R16(0x68); p[1] = R16(0x6A); p[2] = R16(0x6C); p[3] = R16(0x6E);
        p[4] = R16(0x70 + 2 * (n - 1)); p[5] = (uint16_t)n;
    }
    R16(0x64) = sel;
    __asm__ volatile("ldc %0, sr" :: "r"(sr));
    MBOX = 0x4A444631u;
}
