/* Stock's Ethernet setup, read with 32-bit accesses (BR reads bytes, which
 * the EtherC answers with one lane only), and the PHY's registers over MDIO
 * (bit-banged through PIR, reads only):
 *   P[0..23]  EtherC/E-DMAC 0x000..0x05C   P[24..47] 0x100..0x15C
 *   P[48..49] MAHR, MALR                    P[50..61] PHY r0..r6, r16..r31, packed two a word
 *   P[63] mailbox (MAGIC). */
#include <stdint.h>
#define P ((volatile uint32_t *)0xA8080A00u)
#define E(o) (*(volatile uint32_t *)(0xA4600000u + (o)))
#define PIR E(0x120)
enum { MDC = 1, MMD = 2, MDO = 4, MDI = 8 };
static void w(uint32_t v) { PIR = v; for (volatile int i = 0; i < 40; i++) {} }
static void bo(int b) { uint32_t v = MMD | (b ? MDO : 0); w(v); w(v | MDC); w(v); }
static uint16_t mdio_rd(int reg)
{
    for (int i = 0; i < 32; i++) bo(1);
    bo(0); bo(1); bo(1); bo(0);                       /* start, read */
    for (int i = 4; i >= 0; i--) bo(0);               /* PHY 0 */
    for (int i = 4; i >= 0; i--) bo((reg >> i) & 1);
    w(0); w(MDC); w(0); w(MDC); w(0);                 /* turnaround, released */
    uint16_t v = 0;
    for (int i = 0; i < 16; i++) { w(MDC); v = (uint16_t)(v << 1 | ((PIR >> 3) & 1)); w(0); }
    return v;
}
void _start(void)
{
    for (int i = 0; i < 24; i++) P[i] = E(i * 4);
    for (int i = 0; i < 24; i++) P[24 + i] = E(0x100 + i * 4);
    P[48] = E(0x1C0); P[49] = E(0x1C8);
    static const uint8_t regs[24] = {0,1,2,3,4,5,6,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31,31};
    for (int i = 0; i < 24; i += 2) P[50 + i / 2] = (uint32_t)mdio_rd(regs[i]) << 16 | mdio_rd(regs[i + 1]);
    P[63] = 0x4A444631u;               /* xdj_run.py's MAGIC */
}
