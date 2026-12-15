// The front panel: the link to its microcontroller (docs/panel.md), the
// transport only. What the reports mean is main/hid.h.
#pragma once
#include <stdint.h>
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

// Bytes forced into every frame sent (the shell's PS, for finding what the
// unmapped bytes do): sent = (lamps & ~mask) | (val & mask).
extern uint8_t force_val[kPayload], force_mask[kPayload];

} // namespace cdj
