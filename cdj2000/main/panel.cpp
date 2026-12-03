// The front panel link (docs/panel.md): SCIF2 of the SH7763, clocked
// synchronous, 24-byte full-duplex exchanges driven by the main board.
#include "panel.h"
#include "tmu.h"
#include "con.h"

namespace cdj {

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

#if BOARD_XDJ1000MK2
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

bool panel_exchange(const Frame &lamps, Frame &report)
{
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

bool panel_exchange(const Frame &lamps, Frame &report)
{
#if BOARD_XDJ1000MK2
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

namespace {
struct KeyMap { uint8_t off, mask; deck::Type type; int16_t delta; float position; };
constexpr KeyMap kKeys[] = {
    {0x10, 0x01, deck::Type::PlayPause, 0, 0},   {0x10, 0x02, deck::Type::Cue, 0, 0},
    {0x10, 0x04, deck::Type::ReloopExit, 0, 0},  {0x10, 0x08, deck::Type::LoopOut, 0, 0},
    {0x10, 0x10, deck::Type::LoopIn, 0, 0},      {0x10, 0x20, deck::Type::HotCue, 1, 0},
    {0x10, 0x40, deck::Type::HotCue, 2, 0},      {0x10, 0x80, deck::Type::HotCue, 3, 0},
    {0x11, 0x01, deck::Type::Load, 0, 0},        {0x11, 0x02, deck::Type::BeatLoop, 0, 4.0f},
    {0x11, 0x04, deck::Type::Sync, 0, 0},        // BEAT SYNC    (⚠ bits tbc on a real panel)
    {0x11, 0x08, deck::Type::Slip, 0, 0},        // SLIP
    {0x11, 0x10, deck::Type::BeatJump, -4, 0},   // BEAT JUMP back 4
    {0x11, 0x20, deck::Type::BeatJump, 4, 0},    // BEAT JUMP forward 4
    {0x11, 0x40, deck::Type::LoopHalve, 0, 0},   // LOOP 1/2
    {0x11, 0x80, deck::Type::LoopDouble, 0, 0},  // LOOP x2
    {0x12, 0x01, deck::Type::Master, 0, 0},      // MASTER
    {0x12, 0x80, deck::Type::TempoRange, 0, 0},  {0x13, 0x40, deck::Type::KeyLock, 0, 0},
    {0x13, 0x80, deck::Type::TempoReset, 0, 0},  {0x14, 0x10, deck::Type::Back, 0, 0},
    {0x14, 0x08, deck::Type::Menu, 0, 0},         // MENU / UTILITY
    {0x15, 0x01, deck::Type::CueCall, -1, 0},    {0x15, 0x02, deck::Type::CueCall, 1, 0},
    {0x15, 0x04, deck::Type::MemoryDelete, 0, 0}, {0x15, 0x08, deck::Type::MemoryAdd, 0, 0},
};
// Bytes whose bits are all keys (0x0F holds the lever and the jog's flags).
constexpr uint8_t kKeyBytes[] = {0x10, 0x11, 0x12, 0x13, 0x14, 0x15};
inline uint16_t be16(const Frame &f, int o) { return static_cast<uint16_t>(f.b[o] << 8 | f.b[o + 1]); }
} // namespace

int PanelDecoder::feed(const Frame &r, Out *out, int max)
{
    int n = 0;
    auto push = [&](const Out &o) { if (n < max) out[n++] = o; };
    if (!have_last_) { last_ = r; have_last_ = true; tempo_ = -1.0f; }
    for (uint8_t off : kKeyBytes) {
        const uint8_t changed = static_cast<uint8_t>(r.b[off] ^ last_.b[off]);
        for (uint8_t m = 1; m; m = static_cast<uint8_t>(m << 1)) {
            if (!(changed & m)) continue;
            Out o;
            o.ev.pressed = (r.b[off] & m) != 0;
            o.raw_off = off;
            o.raw_mask = m;
            for (const KeyMap &k : kKeys) {
                if (k.off == off && k.mask == m) {
                    o.ev.type = k.type; o.ev.delta = k.delta; o.ev.position = k.position;
                }
            }
            push(o);
        }
    }
    if ((r.b[0x0F] ^ last_.b[0x0F]) & 0x02) {          // DIRECTION lever: set = FWD
        Out o; o.ev.type = deck::Type::Reverse; o.ev.pressed = !(r.b[0x0F] & 0x02); push(o);
    }
    if (const int16_t d = static_cast<int16_t>(be16(r, 0x08) - be16(last_, 0x08))) {
        Out o; o.ev.type = deck::Type::Jog; o.ev.delta = d; push(o);
    }
    if (const int8_t d = static_cast<int8_t>(r.b[0x0E] - last_.b[0x0E])) {
        Out o; o.ev.type = deck::Type::Browse; o.ev.delta = d; push(o);
    }
    // The touch screen: the panel MCU digitises the resistive panel (it reads
    // the touch ADC over its own SPI) and forwards the raw 10-bit X/Y to us in
    // the panel report -- BE16 at 0x16 and 0x18, < 32 meaning pen-up.  So MAIN
    // reads touch here, from the panel link, not over SPI itself.  Calibrate to
    // pixels the way the stock firmware's default (NXS2) constants do, then emit
    // press / move / release edges.  Only the XDJ's 32-byte frame carries these.
    if (kPayload >= 0x1a) {
        const uint16_t rx = be16(r, 0x16), ry = be16(r, 0x18);
        const bool down = rx >= 32 && ry >= 32;
        if (down) {
            int px = 794 - (790 * rx - 23700) / 961;
            int py = (469 * ry - 18760) / 921 + 5;
            px = px < 0 ? 0 : px > 799 ? 799 : px;
            py = py < 0 ? 0 : py > 479 ? 479 : py;
            if (!touch_down_ || px != touch_x_ || py != touch_y_) {
                Out o; o.ev.type = deck::Type::Touch; o.ev.pressed = true;
                o.ev.delta = static_cast<int16_t>(px); o.ev.position = static_cast<float>(py);
                push(o);
            }
            touch_down_ = true; touch_x_ = static_cast<uint16_t>(px); touch_y_ = static_cast<uint16_t>(py);
        } else if (touch_down_) {
            touch_down_ = false;
            Out o; o.ev.type = deck::Type::Touch; o.ev.pressed = false;
            o.ev.delta = static_cast<int16_t>(touch_x_); o.ev.position = static_cast<float>(touch_y_);
            push(o);
        }
    }
    const uint16_t pos = be16(r, 0x04), centre = BOARD_TEMPO_CENTRE_REF ? be16(r, 0x06) : 0x8000;
    if (centre) {                                       // no centre reference, no tempo
        float t = 0.5f + (static_cast<float>(pos) - static_cast<float>(centre)) / 65536.0f;
        t = t < 0.0f ? 0.0f : t > 1.0f ? 1.0f : t;
        if (tempo_ < 0.0f || t - tempo_ > 0.001f || tempo_ - t > 0.001f) {
            if (tempo_ >= 0.0f) { Out o; o.ev.type = deck::Type::TempoFader; o.ev.position = t; push(o); }
            tempo_ = t;
        }
    }
    last_ = r;
    return n;
}

} // namespace cdj
