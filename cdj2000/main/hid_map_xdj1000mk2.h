// The XDJ-1000MK2's panel report (32-byte frame) and its lamps, for the
// shared control layer (main/hid.h). From freedj-3000's
// docs/reference/xdj-1000mk2-panel-bus.md, each key named on the unit:
//
//   16.0 PLAY  16.1 CUE  16.2 RELOOP/EXIT  16.3 LOOP OUT  16.4 LOOP IN  16.7 REV
//   17.0 the browse knob's push
//   18.0 TRACK SEARCH <  18.1 TRACK SEARCH >  18.2 SEARCH <<  18.3 SEARCH >>
//   19.0 QUANTIZE  19.1 TIME MODE  19.2 BACK  19.3 TAG TRACK  19.4 SHORTCUT
//   19.5 TRACK FILTER                                (the KEY1 analog ladder)
//   20.0 VINYL  20.1 TEMPO RANGE  20.2 MASTER TEMPO  (an analog ladder too)
//
// The ladders glitch: a press passes through its neighbour's code for
// 30-90 ms, so their keys settle 100 ms. BEAT SYNC, MASTER, SLIP, the
// memory and call keys are on the touch screen (main/engine.cpp), not here.
#pragma once
#include "hid.h"

namespace hid {

inline const Map &xdj1000mk2_map()
{
    static constexpr uint8_t kLadder = 100;
    static constexpr Key keys[] = {
        {0x10, 0x01, Ctl::Play, 0, false},        {0x10, 0x02, Ctl::Cue, 0, false},
        {0x10, 0x04, Ctl::Reloop, 0, false},      {0x10, 0x08, Ctl::LoopOut, 0, false},
        {0x10, 0x10, Ctl::LoopIn, 0, false},      {0x10, 0x80, Ctl::Reverse, 0, true},
        {0x11, 0x01, Ctl::BrowsePush, 0, false},
        {0x12, 0x01, Ctl::TrackPrev, 0, false},   {0x12, 0x02, Ctl::TrackNext, 0, false},
        {0x12, 0x04, Ctl::SearchRev, 0, false},   {0x12, 0x08, Ctl::SearchFwd, 0, false},
        {0x13, 0x01, Ctl::Quantize, kLadder, false}, {0x13, 0x02, Ctl::TimeMode, kLadder, false},
        {0x13, 0x04, Ctl::Back, kLadder, false},     {0x13, 0x08, Ctl::TagTrack, kLadder, false},
        {0x13, 0x10, Ctl::Shortcut, kLadder, false}, {0x13, 0x20, Ctl::TrackFilter, kLadder, false},
        {0x14, 0x01, Ctl::Vinyl, kLadder, false},    {0x14, 0x02, Ctl::TempoRange, kLadder, false},
        {0x14, 0x04, Ctl::MasterTempo, kLadder, false},
    };
    static constexpr uint8_t key_bytes[] = {0x10, 0x11, 0x12, 0x13, 0x14};
    // Stock's idle frame (the same doc), lamps cleared: VINYL lit (1.1, 1.7,
    // 8.3, 8.4), byte 11 = 0x10 (0xFF there is standby, and only a power
    // cycle brings the panel back), 22-24 = 0x02.
    static constexpr uint8_t idle[][2] = {{1, 0xD3}, {8, 0x58}, {11, 0x10}, {22, 0x02}, {23, 0x02}, {24, 0x02}};
    static constexpr Map m = {
        "XDJ-1000MK2",
        keys, sizeof keys / sizeof keys[0],
        key_bytes, sizeof key_bytes,
        0x08,                   // jog, ~3272 counts a turn, up clockwise
        0x0E,                   // browse knob, +1 a detent clockwise
        -1, 0,                  // no DIRECTION lever: the REV key (latched)
        0x04, -1,               // tempo slider against mid travel (no centre reference checked yet)
        0x16,                   // touch X (from the right edge), Y (from the top), 10-bit
        // As the stock firmware's default (NXS2) constants: X = 794 - (790 rx - 23700) / 961,
        // Y = (469 ry - 18760) / 921 + 5.
        {-790, 23700, 961, 794, 469, -18760, 921, 5, 800, 480},
        // PLAY 0.0, CUE 0.4/0.5, MASTER TEMPO 1.2, QUANTIZE 1.3; no loop, reloop or tempo-reset lamps there.
        {{0x00, 0x01}, {0x00, 0x30}, {0, 0}, {0, 0}, {0, 0}, {0x01, 0x04}, {0, 0}, {0x01, 0x08}},
        idle, sizeof idle / sizeof idle[0],
    };
    return m;
}

} // namespace hid
