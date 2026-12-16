/* Read SH-side registers with 32-bit accesses while stock runs (the
 * installer's ?panel: the DMA controllers, to find stock's front-panel
 * buffer). Same layout as dspregs.c. Read-only. */
#include <stdint.h>

#ifndef DR_BASE
#define DR_BASE 0xA80F4400u
#endif
#define N    (*(volatile uint32_t *)(DR_BASE + 0x000u))
#define ADDR ((volatile uint32_t *)(DR_BASE + 0x200u))
#define WORD ((volatile uint32_t *)(DR_BASE + 0x380u))
#define DONE (*(volatile uint32_t *)(DR_BASE + 0x500u))

void _start(void)
{
    uint32_t n = N;
    if (n > 96) n = 96;
    for (uint32_t i = 0; i < n; i++) WORD[i] = *(volatile uint32_t *)ADDR[i];
    DONE = 0x52505344u;                                  /* 'DSPR' */
}
