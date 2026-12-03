// freedj on the CDJ-2000's main board (SH7763, SH-4A): the front panel
// (milestone 2), Pro DJ Link (3), the USB stick (4), audio through our DSP
// program (5), and the deck engine on them: freedj-esp's track stream
// (WAV, MP3), WSOLA and rekordbox grid under a CDJ transport (main/engine.cpp).
#include <stdint.h>
#include "scif.h"
#include "tmu.h"
#include "panel.h"
#include "coop.h"
#include "con.h"
#include "net_hw.h"
#include "prolink.h"
#include "usb.h"
#include "fat.h"
#include "rekordbox.h"
#include "dsp.h"
#include "engine.h"
#include "screen.h"
#include "board.h"
#if BOARD_XDJ1000MK2
#include "hidshell.h"
#endif
#include "pdb.h"
#include "nfsd.h"
#include <string.h>
#include <string>
#include <vector>

namespace {
void print_event(const cdj::PanelDecoder::Out &o)
{
    if (o.ev.type == deck::Type::None) { con_printf("panel: key 0x%02x/0x%02x %s\n", o.raw_off, o.raw_mask, o.ev.pressed ? "down" : "up"); return; }
    switch (o.ev.type) {
    case deck::Type::Jog: case deck::Type::Browse:
        con_printf("panel: %s %d\n", deck::typeName(o.ev.type), o.ev.delta); break;
    case deck::Type::TempoFader:
        con_printf("panel: tempo %d/1000\n", static_cast<int>(o.ev.position * 1000.0f)); break;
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
            const bool pdb = pdb::tracks("/usb/PIONEER/rekordbox/export.pdb", [&](uint32_t id, const char *anlz, const char *key) { ids.push_back(Id{anlz, id, key}); });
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
                [&](uint32_t id, uint32_t parent, int sort, bool folder, const char *name) { engine::add_playlist_node(id, parent, sort, folder, name); ++pn; },
                [&](uint32_t playlist, uint32_t track, int idx) { engine::add_playlist_entry(playlist, track, idx); ++pe; });
            if (pn) con_printf("usb: %d playlist node%s, %d entr%s\n", pn, pn == 1 ? "" : "s", pe, pe == 1 ? "y" : "ies");
            nfsd::begin();
        }
    }

    cdj::Frame lamps = cdj::idle_frame(), report;
    cdj::PanelDecoder decoder;
    cdj::PanelDecoder::Out ev[16];
    bool linked = false;
    uint32_t bad = 0, next = tmu_us();
    int64_t next_summary = tmu_us64() + 5000000;
    // The worst pass of each stage in the last 5 s (us): panel, engine,
    // screen, shell, the other tasks (coop_yield).
    uint32_t worst[5] = {}, t_stage = tmu_us();
    auto stage = [&](int i) { const uint32_t t = tmu_us(); if (t - t_stage > worst[i]) worst[i] = t - t_stage; t_stage = t; };
    for (;;) {
        t_stage = tmu_us();
        const engine::Lamps l = engine::lamps();
        cdj::set_lamp(lamps, cdj::kLampPlay, l.play);
        cdj::set_lamp(lamps, cdj::kLampCue, l.cue);
        cdj::set_lamp(lamps, cdj::kLampLoopIn, l.loop_in);
        cdj::set_lamp(lamps, cdj::kLampLoopOut, l.loop_out);
        cdj::set_lamp(lamps, cdj::kLampReloop, l.reloop);
        cdj::set_lamp(lamps, cdj::kLampMasterTempo, l.master_tempo);
        cdj::set_lamp(lamps, cdj::kLampTempoReset, l.tempo_reset);
        cdj::set_lamp(lamps, cdj::kLampQuantize, true);     // FreeDJ quantizes (Utility default)
        if (!cdj::panel_ready()) {
            // the panel is still busy with the last frame: come back next pass
        } else if (cdj::panel_exchange(lamps, report)) {
            if (!linked) { linked = true; con_printf("panel: link up\n"); }
            const int n = decoder.feed(report, ev, 16);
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
        stage(1);
        screen::service();
        stage(2);
#if BOARD_XDJ1000MK2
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
            con_printf("dsp: %u halves sent to the DAC, at %u ms\n", dsp::halves(), engine::position_ms());
            con_printf("loop: worst us panel %u engine %u screen %u shell %u tasks %u\n",
                       worst[0], worst[1], worst[2], worst[3], worst[4]);
            for (uint32_t &w : worst) w = 0;
        }
        next += 10000;                                  // a panel exchange every 10 ms
        t_stage = tmu_us();
        while (static_cast<int32_t>(tmu_us() - next) < 0) { coop_yield(); stage(4); }
    }
}
