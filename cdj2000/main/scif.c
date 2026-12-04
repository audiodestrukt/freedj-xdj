// The SH7763's SCIF, polled: enough for a console (Renesas SH7763 hardware
// manual, SCIF chapter: SCSCR TE, SCFSR TDFE/TEND, SCFTDR).
#include "scif.h"

#define SCIF_BASE(ch)  (0xFFE00000u + 0x10000u * (unsigned)(ch))
#define REG16(ch, o)   (*(volatile uint16_t *)(SCIF_BASE(ch) + (o)))
#define REG8(ch, o)    (*(volatile uint8_t *)(SCIF_BASE(ch) + (o)))
#define SCSCR   0x08
#define SCFTDR  0x0C
#define SCFSR   0x10
#define SCFCR   0x18
#define SCSCR_TE    0x0020
#define SCSCR_RE    0x0010
#define SCFSR_TEND  0x0040
#define SCFSR_TDFE  0x0020

void scif_init(int ch)
{
    // Keep whatever baud rate and format the loader set (SCSMR/SCBRR);
    // just make sure the transmitter and receiver are on.
    REG16(ch, SCSCR) |= SCSCR_TE | SCSCR_RE;
}

void hidshell_tap(char c) __attribute__((weak));   /* main/hidshell.cpp, XDJ only */

/* Buffered (scif_buffer(), once the main loop runs): channel 0's output
   goes into a ring that scif_service() feeds to the FIFO as it has room.
   Waiting on the UART, the 5 s summaries (~1.5 KB at 115200 baud: ~130 ms)
   froze the whole loop: a hitch in the screen every 5 s. A full ring
   waits, as before. */
static char ring[16384];
static volatile uint32_t ring_w, ring_r;
static int buffered;

void scif_buffer(int on) { buffered = on; }

static int fifo_take(int ch, char c)
{
    if (!(REG16(ch, SCFSR) & SCFSR_TDFE)) return 0;
    REG8(ch, SCFTDR) = (uint8_t)c;
    REG16(ch, SCFSR) &= (uint16_t)~(SCFSR_TDFE | SCFSR_TEND);
    return 1;
}

void scif_service(void)
{
    while (ring_r != ring_w && fifo_take(0, ring[ring_r % sizeof ring])) ring_r++;
}

static void raw_putc(int ch, char c)
{
    if (ch == 0 && buffered) {
        while (ring_w - ring_r >= sizeof ring) scif_service();   /* full: wait for room */
        ring[ring_w % sizeof ring] = c;
        ring_w++;
        scif_service();
        return;
    }
    while (!fifo_take(ch, c)) {}
}

void scif_putc(int ch, char c)
{
    if (ch == 0 && c != '\r' && hidshell_tap) hidshell_tap(c);
    if (c == '\n') raw_putc(ch, '\r');
    raw_putc(ch, c);
}

void scif_puts(int ch, const char *s)
{
    while (*s) scif_putc(ch, *s++);
}

void scif_hex(int ch, uint32_t v)
{
    static const char d[] = "0123456789abcdef";
    scif_puts(ch, "0x");
    for (int i = 28; i >= 0; i -= 4) scif_putc(ch, d[(v >> i) & 15]);
}

void scif_dec(int ch, int32_t v)
{
    char b[12];
    int i = 0;
    uint32_t u = v < 0 ? (uint32_t)(-(int64_t)v) : (uint32_t)v;
    if (v < 0) scif_putc(ch, '-');
    do { b[i++] = (char)('0' + u % 10); u /= 10; } while (u);
    while (i) scif_putc(ch, b[--i]);
}
