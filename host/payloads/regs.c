/* Read SH-4A control registers with 32-bit accesses (the shell's BR reads
 * bytes, which control registers may not answer): P[0..3] = CCR, MMUCR,
 * RAMCR, QACR0. Read-only. */
#include <stdint.h>
#define P ((volatile uint32_t *)0xA8080A00u)
void _start(void)
{
    P[0] = *(volatile uint32_t *)0xFF00001Cu;
    P[1] = *(volatile uint32_t *)0xFF000010u;
    P[2] = *(volatile uint32_t *)0xFF000074u;
    P[3] = *(volatile uint32_t *)0xFF000038u;
}
