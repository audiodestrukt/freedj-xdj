/* Take the XDJ-1000MK2 over from the running stock firmware and start
 * FreeDJ's own image (cdj2000/build-xdj1000mk2/main.bin), all in RAM: no
 * flash is written; a power cycle boots stock again.
 *
 * Linked at 0xB4900000 (P2), outside the image's destination; the image is
 * staged at P[0] by the fast loader first. Entered through the GD redirect.
 *   P[0] source (P2), P[1] length in bytes (multiple of 4)
 * The args live at 0x148FFF00, between the staged image and this code: the
 * scratch gap stock's tools use (0x08080A00) is FreeDJ's own code once FreeDJ
 * runs, and a reload from FreeDJ's shell (host/xdj_freedj.py) uses this too.
 *
 * Stock's state that could corrupt the copy or the new image is stopped:
 *  - interrupts: SR.BL = 1, IMASK = 15 (FreeDJ is polled; it expects this);
 *  - DMA: DMAC0 and DMAC1 DMAOR = 0 (stock's USB-stick DMA, among others),
 *    and the Ethernet E-DMAC reset (EDMR.SRST), which writes received frames
 *    into stock's RAM;
 *  - caches: CCR = ICI | OCI, both off. That discards stock's dirty lines,
 *    which is the point: stock is finished, and a later write-back would
 *    land on the new image. FreeDJ runs uncached (P2) and expects caches off.
 * Then copy the image to DRAM base 0xA8000000 and jump to 0xA8000800, as the
 * emulator's -kernel path and cdj2000/main/start.S expect. Never returns.
 */
#include <stdint.h>
#define P ((volatile uint32_t *)0xB48FFF00u)   /* just below the takeover: not in any image */

__attribute__((section(".text.startup"), noreturn)) void _start(void)
{
    const uint32_t *src = (const uint32_t *)P[0];
    const uint32_t n = P[1] / 4;

    uint32_t sr;
    __asm__ volatile("stc sr, %0" : "=r"(sr));
    sr |= 0x100000F0u;                                     /* BL, IMASK 15 */
    __asm__ volatile("ldc %0, sr" :: "r"(sr));

    *(volatile uint16_t *)0xFE008060u = 0;                 /* DMAC0 DMAOR: stop */
    *(volatile uint16_t *)0xFDC08060u = 0;                 /* DMAC1 DMAOR: stop */
    /* The reset clears the MAC registers too: keep the unit's own MAC (stock
     * set it) for FreeDJ's netstack to pick up (board.h BOARD_ETH_KEEP_MAC). */
    const uint32_t mahr = *(volatile uint32_t *)0xA46001C0u, malr = *(volatile uint32_t *)0xA46001C8u;
    *(volatile uint32_t *)0xA4600000u = 1;                 /* E-DMAC EDMR: software reset */
    for (volatile int i = 0; i < 10000; i++) {}
    *(volatile uint32_t *)0xA46001C0u = mahr;
    *(volatile uint32_t *)0xA46001C8u = malr;

    *(volatile uint32_t *)0xFF00001Cu = 0x00000808u;       /* CCR: ICI|OCI, caches off (we run from P2) */
    __asm__ volatile("nop;nop;nop;nop;nop;nop;nop;nop" ::: "memory");

    volatile uint32_t *dst = (volatile uint32_t *)0xA8000000u;
    for (uint32_t i = 0; i < n; i++) dst[i] = src[i];

    __asm__ volatile("jmp @%0\n\tnop" :: "r"(0xA8000800u));
    for (;;) {}
}
