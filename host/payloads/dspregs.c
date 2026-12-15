/* Read the C6747's registers through the host port while stock runs (the
 * installer's ?dsp: to compare stock's audio set-up, playing, with FreeDJ's).
 * The shell's BR reads bytes, which the host port's data register does not
 * answer; this does 32-bit reads. Entered through GD, from stock's USB task:
 * stock's own DSP traffic may be part way through a transfer, so the
 * interrupts are masked while we hold the port and HPIA is put back as it
 * was. Read-only on the DSP side.
 *
 * DR_BASE (the scratch gap, linked by the Makefile per deck):
 *   +0x000  count of addresses (at most 96)
 *   +0x200  the addresses
 *   +0x380  the words read
 *   +0x500  'DSPR' once done
 */
#include <stdint.h>

#ifndef DR_BASE
#define DR_BASE 0xA80F4400u
#endif
#define HPIA (*(volatile uint32_t *)0xB8040000u)
#define HPID (*(volatile uint32_t *)0xB80C0000u)   /* not incrementing */
#define N    (*(volatile uint32_t *)(DR_BASE + 0x000u))
#define ADDR ((volatile uint32_t *)(DR_BASE + 0x200u))
#define WORD ((volatile uint32_t *)(DR_BASE + 0x380u))
#define DONE (*(volatile uint32_t *)(DR_BASE + 0x500u))

void _start(void)
{
    uint32_t sr, n = N;
    if (n > 96) n = 96;
    __asm__ volatile("stc sr,%0" : "=r"(sr));
    __asm__ volatile("ldc %0,sr" : : "r"(sr | 0xF0u));   /* IMASK 15 */
    const uint32_t was = HPIA;
    for (uint32_t i = 0; i < n; i++) {
        HPIA = ADDR[i];
        WORD[i] = HPID;
    }
    HPIA = was;
    __asm__ volatile("ldc %0,sr" : : "r"(sr));
    DONE = 0x52505344u;                                  /* 'DSPR' */
}
