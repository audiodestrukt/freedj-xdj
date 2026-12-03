// The shared control layer (main/hid.cpp), on the host: reports in, deck
// events out, for both boards' maps.
//
//   make test-hid        (g++ on the host; no emulator)
#include <stdio.h>
#include <string.h>
#include <vector>
#include "hid.h"
#include "hid_map_cdj2000.h"
#include "hid_map_xdj1000mk2.h"

using hid::Ctl;
using deck::Type;

static int fails;
static void check(const char *name, bool ok, const char *detail = "")
{
    printf("%s %s%s%s%s\n", ok ? "ok  " : "FAIL", name, *detail ? "  (" : "", detail, *detail ? ")" : "");
    if (!ok) fails++;
}

// A deck fed reports every 10 ms, as main.cpp does.
struct Rig {
    hid::Controls c;
    uint8_t r[32] = {};
    uint32_t t = 0;
    std::vector<hid::Out> got;
    explicit Rig(const hid::Map &m) : c(m) { r[4] = 0x80; r[6] = 0x80; step(); }
    void step(int n = 1)
    {
        for (int i = 0; i < n; i++) {
            hid::Out o[16];
            const int k = c.feed(r, sizeof r, t, o, 16);
            got.insert(got.end(), o, o + k);
            t += 10;
        }
    }
    void touch(int rx, int ry) { r[0x16] = rx >> 8; r[0x17] = rx; r[0x18] = ry >> 8; r[0x19] = ry; }
    int count(Type ty) const { int n = 0; for (auto &o : got) n += o.ev.type == ty; return n; }
    int count(Ctl c) const { int n = 0; for (auto &o : got) n += o.ctl == c; return n; }
};

int main()
{
    // --- XDJ-1000MK2
    {
        Rig x(hid::xdj1000mk2_map());
        check("XDJ: idle reports send nothing", x.got.empty());

        x.r[0x10] = 0x01; x.step();
        check("XDJ: PLAY (16.0) is play/pause down at once", x.got.size() == 1 && x.got[0].ev.type == Type::PlayPause && x.got[0].ev.pressed);
        x.r[0x10] = 0; x.step(); x.got.clear();

        // TEMPO RANGE through the ladder: MASTER TEMPO's code for 50 ms first.
        x.r[0x14] = 0x04; x.step(5);
        x.r[0x14] = 0x02; x.step(15);
        x.r[0x14] = 0; x.step(15);
        check("XDJ: a ladder glitch (MASTER TEMPO 50 ms) sends no key lock", x.count(Type::KeyLock) == 0);
        check("XDJ: TEMPO RANGE (20.1) settles to one press and one release", x.count(Type::TempoRange) == 2);
        x.got.clear();

        x.r[0x14] = 0x04; x.step(15); x.r[0x14] = 0; x.step(15);
        check("XDJ: MASTER TEMPO (20.2) held is key lock", x.count(Type::KeyLock) == 2 && x.got[0].ev.pressed);
        x.got.clear();

        x.r[0x10] = 0x80; x.step(3); x.r[0x10] = 0; x.step(3);
        x.r[0x10] = 0x80; x.step(3); x.r[0x10] = 0; x.step(3);
        check("XDJ: REV (16.7) toggles reverse on, then off",
              x.got.size() == 2 && x.got[0].ev.type == Type::Reverse && x.got[0].ev.pressed && !x.got[1].ev.pressed);
        x.got.clear();

        x.r[0x11] = 0x01; x.step(); x.r[0x11] = 0; x.step();
        check("XDJ: the browse knob's push (17.0) is load", x.count(Type::Load) == 2);
        x.r[0x13] = 0x04; x.step(12); x.r[0x13] = 0; x.step(12);
        check("XDJ: BACK (19.2) is back", x.count(Type::Back) == 2);
        x.got.clear();
        x.r[0x12] = 0x02; x.step(); x.r[0x12] = 0; x.step();
        check("XDJ: TRACK SEARCH > (18.1) is named, with no deck event yet",
              x.got.size() == 2 && x.got[0].ctl == Ctl::TrackNext && x.got[0].ev.type == Type::None);
        x.got.clear();

        // Touch.
        x.touch(500, 500); x.step(); x.touch(0, 0); x.step(5);
        check("XDJ touch: one report of pen-down is a glitch, not a tap", x.count(Type::Touch) == 0);
        x.touch(900, 600); x.step(); x.touch(500, 500); x.step();
        check("XDJ touch: down after two reports, at the second's place",
              x.count(Type::Touch) == 1 && x.got[0].ev.pressed && x.got[0].ev.delta == 794 - (790 * 500 - 23700) / 961);
        for (int i = 0; i < 20; i++) { x.touch(500 + (i % 3) * 4, 500 - (i % 2) * 5); x.step(); }
        check("XDJ touch: a finger wobbling while down sends nothing more", x.count(Type::Touch) == 1);
        x.touch(0, 0); x.step(2); x.touch(504, 500); x.step(3);
        check("XDJ touch: a two-report lift (a bounce) is not a release, nor a second tap", x.count(Type::Touch) == 1);
        x.touch(0, 0); x.step(3);
        check("XDJ touch: lifted after three reports up", x.count(Type::Touch) == 2 && !x.got.back().ev.pressed);
        x.got.clear();

        // Tempo at rest: +-0.15 % of noise in the low byte and a little of the high.
        const int noise[] = {0, 90, -60, 100, -100, 30, -90, 70, 0, -40};
        for (int i = 0; i < 200; i++) { const int v = 0x8000 + noise[i % 10]; x.r[4] = v >> 8; x.r[5] = v; x.step(); }
        check("XDJ tempo: a slider at rest is quiet (the 501/502 jitter)", x.count(Type::TempoFader) == 0);
        x.r[4] = 0x90; x.r[5] = 0; x.step(8);
        const float last = x.got.empty() ? 0 : x.got.back().ev.position;
        char d[32]; snprintf(d, sizeof d, "%d/1000", static_cast<int>(last * 1000));
        check("XDJ tempo: moved 1/16 of travel lands on 562/1000", x.count(Type::TempoFader) >= 1 && static_cast<int>(last * 1000) == 562, d);
    }
    // --- CDJ-2000
    {
        Rig c(hid::cdj2000_map());
        c.r[0x11] = 0x04; c.step(); c.r[0x11] = 0; c.step();
        check("CDJ-2000: BEAT SYNC (0x11/0x04) is sync", c.count(Type::Sync) == 2);
        c.r[0x14] = 0x01; c.step();
        check("CDJ-2000: BROWSE (0x14/0x01), unmapped, comes back raw",
              c.got.size() == 3 && c.got[2].raw_off == 0x14 && c.got[2].raw_mask == 0x01);
        c.got.clear();
        c.r[0x0F] = 0x02; c.step(); c.r[0x0F] = 0; c.step();
        check("CDJ-2000: DIRECTION lever: FWD then REV", c.count(Type::Reverse) == 2 && !c.got[0].ev.pressed && c.got[1].ev.pressed);
        c.got.clear();
        c.r[0x08] = 0; c.r[0x09] = 80; c.r[0x0E] = 3; c.step();
        check("CDJ-2000: jog +80 and select knob +3", c.count(Type::Jog) == 1 && c.count(Type::Browse) == 1);
        c.touch(500, 500); c.step(5);
        check("CDJ-2000: no touch screen", c.count(Type::Touch) == 0);
    }
    // --- lamps
    {
        uint8_t f[30];
        hid::idle_frame(hid::xdj1000mk2_map(), f, sizeof f);
        check("XDJ: idle frame keeps the panel out of standby (byte 11 = 0x10)", f[11] == 0x10 && f[1] == 0xD3);
        hid::set_lamp(f, hid::xdj1000mk2_map().lamps.loop_in, true);
        uint8_t g[30]; hid::idle_frame(hid::xdj1000mk2_map(), g, sizeof g);
        check("XDJ: a lamp the board hasn't (LOOP IN) changes nothing", !memcmp(f, g, sizeof f));
    }
    printf("\n%s\n", fails ? "FAILED" : "all passed");
    return fails ? 1 : 0;
}
