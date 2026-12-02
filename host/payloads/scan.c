/* On-deck free-RAM finder: the longest run of 32-bit words equal to PATTERN
 * in [lo, hi) -- dense, every word, unlike sampling over the shell. Stock
 * fills unused DRAM with 0xAA, so a long 0xAA run is a staging candidate
 * (still re-checked and checksummed after upload: memory read as 0xAA now
 * may be claimed later).
 *   P[0] lo (P2)  P[1] hi (P2)  P[2] pattern  ->  P[3] run start  P[4] run bytes
 */
#include <stdint.h>
#define P ((volatile uint32_t *)0xA8080A00u)
void _start(void)
{
    const uint32_t *p = (const uint32_t *)P[0], *end = (const uint32_t *)P[1];
    const uint32_t pat = P[2];
    uint32_t best = 0, best_at = 0, run = 0, run_at = 0;
    for (; p < end; p++) {
        if (*(volatile const uint32_t *)p == pat) {
            if (!run) run_at = (uint32_t)p;
            run += 4;
            if (run > best) { best = run; best_at = run_at; }
        } else run = 0;
    }
    P[3] = best_at; P[4] = best;
}
