// The CDJ-2000's front panel: the link to its microcontroller (docs/panel.md)
// and a decoder from its reports to freedj-esp's deck events.
#pragma once
#include <stdint.h>
#include "deck_event.h"
#include "board.h"

namespace cdj {

constexpr int kFrame = BOARD_PANEL_FRAME;   // bytes each way per exchange (24 on the CDJ-2000, 32 on the XDJ-1000MK2)
constexpr int kPayload = kFrame - 2;        // then a checksum and the sync byte
constexpr uint8_t kSync = 0x8F;

struct Frame { uint8_t b[kPayload] = {}; };

// The panel's SCIF set up as the stock firmware sets it.
void panel_init();
// One exchange: send `lamps`, take the panel's reply.  False (and `report`
// untouched) on a timeout, a bad checksum or a missing sync byte.
bool panel_ready();   // XDJ-1000MK2: the panel's BUSY says ready (always true elsewhere)
bool panel_exchange(const Frame &lamps, Frame &report);

// Lamp bits in the main board's frame.  A zero mask: the deck has no such lamp.
struct Lamp { uint8_t off, mask; };
#if BOARD_XDJ1000MK2
// freedj-3000 docs/reference/xdj-1000mk2-panel-bus.md, "Lamps and the jog
// display", the fields marked driven: PLAY 0.0, CUE 0.4/0.5, MASTER TEMPO
// 1.2, QUANTIZE 1.3. The XDJ has no loop, reloop or tempo-reset lamps there.
constexpr Lamp kLampPlay{0x00, 0x01}, kLampCue{0x00, 0x30}, kLampLoopIn{0, 0},
    kLampLoopOut{0, 0}, kLampReloop{0, 0}, kLampTempoReset{0, 0},
    kLampMasterTempo{0x01, 0x04}, kLampQuantize{0x01, 0x08}, kLampDisc{0, 0}, kLampSd{0, 0}, kLampLink{0, 0};
// Stock's idle frame (bytes 0-29, the same doc), lamps cleared: VINYL lit
// (1.1, 1.7, 8.3, 8.4), byte 11 = 0x10 (0xFF there is standby, and only a
// power cycle brings the panel back), 22-24 = 0x02.
inline Frame idle_frame()
{
    Frame f;
    f.b[1] = 0xD3; f.b[8] = 0x58; f.b[11] = 0x10; f.b[22] = f.b[23] = f.b[24] = 0x02;
    return f;
}
#else
constexpr Lamp kLampPlay{0x01, 0x20}, kLampCue{0x01, 0x10}, kLampLoopIn{0x01, 0x02},
    kLampLoopOut{0x01, 0x04}, kLampReloop{0x01, 0x40}, kLampTempoReset{0x01, 0x80},
    kLampMasterTempo{0x02, 0x20}, kLampQuantize{0, 0}, kLampDisc{0x03, 0x02}, kLampSd{0x03, 0x08}, kLampLink{0x03, 0x80};
inline Frame idle_frame() { return Frame{}; }
#endif
inline void set_lamp(Frame &f, Lamp l, bool on) { f.b[l.off] = on ? (f.b[l.off] | l.mask) : (f.b[l.off] & ~l.mask); }

// Turns successive reports into deck events: key edges, jog and select-knob
// motion, the tempo slider, the DIRECTION lever.  A key with no deck event
// yet comes back as `raw_off`/`raw_mask` with type None.
class PanelDecoder {
public:
    struct Out { deck::Event ev; uint8_t raw_off = 0, raw_mask = 0; };
    // Up to `max` events from `report`; returns how many.
    int feed(const Frame &report, Out *out, int max);
private:
    Frame last_{};
    bool have_last_ = false;
    float tempo_ = -1.0f;
    bool touch_down_ = false;
    uint16_t touch_x_ = 0, touch_y_ = 0;   // last reported touch pixel
};

} // namespace cdj
