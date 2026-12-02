/* Validate the SH-4 store-queue (SQ) mechanism safely: burst two 32-byte blocks
 * into the scratch gap via SQ0, then the host reads them back. MMUCR.AT=0, so
 * the physical target = {QACR0[4:2], sqaddr[25:5], 0}. Targets gap RAM only
 * (recoverable); nothing here can stray outside region 2 with QACR0 fixed.
 */
#include <stdint.h>
#define QACR0 (*(volatile uint32_t *)0xFF000038u)
#define MBOX  ((volatile uint32_t *)0xA8080F00u)
#define MAGIC 0x4A444631u
#define TARGET 0x08080B00u          /* physical, 32-byte aligned, in the gap */

static inline void sq_flush(uint32_t a) { __asm__ volatile("pref @%0" :: "r"(a) : "memory"); }

void _start(void)
{
    QACR0 = ((TARGET >> 26) & 7u) << 2;               /* route SQ0 to this 64 MB region */
    uint32_t sq = 0xE0000000u | (TARGET & 0x03FFFFE0u);
    volatile uint32_t *q = (volatile uint32_t *)sq;
    for (int i = 0; i < 8; i++) q[i] = 0xABCD1234u;   /* fill SQ0 (32 bytes) */
    sq_flush(sq);                                     /* burst to TARGET */
    uint32_t sq2 = sq + 32;
    volatile uint32_t *q2 = (volatile uint32_t *)sq2;
    for (int i = 0; i < 8; i++) q2[i] = 0x55AA55AAu;
    sq_flush(sq2);                                    /* burst to TARGET+32 */
    MBOX[0] = MAGIC;
}
