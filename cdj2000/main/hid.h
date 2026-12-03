// The deck's controls, board-agnostic: what the front panel's report means
// (named controls, debounced), and what each control does (deck events).
//
//   panel.cpp      the link to the panel CPU (transport only)
//   hid_map_*.h    one board's report: which bit is which key, where the
//                  jog, browse knob, tempo slider and touch screen sit, and
//                  its lamps
//   hid.cpp        the shared part: key debounce (with a settle time per
//                  key, for the XDJ's analog key ladders), the tempo slider
//                  filtered so a slider at rest is quiet, touch as clean
//                  down/up taps, and one control -> deck::Event table
//
// A new board (the CDJ-2000 port, a CDJ-900...) is a new hid_map_*.h.
// Plain C++, no hardware: tools/test_hid.cpp runs it on the host.
#pragma once
#include <stdint.h>
#include "deck_event.h"

namespace hid {

// Every control any supported board has, by what it is.
enum class Ctl : uint8_t {
    None,
    Play, Cue, LoopIn, LoopOut, Reloop, BeatLoop4, LoopHalve, LoopDouble,
    HotCueA, HotCueB, HotCueC, BeatJumpBack, BeatJumpFwd,
    CallPrev, CallNext, MemoryDelete, MemoryAdd,
    Sync, Master, Slip, Reverse,
    TempoRange, MasterTempo, TempoReset,
    BrowsePush, Back, Menu, Browse,
    TrackPrev, TrackNext, SearchRev, SearchFwd,
    Vinyl, Quantize, TimeMode, TagTrack, Shortcut, TrackFilter,
    Count
};
const char *name(Ctl c);

// One key: a bit of the report. `settle_ms`: the bit must read its new
// value this long before the key changes (0: at once, the panel CPU has
// debounced it). `latch`: a key that toggles a held state (the XDJ's REV
// key stands for the CDJ-2000's DIRECTION lever).
struct Key { uint8_t off, mask; Ctl ctl; uint8_t settle_ms; bool latch; };

// The resistive touch screen, raw ADC -> pixels: p = (a * raw + b) / c + d,
// clamped to the screen.
struct TouchCal { int ax, bx, cx, dx, ay, by, cy, dy, w, h; };

// A lamp: bits of the main board's frame to the panel (mask 0: the board
// has no such lamp).
struct Lamp { uint8_t off, mask; };
struct Lamps { Lamp play, cue, loop_in, loop_out, reloop, master_tempo, tempo_reset, quantize; };

struct Map {
    const char *board;
    const Key *keys; int nkeys;
    const uint8_t *key_bytes; int nkey_bytes;   // every bit of these is a key (unmapped bits are reported raw)
    int jog_off;            // BE16 free-running counter
    int browse_off;         // 8-bit wrapping counter
    int lever_off;          // DIRECTION lever (-1: none); `lever_mask` set = FWD
    uint8_t lever_mask;
    int tempo_off;          // BE16 slider position
    int tempo_centre_off;   // BE16 centre reference (-1: mid travel, 0x8000)
    int touch_off;          // BE16 X then BE16 Y (-1: no touch screen); < 32 = pen up
    TouchCal cal;
    Lamps lamps;
    const uint8_t (*idle)[2]; int nidle;        // the idle frame to the panel: (byte, value) pairs
};
const Map &board_map();     // this build's board (hid_map_<board>.h)
const Map &cdj2000_map();
const Map &xdj1000mk2_map();

// The frame to the panel: its idle bytes, then `set_lamp` as the deck runs.
void idle_frame(const Map &m, uint8_t *frame, int len);
inline void set_lamp(uint8_t *frame, Lamp l, bool on)
{
    if (l.mask) frame[l.off] = static_cast<uint8_t>(on ? frame[l.off] | l.mask : frame[l.off] & ~l.mask);
}

// What a report turned into: a deck event (type None: a key with no deck
// event yet -- `ctl` names it, or raw_off/raw_mask if the map doesn't).
struct Out {
    deck::Event ev;
    Ctl ctl = Ctl::None;
    uint8_t raw_off = 0, raw_mask = 0;
};

class Controls {
public:
    explicit Controls(const Map &m = board_map()) : m_(m) {}
    // One report (`len` bytes) at time `now_ms`; up to `max` outputs.
    int feed(const uint8_t *r, int len, uint32_t now_ms, Out *out, int max);

    // Touch: a down must read this many reports in a row (its first reading
    // is the least settled), an up this many (a bounce isn't a second tap).
    static constexpr int kTouchDownReports = 2, kTouchUpReports = 3;
    // Tempo: the mean of the last kTempoN readings, sent when it moves by
    // kTempoStep or more (a slider at rest reads +-0.15 % of noise).
    static constexpr int kTempoN = 4;
    static constexpr float kTempoStep = 0.002f;

private:
    const Map &m_;
    bool primed_ = false;
    uint8_t last_[64] = {};
    // keys: debounced state, and when the raw bit last changed
    bool state_[64] = {}, latched_[64] = {};
    uint32_t since_[64] = {};
    // raw bits not in the map (reported as they are)
    // tempo
    float tempo_hist_[kTempoN] = {};
    int tempo_n_ = 0;
    float tempo_sent_ = -1.0f;
    // touch
    bool touch_down_ = false;
    int touch_run_ = 0;                 // reports in a row against the debounced state
    int touch_x_ = 0, touch_y_ = 0;
};

} // namespace hid
