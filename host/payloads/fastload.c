/* RAM-resident fast loader for the stock 1.45 HID shell: receives whole
 * 64-byte HID OUT reports straight from the USB0 controller instead of one
 * 4-byte LW command per report (~16x). Entered through the GD redirect like
 * any payload; nothing touches flash; a power cycle removes it.
 *
 * Stock (probed by host/xdj_usbprobe.py): the HID OUT endpoint 6 is pipe 6
 * (interrupt, 64-byte single buffer, PID = BUF), read by the CPU through
 * D1FIFO (D1FIFOSEL = 0x0806: pipe 6, 32-bit) on a pipe-6 BRDY interrupt.
 * The loader masks interrupts (SR.IMASK = 15) so stock's handler can't take
 * a packet, then does what that handler does in a tight loop: wait for pipe
 * 6's BRDY, clear it, read DTLN bytes from D1FIFO. The controller NAKs the
 * host until the buffer is read, so the host is paced for free.
 *
 * Stream (host/xdj_fastload.py): any reports until the header (the host
 * sends harmless "?V" commands first, so whatever stock reads before the
 * mask is harmless), then the header {HDR_MAGIC x2, dest, nbytes}, then
 * nbytes of data, 64 per report.
 *
 * Args P[0] dest (P2), P[1] nbytes (multiple of 4), P[2] idle timeout in
 * TMU2 ticks. Results P[3] bytes stored, P[4] hash (checksum.c's), P[5]
 * reports skipped before the header, P[6] status (1 ok, 2 timeout, 3 bad
 * header, 4 short packet), then MBOX = MAGIC.
 */
#include <stdint.h>
/* Per deck (host/payloads/Makefile): the parameter block, mailbox and USB
 * function controller. The defaults are the XDJ-1000MK2's (linked at
 * 0xA8080B00, HID on USB0); the XDJ-700 build (fastload_xdj700.bin) uses its
 * stock 1.15 scratch gap, the same layout 0x73A00 up (linked at 0xA80F4500),
 * and USB1, since its USB0 is the host controller of the front USB-A port.
 * The pipe setup (HID OUT on pipe 6, D1FIFOSEL 0x0806) is the same on both. */
#ifndef FL_PARAMS
#define FL_PARAMS 0xA8080A00u
#endif
#ifndef FL_MBOX
#define FL_MBOX   0xA8080F00u
#endif
#ifndef FL_USB
#define FL_USB    0xA4D80000u
#endif
#define P    ((volatile uint32_t *)FL_PARAMS)
#define MBOX (*(volatile uint32_t *)FL_MBOX)
#define USB  FL_USB
#define R16(o) (*(volatile uint16_t *)(USB + (o)))
#define D1FIFO    (*(volatile uint32_t *)(USB + 0x120))
#define D1FIFOSEL 0x2C
#define D1FIFOCTR 0x2E
#define BRDYSTS   0x46
#define PIPE6     (1u << 6)
#define FRDY 0x2000u
#define BCLR 0x4000u
#define TMU 0xFFD80000u
#define TSTR  (*(volatile uint8_t  *)(TMU + 0x04))
#define TCOR2 (*(volatile uint32_t *)(TMU + 0x20))
#define TCNT2 (*(volatile uint32_t *)(TMU + 0x24))
#define TCR2  (*(volatile uint16_t *)(TMU + 0x28))
#define HDR_MAGIC 0x4B4C4446u   /* "FDLK" */

/* One packet into buf (16 words); returns its length, or -1 on idle timeout. */
static int packet(uint32_t *buf, uint32_t idle)
{
    const uint32_t t0 = TCNT2;
    while (!(R16(BRDYSTS) & PIPE6))
        if (t0 - TCNT2 > idle) return -1;
    R16(BRDYSTS) = (uint16_t)~PIPE6;              /* write 0 to clear */
    uint32_t ctr;
    while (!((ctr = R16(D1FIFOCTR)) & FRDY))
        if (t0 - TCNT2 > idle) return -1;
    const int n = (int)(ctr & 0xFFFu);
    if (n == 0) { R16(D1FIFOCTR) = BCLR; return 0; }
    for (int i = 0; i < (n + 3) / 4 && i < 16; i++) buf[i] = D1FIFO;
    return n;
}

__attribute__((section(".text.startup"))) void _start(void)   /* the entry: first in .text */
{
    uint32_t sr;
    __asm__ volatile("stc sr, %0" : "=r"(sr));
    __asm__ volatile("ldc %0, sr" :: "r"(sr | 0xF0u));       /* mask interrupts */
    const uint16_t sel = R16(D1FIFOSEL);
    R16(D1FIFOSEL) = 0x0806;                                /* pipe 6, 32-bit (stock's) */

    TSTR &= (uint8_t)~0x4u;
    TCR2 = 0; TCOR2 = 0xFFFFFFFFu; TCNT2 = 0xFFFFFFFFu;
    TSTR |= 0x4u;

    volatile uint32_t *dst = (volatile uint32_t *)P[0];
    const uint32_t nbytes = P[1], idle = P[2];
    uint32_t buf[16], got = 0, skipped = 0, status = 1, h = 0;
    for (;;) {                                              /* find the header */
        const int n = packet(buf, idle);
        if (n < 0) { status = 2; goto out; }
        if (n >= 16 && buf[0] == HDR_MAGIC && buf[1] == HDR_MAGIC) {
            if (buf[2] != P[0] || buf[3] != nbytes) { status = 3; goto out; }
            break;
        }
        skipped++;
    }
    while (got < nbytes) {
        const int n = packet(buf, idle);
        if (n < 0) { status = 2; break; }
        const uint32_t want = nbytes - got < 64 ? nbytes - got : 64;
        if ((uint32_t)n < want) { status = 4; break; }
        for (uint32_t i = 0; i < want / 4; i++) dst[got / 4 + i] = buf[i];
        got += want;
    }
    for (uint32_t i = 0; i < got / 4; i++) h = ((h << 5) | (h >> 27)) + (dst[i] ^ i);
out:
    R16(BRDYSTS) = (uint16_t)~PIPE6;
    R16(D1FIFOSEL) = sel;
    __asm__ volatile("ldc %0, sr" :: "r"(sr));
    P[3] = got; P[4] = h; P[5] = skipped; P[6] = status;
    MBOX = 0x4A444631u;
}
