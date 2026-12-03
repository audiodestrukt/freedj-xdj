// The CDJ-2000's front panel report (24-byte frame, docs/panel.md) and its
// lamps, for the shared control layer (main/hid.h).
#pragma once
#include "hid.h"

namespace hid {

inline const Map &cdj2000_map()
{
    static constexpr Key keys[] = {
        {0x10, 0x01, Ctl::Play, 0, false},        {0x10, 0x02, Ctl::Cue, 0, false},
        {0x10, 0x04, Ctl::Reloop, 0, false},      {0x10, 0x08, Ctl::LoopOut, 0, false},
        {0x10, 0x10, Ctl::LoopIn, 0, false},      {0x10, 0x20, Ctl::HotCueA, 0, false},
        {0x10, 0x40, Ctl::HotCueB, 0, false},     {0x10, 0x80, Ctl::HotCueC, 0, false},
        {0x11, 0x01, Ctl::BrowsePush, 0, false},  {0x11, 0x02, Ctl::BeatLoop4, 0, false},
        {0x11, 0x04, Ctl::Sync, 0, false},        // BEAT SYNC    (bits tbc on a real panel)
        {0x11, 0x08, Ctl::Slip, 0, false},
        {0x11, 0x10, Ctl::BeatJumpBack, 0, false},
        {0x11, 0x20, Ctl::BeatJumpFwd, 0, false},
        {0x11, 0x40, Ctl::LoopHalve, 0, false},
        {0x11, 0x80, Ctl::LoopDouble, 0, false},
        {0x12, 0x01, Ctl::Master, 0, false},
        {0x12, 0x80, Ctl::TempoRange, 0, false},  {0x13, 0x40, Ctl::MasterTempo, 0, false},
        {0x13, 0x80, Ctl::TempoReset, 0, false},  {0x14, 0x10, Ctl::Back, 0, false},
        {0x14, 0x08, Ctl::Menu, 0, false},        // MENU / UTILITY
        {0x15, 0x01, Ctl::CallPrev, 0, false},    {0x15, 0x02, Ctl::CallNext, 0, false},
        {0x15, 0x04, Ctl::MemoryDelete, 0, false}, {0x15, 0x08, Ctl::MemoryAdd, 0, false},
    };
    // Bytes whose bits are all keys (0x0F holds the lever and the jog's flags).
    static constexpr uint8_t key_bytes[] = {0x10, 0x11, 0x12, 0x13, 0x14, 0x15};
    static constexpr uint8_t idle[][2] = {{0, 0}};
    static constexpr Map m = {
        "CDJ-2000",
        keys, sizeof keys / sizeof keys[0],
        key_bytes, sizeof key_bytes,
        0x08,                   // jog
        0x0E,                   // select knob
        0x0F, 0x02,             // DIRECTION lever, set = FWD
        0x04, 0x06,             // tempo slider, against its centre reference
        -1, {},                 // no touch screen
        {{0x01, 0x20}, {0x01, 0x10}, {0x01, 0x02}, {0x01, 0x04}, {0x01, 0x40}, {0x02, 0x20}, {0x01, 0x80}, {0, 0}},
        idle, 1,
    };
    return m;
}

} // namespace hid
