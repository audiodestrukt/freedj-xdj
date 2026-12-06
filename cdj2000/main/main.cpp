// freedj on the CDJ-2000's main board (SH7763, SH-4A): the front panel
// (milestone 2), Pro DJ Link (3), the USB stick (4), audio through our DSP
// program (5), and the deck engine on them: freedj-esp's track stream
// (WAV, MP3), WSOLA and rekordbox grid under a CDJ transport (main/engine.cpp).
#include <stdint.h>
#include "scif.h"
#include "tmu.h"
#include "panel.h"
#include "hid.h"
#include "coop.h"
#include "con.h"
#include "net_hw.h"
#include "prolink.h"
#include "usb.h"
#include "fat.h"
#include "rekordbox.h"
#include "dsp.h"
#include "meter.h"
namespace meter { int cpu_pct = -1, dsp_pct = -1; }
#include "engine.h"
#include "screen.h"
#include "board.h"
#if BOARD_SH7724
#include "hidshell.h"
#endif
#include "pdb.h"
#include "nfsd.h"
#include "dbserver.h"
#include "aes67.h"
#include <string.h>
#include <string>
#include <vector>

namespace {
void print_event(const hid::Out &o)
{
    if (o.ev.type == deck::Type::None) {
        if (o.ctl != hid::Ctl::None) con_printf("panel: %s %s (no deck event yet)\n", hid::name(o.ctl), o.ev.pressed ? "down" : "up");
        else con_printf("panel: key 0x%02x/0x%02x %s\n", o.raw_off, o.raw_mask, o.ev.pressed ? "down" : "up");
        return;
    }
    switch (o.ev.type) {
    case deck::Type::Jog: case deck::Type::Browse:
        con_printf("panel: %s %d\n", deck::typeName(o.ev.type), o.ev.delta); break;
    case deck::Type::TempoFader:
        con_printf("panel: tempo %d/1000\n", static_cast<int>(o.ev.position * 1000.0f)); break;
    case deck::Type::Touch:
        con_printf("panel: touch %s %d,%d\n", o.ev.pressed ? "down" : "up", o.ev.delta, static_cast<int>(o.ev.position)); break;
    default:
        con_printf("panel: %s %s%s\n", deck::typeName(o.ev.type), o.ev.pressed ? "down" : "up", o.ev.delta ? (o.ev.delta > 0 ? " +" : " -") : "");
    }
}
} // namespace

extern "C" int main()
{
    for (int ch = 0; ch < 2; ch++) {
        scif_init(ch);
        scif_puts(ch, "\nfreedj " BOARD_NAME ": main board up (SCIF");
        scif_putc(ch, static_cast<char>('0' + ch));
        scif_puts(ch, ")\n");
    }
    tmu_init();
    cdj::panel_init();
    // ⚠ A made-up, locally administered address until the deck's own is
    // read from its flash: 169.254.32.1 on the wire.
    // One per board, so both can share a segment: 169.254.32.1 / .16.1.
#if BOARD_CDJ2000
    static const uint8_t mac[6] = {0x02, 0xcd, 0x20, 0x00, 0x20, 0x01};
#elif defined(BOARD_XDJ700)
    static const uint8_t mac[6] = {0x02, 0xcd, 0x07, 0x00, 0x07, 0x01};
#else
    static const uint8_t mac[6] = {0x02, 0xcd, 0x10, 0x00, 0x10, 0x01};
#endif
    net_init(mac);
    prolink::begin(2, BOARD_NAME);
    con_printf(dsp::boot() ? "dsp: running\n" : "dsp: did not start\n");
    engine::begin();
    if (usb::open_stick(3000)) {
        if (!fat::mount()) {
            con_printf("usb: no FAT file system on the stick\n");
        } else {
            // The export's IDs by analysis path: our status names the loaded
            // track by the ID a peer finds in the same export.pdb over NFS.
            struct Id { std::string anlz; uint32_t id; std::string key; };
            std::vector<Id> ids;
            const bool pdb = pdb::tracks("/usb/PIONEER/rekordbox/export.pdb", [&](const pdb::Track &t) {
                ids.push_back(Id{t.anlz, t.id, t.key});
                dbserver::add_track(t);                     // what the dbserver serves of it
            });
            con_printf(pdb ? "usb: export.pdb, %d track%s\n" : "usb: no export.pdb\n", static_cast<int>(ids.size()), ids.size() == 1 ? "" : "s");
            int n = 0;
            rekordbox::scan("/usb", [&](const char *audio, const char *anlz, float bpm) {
                uint32_t id = 0;
                const char *key = "";
                const char *rel = anlz + 4;    // past "/usb"
                for (const auto &i : ids) if (!strcasecmp(i.anlz.c_str(), rel)) { id = i.id; key = i.key.c_str(); break; }
                con_printf("track %d: %s  (%.2f BPM; analysis %s; id %u%s%s)\n", ++n, audio, static_cast<double>(bpm), anlz, static_cast<unsigned>(id), key[0] ? "; key " : "", key);
                engine::add_track(audio, anlz, bpm, id, key);   // the first one is loaded
                return true;
            });
            con_printf("usb: %d analysed track%s on the stick\n", n, n == 1 ? "" : "s");
            // The playlist tree (folders + playlists) and their entries, for the touch browser.
            int pn = 0, pe = 0;
            pdb::playlists("/usb/PIONEER/rekordbox/export.pdb",
                [&](uint32_t id, uint32_t parent, int sort, bool folder, const char *name) { engine::add_playlist_node(id, parent, sort, folder, name); dbserver::add_playlist_node(id, parent, sort, folder, name); ++pn; },
                [&](uint32_t playlist, uint32_t track, int idx) { engine::add_playlist_entry(playlist, track, idx); dbserver::add_playlist_entry(playlist, track, idx); ++pe; });
            if (pn) con_printf("usb: %d playlist node%s, %d entr%s\n", pn, pn == 1 ? "" : "s", pe, pe == 1 ? "y" : "ies");
            nfsd::begin();
            dbserver::begin();
        }
    }

    const hid::Map &hmap = hid::board_map();
    cdj::Frame lamps, report;
    hid::idle_frame(hmap, lamps.b, cdj::kPayload);
    hid::Controls controls(hmap);
    hid::Out ev[16];
    bool linked = false;
    uint32_t bad = 0, next = tmu_us();
    int64_t next_summary = tmu_us64() + 5000000;
    // The worst pass of each stage in the last 5 s (us): panel, engine,
    // screen, shell, the other tasks (coop_yield).
    uint32_t worst[5] = {}, t_stage = tmu_us();
    uint32_t sum[6] = {};          // and in all (us): the same, and AES67 (part of the engine's)
    auto stage = [&](int i) { const uint32_t t = tmu_us(); if (t - t_stage > worst[i]) worst[i] = t - t_stage; sum[i] += t - t_stage; t_stage = t; };
    int64_t meter_at = tmu_us64() + 1000000, waited = 0;   // the load meters (main/meter.h)
    scif_buffer(1);                // the console no longer waits on the UART (scif.c)
    for (;;) {
        if (tmu_us64() >= meter_at) {
            const int64_t span = tmu_us64() - (meter_at - 1000000);
            meter::cpu_pct = static_cast<int>(100 - (waited * 100 / (span ? span : 1)));
            meter::dsp_pct = dsp::load_pct();
            meter_at = tmu_us64() + 1000000; waited = 0;
        }
        t_stage = tmu_us();
        const engine::Lamps l = engine::lamps();
        const hid::Lamps &lm = hmap.lamps;
        hid::set_lamp(lamps.b, lm.play, l.play);
        hid::set_lamp(lamps.b, lm.cue, l.cue);
        hid::set_lamp(lamps.b, lm.loop_in, l.loop_in);
        hid::set_lamp(lamps.b, lm.loop_out, l.loop_out);
        hid::set_lamp(lamps.b, lm.reloop, l.reloop);
        hid::set_lamp(lamps.b, lm.master_tempo, l.master_tempo);
        hid::set_lamp(lamps.b, lm.tempo_reset, l.tempo_reset);
        hid::set_lamp(lamps.b, lm.quantize, true);          // FreeDJ quantizes (Utility default)
        if (!cdj::panel_ready()) {
            // the panel is still busy with the last frame: come back next pass
        } else if (cdj::panel_exchange(lamps, report)) {
            if (!linked) { linked = true; con_printf("panel: link up\n"); }
            const int n = controls.feed(report.b, cdj::kPayload, static_cast<uint32_t>(tmu_us64() / 1000), ev, 16);
            for (int i = 0; i < n; i++) {
                print_event(ev[i]);
                const deck::Event &e = ev[i].ev;
                const bool was = engine::playing();
                engine::apply(e);
                if ((e.type == deck::Type::PlayPause || e.type == deck::Type::Cue) && engine::playing() != was)
                    con_printf("deck: %s at %u ms\n", engine::playing() ? "play" : "pause", engine::position_ms());
            }
        } else if (++bad == 1 || bad % 500 == 0) {
            con_printf("panel: no answer (%u so far)\n", bad);
        }
        stage(0);
        engine::service();
        { const uint32_t a0 = tmu_us(); aes67::service(); sum[5] += tmu_us() - a0; }
        stage(1);
        screen::service();
        stage(2);
#if BOARD_SH7724
        hidshell::service();
#endif
        stage(3);
        if (tmu_us64() >= next_summary) {
            next_summary += 5000000;
            char line[200];
            prolink::summary(line, sizeof line);
            con_printf("link: %s\n", line);
            engine::summary(line, sizeof line);
            con_printf("deck: %s\n", line);
            con_printf("dsp: %u halves sent to the DAC, at %u ms%s\n", dsp::halves(), engine::position_ms(), dsp::port_speed());
            {
                char sl[320];
                screen::summary(sl, sizeof sl);
                con_printf("screen: %s\n", sl);
            }
            usb::stats(line, sizeof line);
            con_printf("usb: %s\n", line);
            con_printf("loop: worst us panel %u engine %u screen %u shell %u tasks %u; cpu %d%% dsp %d%%\n",
                       worst[0], worst[1], worst[2], worst[3], worst[4], meter::cpu_pct, meter::dsp_pct);
            con_printf("loop: in all ms panel %u engine %u (aes67 %u) screen %u shell %u tasks %u\n", sum[0] / 1000, sum[1] / 1000,
                       sum[5] / 1000, sum[2] / 1000, sum[3] / 1000, sum[4] / 1000);
            for (uint32_t &w : worst) w = 0;
            for (uint32_t &w : sum) w = 0;
        }
        // A panel exchange every 10 ms. The other tasks (the network is
        // polled here too) run at least once every pass: when a pass runs
        // long (a screen redraw), the slot is already gone, and a loop that
        // only yields while early never yields at all -- the deck stopped
        // hearing the network. Fallen a whole slot behind, start again from
        // now rather than racing to catch up.
        next += 10000;
        if (static_cast<int32_t>(tmu_us() - next) > 10000) next = tmu_us();
        t_stage = tmu_us();
        const int64_t w0 = tmu_us64();
        do { coop_yield(); scif_service(); screen::flip_due(); stage(4); } while (static_cast<int32_t>(tmu_us() - next) < 0);
        waited += tmu_us64() - w0;
    }
}
