/* Read SCIF2 (the XDJ panel link, 0xFFE20000) as stock leaves it, with
 * proper-width reads. OUT (16-bit): SCSMR, SCBRR, SCSCR, SCFSR, SCFCR,
 * SCFDR, SCSPTR, SCLSR. Read-only (SCFSR/SCLSR reads have no side effect). */
#include <stdint.h>
#define S 0xFFE20000u
#define OUT ((volatile uint16_t *)0xA8080D00u)
#define MBOX (*(volatile uint32_t *)0xA8080F00u)
void _start(void)
{
    OUT[0] = *(volatile uint16_t *)(S + 0x00);
    OUT[1] = *(volatile uint8_t  *)(S + 0x04);
    OUT[2] = *(volatile uint16_t *)(S + 0x08);
    OUT[3] = *(volatile uint16_t *)(S + 0x10);
    OUT[4] = *(volatile uint16_t *)(S + 0x18);
    OUT[5] = *(volatile uint16_t *)(S + 0x1C);
    OUT[6] = *(volatile uint16_t *)(S + 0x20);
    OUT[7] = *(volatile uint16_t *)(S + 0x24);
    MBOX = 0x4A444631u;
}
