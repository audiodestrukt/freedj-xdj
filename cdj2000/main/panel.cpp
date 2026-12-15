// The front panel link (docs/panel.md): SCIF2 of the SH7763, clocked
// synchronous, 24-byte full-duplex exchanges driven by the main board.
#include "panel.h"
#include "tmu.h"
#include "con.h"

namespace cdj {

uint8_t force_val[kPayload], force_mask[kPayload];

namespace {
constexpr uint32_t kBase = 0xFFE20000u;
inline volatile uint16_t &r16(uint32_t o) { return *reinterpret_cast<volatile uint16_t *>(kBase + o); }
inline volatile uint8_t &r8(uint32_t o) { return *reinterpret_cast<volatile uint8_t *>(kBase + o); }
constexpr uint32_t SCSMR = 0x00, SCBRR = 0x04, SCSCR = 0x08, SCFTDR = 0x0C, SCFSR = 0x10,
                   SCFRDR = 0x14, SCFCR = 0x18, SCFDR = 0x1C, SCLSR = 0x24;
constexpr uint16_t RDF = 0x0002, TDFE = 0x0020, TEND = 0x0040;

uint8_t checksum(const uint8_t *p)
{
    unsigned s = 0;
    for (int i = 0; i < kPayload; i++) {
        s += p[i];
        if (s & 0x100) s = (s & 0xFF) + 1;     // end-around carry
    }
    return static_cast<uint8_t>(s);
}
} // namespace

void panel_init()
{
    // When we start after stock (the XDJ takeover), SCIF2 is already clocked
    // synchronous with the panel MCU's rate and clock direction (SCSCR.CKE);
    // overwriting them with the CDJ-2000's values left the real XDJ panel
    // silent. Keep mode, rate and clock bits; just reset the FIFOs and run
    // the link by hand (no DMA, no interrupts).
    const bool inherited = (r16(SCSMR) & 0x80) != 0;
    const uint16_t smr = inherited ? r16(SCSMR) : 0x80;
    const uint8_t brr = inherited ? r8(SCBRR) : 12;
    const uint16_t cke = inherited ? (r16(SCSCR) & 0x03) : 0;
    r16(SCSCR) = cke;
    r16(SCSMR) = smr;           // clocked synchronous
    r8(SCBRR) = brr;
    r16(SCFCR) = 0x06;          // reset both FIFOs
    r16(SCFCR) = 0x30;
    r16(SCSCR) = static_cast<uint16_t>(0x30 | cke);   // TE | RE, the clock as it was
}

namespace {
// The first few failures, with the SCIF's state: for bring-up on a real deck.
void diag(const char *what, int got, const uint8_t *rx)
{
    static int n;
    if (n >= 6) return;
    n++;
    con_printf("panel: %s, %d bytes in; SCFSR %04x SCLSR %04x SCFDR %04x SCSCR %04x;", what, got,
               r16(SCFSR), r16(SCLSR), r16(0x1C), r16(SCSCR));
    for (int i = 0; i < got && i < kFrame; i++) con_printf(" %02x", rx[i]);
    con_printf("\n");
}
} // namespace

#if BOARD_SH7724
// The XDJ-1000MK2's panel paces the link with BUSY, on the SH7724's PK0
// (stock 1.45: the exchange at 0x0942A1C6 and its DMA-done handler, and the
// waits at 0x0942B5E4 / 0x0942BA28). The panel reads ready when PK0 reads 0;
// the main board then holds PK0 low through the frame and sets it high again
// when the frame is done. Without the low the panel never answers (the line
// idles 0xFF), as freedj-3000's analyser found
// (docs/reference/xdj-1000mk2-panel-bus.md there).
namespace {
volatile uint8_t &pkdr() { return *reinterpret_cast<volatile uint8_t *>(0xA4050132u); }
uint32_t last_end;
void spin_us(uint32_t us) { const uint32_t t = tmu_us(); while (tmu_us() - t < us) {} }
} // namespace

bool panel_ready()
{
    // Ready, or 5 ms gone (stock times its wait out too; the emulator's port
    // reads back what was written).
    return !(pkdr() & 1) || tmu_us() - last_end > 5000;
}

bool panel_exchange(const Frame &want, Frame &report)
{
    Frame lamps = want;
    for (int i = 0; i < kPayload; i++) lamps.b[i] = static_cast<uint8_t>((lamps.b[i] & ~force_mask[i]) | (force_val[i] & force_mask[i]));
    uint8_t tx[kFrame], rx[kFrame];
    for (int i = 0; i < kPayload; i++) tx[i] = lamps.b[i];
    tx[kPayload] = checksum(tx);
    tx[kPayload + 1] = kSync;

    pkdr() = static_cast<uint8_t>(pkdr() & ~1);                // BUSY low: this frame is ours
    // As stock: TE / RE off, both FIFOs reset, errors cleared; then the
    // first 16 bytes into the transmit FIFO before TE / RE go on, so the
    // clock runs only for our frame.
    r16(SCSCR) = static_cast<uint16_t>(r16(SCSCR) & ~0x30);
    r16(SCFCR) = static_cast<uint16_t>(r16(SCFCR) | 0x06);
    if (r16(SCLSR) & 1) r16(SCLSR) = 0;
    r16(SCFSR) = static_cast<uint16_t>(r16(SCFSR) & ~(0x0080 | 0x0010 | 0x0008 | 0x0004 | 0x0001));
    r16(SCFCR) = static_cast<uint16_t>(r16(SCFCR) & ~0x06);
    spin_us(28);                                               // stock's gap before the first clock
    int sent = 0, got = 0;
    while (sent < 16) r8(SCFTDR) = tx[sent++];
    r16(SCSCR) = static_cast<uint16_t>(r16(SCSCR) | 0x30);
    const uint32_t t0 = tmu_us();
    bool ok = true;
    while (got < kFrame) {
        while (got < kFrame && (r16(SCFDR) & 0x7F)) rx[got++] = r8(SCFRDR);
        if (sent < kFrame && (r16(SCFDR) >> 8 & 0x7F) < 16) r8(SCFTDR) = tx[sent++];
        if (tmu_us() - t0 > 5000) { ok = false; break; }
    }
    r16(SCSCR) = static_cast<uint16_t>(r16(SCSCR) & ~0x30);    // off between frames, as stock
    r16(SCFSR) = static_cast<uint16_t>(r16(SCFSR) & ~(RDF | TDFE | TEND));
    pkdr() = static_cast<uint8_t>(pkdr() | 1);                 // BUSY released
    last_end = tmu_us();
    if (!ok) { diag("timeout", got, rx); return false; }
    if (rx[kPayload + 1] != kSync || rx[kPayload] != checksum(rx)) { diag("bad frame", got, rx); return false; }
    for (int i = 0; i < kPayload; i++) report.b[i] = rx[i];
    return true;
}
#else
bool panel_ready() { return true; }

bool panel_exchange(const Frame &want, Frame &report)
{
    Frame lamps = want;
    for (int i = 0; i < kPayload; i++) lamps.b[i] = static_cast<uint8_t>((lamps.b[i] & ~force_mask[i]) | (force_val[i] & force_mask[i]));
#if BOARD_SH7724
    struct Busy {                               // PK0 low for the frame, high after, however it ends
        Busy() { pkdr() = static_cast<uint8_t>(pkdr() & ~1); }
        ~Busy() {
            r16(SCSCR) = static_cast<uint16_t>(r16(SCSCR) & ~0x30);   // TE / RE off between frames, as stock
            pkdr() = static_cast<uint8_t>(pkdr() | 1);
            last_end = tmu_us();
        }
    } busy;
    // As stock: with TE / RE off, reset both FIFOs and clear the errors, then
    // turn them on for this frame only. A FIFO reset with RE on left the last
    // frame's tail in the receive FIFO, so every frame read 16 bytes late.
    r16(SCSCR) = static_cast<uint16_t>(r16(SCSCR) & ~0x30);
    r16(SCFCR) = static_cast<uint16_t>(r16(SCFCR) | 0x06);
    if (r16(SCLSR) & 1) r16(SCLSR) = 0;
    r16(SCFSR) = static_cast<uint16_t>(r16(SCFSR) & ~(0x0080 | 0x0010 | 0x0008 | 0x0004 | 0x0001));
    r16(SCFCR) = static_cast<uint16_t>(r16(SCFCR) & ~0x06);
    { const uint32_t t = tmu_us(); while (tmu_us() - t < 28) {} }   // stock's gap before the first clock
    xdj_preload(lamps);
    r16(SCSCR) = static_cast<uint16_t>(r16(SCSCR) | 0x30);
#endif
    uint8_t tx[kFrame], rx[kFrame];
    for (int i = 0; i < kPayload; i++) tx[i] = lamps.b[i];
    tx[kPayload] = checksum(tx);
    tx[kPayload + 1] = kSync;
    // An overrun (SCLSR.ORER) stops the SCIF receiving until it is cleared:
    // stock's DMA stopping at the takeover leaves one set. Clear it, and the
    // error flags, before every exchange.
    if (r16(SCLSR) & 1) r16(SCLSR) = 0;
    r16(SCFSR) = static_cast<uint16_t>(r16(SCFSR) & ~(0x0080 | 0x0010 | 0x0008 | 0x0004 | 0x0001));
    int got = 0;
    const uint32_t t0 = tmu_us();
    // Each byte out clocks one in: write and drain as we go, so a short
    // receive FIFO on the real part never overflows.
    for (int i = 0; i < kFrame; i++) {
        while (!(r16(SCFSR) & TDFE)) { if (tmu_us() - t0 > 5000) { diag("tx stuck", got, rx); return false; } }
        r8(SCFTDR) = tx[i];
        r16(SCFSR) = static_cast<uint16_t>(r16(SCFSR) & ~(TDFE | TEND));
        while (got < kFrame && (r16(SCFSR) & RDF)) rx[got++] = r8(SCFRDR);
    }
    while (got < kFrame) {
        if (r16(SCFSR) & RDF) { rx[got++] = r8(SCFRDR); continue; }
        if (tmu_us() - t0 > 5000) { diag("timeout", got, rx); return false; }
    }
    r16(SCFSR) = static_cast<uint16_t>(r16(SCFSR) & ~RDF);
    if (rx[kPayload + 1] != kSync || rx[kPayload] != checksum(rx)) { diag("bad frame", got, rx); return false; }
    for (int i = 0; i < kPayload; i++) report.b[i] = rx[i];
    return true;
}
#endif

} // namespace cdj
