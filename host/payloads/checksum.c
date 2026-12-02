/* Tiny on-deck verifier: sum 32-bit words over a region, write sum to a mailbox.
 * Params read from a fixed arg area so the host need not recompile per run:
 *   P[0] = base (P2 address), P[1] = word count, P[2] = mailbox (P2 address).
 * Returns (rts). No division -> no libgcc, so _start is at the blob base.
 */
#include <stdint.h>
#define P ((volatile uint32_t *)0xA8080A00u)
void _start(void)
{
    volatile uint32_t *base = (volatile uint32_t *)P[0];
    uint32_t n = P[1];
    volatile uint32_t *mb = (volatile uint32_t *)P[2];
    uint32_t s = 0;
    for (uint32_t i = 0; i < n; i++) s += base[i];
    *mb = s;
}
