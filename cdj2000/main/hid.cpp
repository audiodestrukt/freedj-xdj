// The shared control layer (main/hid.h): a board's report, through its map,
// to debounced controls and deck events.
#include "hid.h"
#include "hid_map_cdj2000.h"
#include "hid_map_xdj1000mk2.h"

namespace hid {

const Map &board_map()
{
#if defined(BOARD_XDJ1000MK2) || defined(BOARD_XDJ700)
    return xdj1000mk2_map();   // XDJ-700: same SH7724 panel bus; its own map is a TODO for the real controls
#else
    return cdj2000_map();
#endif
}

const char *name(Ctl c)
{
    static const char *const n[] = {
        "none",
        "play", "cue", "loop in", "loop out", "reloop/exit", "beat loop", "loop 1/2", "loop x2",
        "hot cue A", "hot cue B", "hot cue C", "beat jump -", "beat jump +",
        "call <", "call >", "memory delete", "memory",
        "sync", "master", "slip", "reverse",
        "tempo range", "master tempo", "tempo reset",
        "browse push", "back", "menu", "browse",
        "track search <", "track search >", "search <<", "search >>",
        "vinyl", "quantize", "time mode", "tag track", "shortcut", "track filter",
    };
    static_assert(sizeof n / sizeof n[0] == static_cast<int>(Ctl::Count), "a name for every control");
    const int i = static_cast<int>(c);
    return i < static_cast<int>(Ctl::Count) ? n[i] : "?";
}

void idle_frame(const Map &m, uint8_t *frame, int len)
{
    for (int i = 0; i < len; i++) frame[i] = 0;
    for (int i = 0; i < m.nidle; i++) if (m.idle[i][0] < len) frame[m.idle[i][0]] = m.idle[i][1];
}

namespace {
using deck::Type;

// What each control does: one table for every board.
struct Bind { Ctl ctl; Type type; int16_t delta; float position; };
constexpr Bind kBind[] = {
    {Ctl::Play, Type::PlayPause, 0, 0},       {Ctl::Cue, Type::Cue, 0, 0},
    {Ctl::LoopIn, Type::LoopIn, 0, 0},        {Ctl::LoopOut, Type::LoopOut, 0, 0},
    {Ctl::Reloop, Type::ReloopExit, 0, 0},    {Ctl::BeatLoop4, Type::BeatLoop, 0, 4.0f},
    {Ctl::LoopHalve, Type::LoopHalve, 0, 0},  {Ctl::LoopDouble, Type::LoopDouble, 0, 0},
    {Ctl::HotCueA, Type::HotCue, 1, 0},       {Ctl::HotCueB, Type::HotCue, 2, 0},
    {Ctl::HotCueC, Type::HotCue, 3, 0},
    {Ctl::BeatJumpBack, Type::BeatJump, -4, 0}, {Ctl::BeatJumpFwd, Type::BeatJump, 4, 0},
    {Ctl::CallPrev, Type::CueCall, -1, 0},    {Ctl::CallNext, Type::CueCall, 1, 0},
    {Ctl::MemoryDelete, Type::MemoryDelete, 0, 0}, {Ctl::MemoryAdd, Type::MemoryAdd, 0, 0},
    {Ctl::Sync, Type::Sync, 0, 0},            {Ctl::Master, Type::Master, 0, 0},
    {Ctl::Slip, Type::Slip, 0, 0},            {Ctl::Reverse, Type::Reverse, 0, 0},
    {Ctl::TempoRange, Type::TempoRange, 0, 0}, {Ctl::MasterTempo, Type::KeyLock, 0, 0},
    {Ctl::TempoReset, Type::TempoReset, 0, 0},
    {Ctl::BrowsePush, Type::Load, 0, 0},      {Ctl::Back, Type::Back, 0, 0},
    {Ctl::Menu, Type::Menu, 0, 0},            {Ctl::Quantize, Type::Quantize, 0, 0},
    {Ctl::TagTrack, Type::TagTrack, 0, 0},
};

Out control(Ctl c, bool pressed)
{
    Out o;
    o.ctl = c;
    o.ev.pressed = pressed;
    for (const Bind &b : kBind)
        if (b.ctl == c) { o.ev.type = b.type; o.ev.delta = b.delta; o.ev.position = b.position; }
    return o;
}

inline int be16(const uint8_t *r, int o) { return r[o] << 8 | r[o + 1]; }
inline int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }
} // namespace

int Controls::feed(const uint8_t *r, int len, uint32_t now, Out *out, int max)
{
    int n = 0;
    auto push = [&](const Out &o) { if (n < max) out[n++] = o; };
    if (len > static_cast<int>(sizeof last_)) len = sizeof last_;
    if (!primed_) {                                     // the first report is where things are, not a change
        primed_ = true;
        for (int i = 0; i < len; i++) last_[i] = r[i];
        for (int k = 0; k < m_.nkeys && k < 64; k++) { state_[k] = r[m_.keys[k].off] & m_.keys[k].mask; since_[k] = now; }
        if (m_.tempo_off >= 0) tempo_sent_ = -1.0f;
    }

    // Keys: each changes once its bit has held the new value `settle_ms`.
    for (int k = 0; k < m_.nkeys && k < 64; k++) {
        const Key &key = m_.keys[k];
        const bool raw = r[key.off] & key.mask;
        const bool was = last_[key.off] & key.mask;
        if (raw != was) since_[k] = now;               // the bit moved: start its settle again
        if (raw == state_[k] || now - since_[k] < key.settle_ms) continue;
        state_[k] = raw;
        if (key.latch) {                                // a toggle key: a held state, flipped on press
            if (!raw) continue;
            latched_[k] = !latched_[k];
            push(control(key.ctl, latched_[k]));
        } else {
            push(control(key.ctl, raw));
        }
    }
    // Bits of the key bytes no map entry names: reported raw, as they move.
    for (int b = 0; b < m_.nkey_bytes; b++) {
        const uint8_t off = m_.key_bytes[b];
        uint8_t changed = static_cast<uint8_t>(r[off] ^ last_[off]);
        for (int k = 0; k < m_.nkeys; k++) if (m_.keys[k].off == off) changed = static_cast<uint8_t>(changed & ~m_.keys[k].mask);
        for (uint8_t m = 1; m; m = static_cast<uint8_t>(m << 1)) {
            if (!(changed & m)) continue;
            Out o; o.ev.pressed = r[off] & m; o.raw_off = off; o.raw_mask = m;
            push(o);
        }
    }

    // The DIRECTION lever: a level, not a key (set = FWD).
    if (m_.lever_off >= 0 && ((r[m_.lever_off] ^ last_[m_.lever_off]) & m_.lever_mask)) {
        Out o = control(Ctl::Reverse, !(r[m_.lever_off] & m_.lever_mask));
        push(o);
    }
    // Jog and browse knob: free-running counters, sent as their motion.
    if (const int16_t d = static_cast<int16_t>(be16(r, m_.jog_off) - be16(last_, m_.jog_off))) {
        Out o; o.ev.type = Type::Jog; o.ev.delta = d; push(o);
    }
    if (const int8_t d = static_cast<int8_t>(r[m_.browse_off] - last_[m_.browse_off])) {
        Out o; o.ctl = Ctl::Browse; o.ev.type = Type::Browse; o.ev.delta = d; push(o);
    }

    // Touch: clean taps. A down counts once it has read down for
    // kTouchDownReports reports in a row (at the latest of them: a resistive
    // panel's first reading is the least settled); it lifts once it has read
    // up for kTouchUpReports. A finger moving while down sends nothing, so a
    // wobble on a key is one press.
    if (m_.touch_off >= 0 && m_.touch_off + 4 <= len) {
        const int rx = be16(r, m_.touch_off), ry = be16(r, m_.touch_off + 2);
        const bool down = rx >= 32 && ry >= 32;
        const TouchCal &c = m_.cal;
        if (down) {
            touch_x_ = clampi((c.ax * rx + c.bx) / c.cx + c.dx, 0, c.w - 1);
            touch_y_ = clampi((c.ay * ry + c.by) / c.cy + c.dy, 0, c.h - 1);
        }
        touch_run_ = down != touch_down_ ? touch_run_ + 1 : 0;
        if (touch_run_ >= (touch_down_ ? kTouchUpReports : kTouchDownReports)) {
            touch_down_ = down;
            touch_run_ = 0;
            Out o; o.ev.type = Type::Touch; o.ev.pressed = down;
            o.ev.delta = static_cast<int16_t>(touch_x_); o.ev.position = static_cast<float>(touch_y_);
            push(o);
        }
    }

    // The tempo slider, 0..1 (0.5 at the centre): the mean of the last few
    // readings, sent when it has moved a step: quiet at rest, and within a
    // step (0.2 % of travel) of where the slider stopped.
    if (m_.tempo_off >= 0) {
        const int pos = be16(r, m_.tempo_off), centre = m_.tempo_centre_off >= 0 ? be16(r, m_.tempo_centre_off) : 0x8000;
        if (centre) {                                   // no centre reference yet, no tempo
            float t = 0.5f + static_cast<float>(pos - centre) / 65536.0f;
            t = t < 0.0f ? 0.0f : t > 1.0f ? 1.0f : t;
            if (tempo_sent_ < 0.0f) {                   // where it starts: not a move
                for (float &h : tempo_hist_) h = t;
                tempo_sent_ = t;
            } else {
                tempo_hist_[tempo_n_++ % kTempoN] = t;
                float mean = 0;
                for (float h : tempo_hist_) mean += h;
                mean /= kTempoN;
                if (mean - tempo_sent_ >= kTempoStep || tempo_sent_ - mean >= kTempoStep) {
                    tempo_sent_ = mean;
                    Out o; o.ev.type = Type::TempoFader; o.ev.position = mean; push(o);
                }
            }
        }
    }

    for (int i = 0; i < len; i++) last_[i] = r[i];
    return n;
}

} // namespace hid
