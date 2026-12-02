/* Fill both of the stock firmware's live framebuffers with a solid colour,
 * REPEAT times, then write a mailbox marker and return to the caller.
 *
 * Run address is the P2 uncached staging alias; entry is _start at offset 0.
 * Framebuffer addresses are the P2 aliases of the live LDSA1R/LDSA1R_2 values
 * read from the LCDC (0x14600000 / 0x146BB800). Writes MUST go through P2 so
 * they reach DRAM where the LCDC DMA scans, not sit in the D-cache.
 *
 * Stores are volatile so GCC cannot turn the loop into a memset() call
 * (there is no libc here) and cannot elide the writes.
 */
#include <stdint.h>

#define FB0    ((volatile uint16_t *)0xB4600000u)
#define FB1    ((volatile uint16_t *)0xB46BB800u)
#define NPX    (800 * 480)
#define COLOR  0xF800u          /* RGB565 red */
#define REPEAT 40               /* hold red ~seconds so it is visible */
#define MBOX   ((volatile uint32_t *)0xA8080A80u)
#define MAGIC  0x4A444631u

void _start(void)
{
    for (int r = 0; r < REPEAT; r++)
        for (int i = 0; i < NPX; i++) {
            FB0[i] = COLOR;
            FB1[i] = COLOR;
        }
    *MBOX = MAGIC;
}
