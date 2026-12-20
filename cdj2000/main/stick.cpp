// The USB stick, plugged in and pulled out while FreeDJ runs (stick.h).
//
// The port is polled from the main loop, one register read a pass:
//   absent    the port idle (no SOFs: usb::close, or as stock leaves an empty
//             port); a device plugged in pulls a data line up (J at full or
//             high speed, which every device starts at) -- once that has held
//             for 200 ms (USB 2.0 7.1.7.3 asks for 100), reset, enumerate,
//             mount, scan;
//   mounted   until the controller sees it go (DTCH), or reads start to
//             fail, and a TEST UNIT READY gets no answer -- or that heartbeat,
//             sent every 2 s, goes unanswered twice in a row: then eject;
//   failed    a device we can't use (not mass storage, no FAT, two tries):
//             left alone until the line has been empty for half a second,
//             so a stick that won't mount isn't reset over and over.
// Mounting and scanning block the loop (a second or so, more for a big
// stick), as they did at boot; nothing is playing then.
#include "stick.h"
#include "usb.h"
#include "fat.h"
#include "pdb.h"
#include "rekordbox.h"
#include "engine.h"
#include "dbserver.h"
#include "nfsd.h"
#include "con.h"
#include "tmu.h"
#include <dirent.h>
#include <string.h>
#include <strings.h>
#include <algorithm>
#include <string>
#include <vector>

namespace stick {
namespace {
enum class St { Absent, Mounted, Failed };
St st = St::Absent;
int64_t next_poll, line_since;                  // line_since: when the line last changed (0 = not seen)
int tries;                                      // failed tries since the line was last empty
bool services;                                  // nfsd and dbserver started (once: they keep their ports)
bool false_alarm_told;
int64_t next_beat;                              // the next heartbeat (TEST UNIT READY) of a mounted stick
int beat_misses;

constexpr int64_t kPoll = 50000, kSettle = 200000, kGone = 500000, kBeat = 2000000;
constexpr int kTries = 2;
constexpr int kMaxDepth = 8;                    // folders below the root
constexpr size_t kMaxPlain = 3000;              // other audio files listed (the browse list is in RAM)
constexpr int kPrinted = 50;                    // per-track console lines

std::string lower(const std::string &s)
{
    std::string o(s);
    for (char &c : o) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c + 32);
    return o;
}

bool audio_ext(const char *name)
{
    const char *dot = strrchr(name, '.');
    return dot && (!strcasecmp(dot, ".mp3") || !strcasecmp(dot, ".wav") || !strcasecmp(dot, ".flac"));   // what TrackStream opens
}

// Folders that hold no music of the user's: rekordbox's analysis (its
// tracks come from the scan before this), the OverCue stems, Windows' own.
bool skip_dir(const char *name, int depth)
{
    return depth == 0 && (!strcasecmp(name, "PIONEER") || !strcasecmp(name, "CDJMODS") ||
                          !strcasecmp(name, "System Volume Information") || !strcasecmp(name, "$RECYCLE.BIN"));
}

// Every MP3, WAV and FLAC under `dir`, by name within each folder. A folder is
// read whole and closed before going down: main/files.cpp has four
// directory slots, and a deep tree would run out of them.
void walk(const std::string &dir, int depth, std::vector<std::string> &out)
{
    struct E { std::string name; bool dir; };
    std::vector<E> es;
    DIR *d = opendir(dir.c_str());
    if (!d) return;
    while (struct dirent *e = readdir(d)) {
        if (e->d_name[0] == '.') continue;      // macOS's ._ shadows, .Trashes, .Spotlight-V100, ...
        es.push_back(E{e->d_name, e->d_type == DT_DIR});
    }
    closedir(d);
    std::sort(es.begin(), es.end(), [](const E &a, const E &b) { return strcasecmp(a.name.c_str(), b.name.c_str()) < 0; });
    for (const E &e : es) {
        if (out.size() >= kMaxPlain) return;
        const std::string p = dir + "/" + e.name;
        if (e.dir) {
            if (depth < kMaxDepth && !skip_dir(e.name.c_str(), depth)) walk(p, depth + 1, out);
        } else if (audio_ext(e.name.c_str())) {
            out.push_back(p);
        }
    }
}

// A track the export doesn't name, served to linked players all the same: by
// its file name, under an ID of ours above any of rekordbox's.
void serve_unnamed(const char *audio, const char *anlz, float bpm)
{
    static uint32_t next_id = 0x40000000u;          // never used twice: a peer may still hold the last stick's
    const char *slash = strrchr(audio, '/');
    const char *const path = audio + 4;             // past "/usb"
    dbserver::add_track(pdb::Track{next_id++, anlz[0] ? anlz + 4 : "", "", slash ? slash + 1 : audio, "", "", path, "", "",
                                   static_cast<uint32_t>(bpm * 100.0f + 0.5f), 0, 0});
}

// Mount the stick and hand its tracks to the deck, the dbserver and NFS.
bool scan()
{
    if (!fat::mount()) { con_printf("usb: no FAT file system on the stick (FAT12/16/32 only)\n"); return false; }
    const int64_t t0 = tmu_us64();
    // The export's IDs by analysis path: our status names the loaded
    // track by the ID a peer finds in the same export.pdb over NFS.
    struct Id { std::string anlz; uint32_t id; std::string key; };
    std::vector<Id> ids;
    std::vector<std::string> named;                 // the export's audio, lower case: served under its own IDs
    const bool pdb = pdb::tracks("/usb/PIONEER/rekordbox/export.pdb", [&](const pdb::Track &t) {
        ids.push_back(Id{t.anlz, t.id, t.key});
        named.push_back(lower(std::string("/usb") + t.path));
        dbserver::add_track(t);                     // what the dbserver serves of it
    });
    con_printf(pdb ? "usb: export.pdb, %d track%s\n" : "usb: no export.pdb\n", static_cast<int>(ids.size()), ids.size() == 1 ? "" : "s");
    std::sort(named.begin(), named.end());
    auto unnamed = [&](const char *audio) { return !std::binary_search(named.begin(), named.end(), lower(audio)); };
    int n = 0;
    std::vector<std::string> analysed;              // their audio, lower case, to leave out of the plain list
    rekordbox::scan("/usb", [&](const char *audio, const char *anlz, float bpm) {
        uint32_t id = 0;
        const char *key = "";
        const char *rel = anlz + 4;    // past "/usb"
        for (const auto &i : ids) if (!strcasecmp(i.anlz.c_str(), rel)) { id = i.id; key = i.key.c_str(); break; }
        con_printf("track %d: %s  (%.2f BPM; analysis %s; id %u%s%s)\n", ++n, audio, static_cast<double>(bpm), anlz, static_cast<unsigned>(id), key[0] ? "; key " : "", key);
        engine::add_track(audio, anlz, bpm, id, key);   // the first one is loaded
        if (!id && unnamed(audio)) serve_unnamed(audio, anlz, bpm);
        analysed.push_back(lower(audio));
        return true;
    });
    con_printf("usb: %d analysed track%s on the stick\n", n, n == 1 ? "" : "s");
    std::sort(analysed.begin(), analysed.end());
    std::vector<std::string> plain;
    walk("/usb", 0, plain);
    int m = 0;
    for (const std::string &p : plain) {
        if (std::binary_search(analysed.begin(), analysed.end(), lower(p))) continue;
        if (++m <= kPrinted) con_printf("track %d: %s  (no analysis)\n", n + m, p.c_str());
        engine::add_track(p.c_str(), "", 0.0f, 0, "");
        if (unnamed(p.c_str())) serve_unnamed(p.c_str(), "", 0.0f);
    }
    if (m > kPrinted) con_printf("track ...: %d more\n", m - kPrinted);
    con_printf("usb: %d other audio file%s (MP3, WAV, FLAC) on the stick%s\n", m, m == 1 ? "" : "s",
               plain.size() >= kMaxPlain ? ", the list is full" : "");
    // The playlist tree (folders + playlists) and their entries, for the touch browser.
    int pn = 0, pe = 0;
    pdb::playlists("/usb/PIONEER/rekordbox/export.pdb",
        [&](uint32_t id, uint32_t parent, int sort, bool folder, const char *name) { engine::add_playlist_node(id, parent, sort, folder, name); dbserver::add_playlist_node(id, parent, sort, folder, name); ++pn; },
        [&](uint32_t playlist, uint32_t track, int idx) { engine::add_playlist_entry(playlist, track, idx); dbserver::add_playlist_entry(playlist, track, idx); ++pe; });
    if (pn) con_printf("usb: %d playlist node%s, %d entr%s\n", pn, pn == 1 ? "" : "s", pe, pe == 1 ? "y" : "ies");
    con_printf("usb: scanned in %u ms\n", static_cast<unsigned>((tmu_us64() - t0) / 1000));
    if (!services) {
        services = true;
        nfsd::begin();
        dbserver::begin();
    }
    return true;
}

bool open_and_scan(uint32_t ms)
{
    if (usb::open_stick(ms) && scan()) return true;
    usb::close();
    fat::unmount();
    return false;
}

void now_mounted()
{
    st = St::Mounted;
    false_alarm_told = false;
    beat_misses = 0;
    next_beat = tmu_us64() + kBeat;
}

void eject()
{
    engine::eject();
    dbserver::clear();
    fat::unmount();
    usb::close();
    con_printf("usb: stick removed\n");
}
} // namespace

void begin()
{
    if (open_and_scan(3000)) { now_mounted(); return; }
    st = St::Absent;
    tries = usb::line_attached() ? 1 : 0;           // a device in that didn't come up: one more try
    con_printf("usb: waiting for a stick\n");
}

bool mounted() { return st == St::Mounted; }

void service()
{
    const int64_t now = tmu_us64();
    if (now < next_poll) return;
    next_poll = now + kPoll;
    switch (st) {
    case St::Absent:
        if (!usb::line_attached()) { line_since = 0; return; }
        if (!line_since) { line_since = now; con_printf("usb: a device on the port\n"); return; }
        if (now - line_since < kSettle) return;
        line_since = 0;
        if (open_and_scan(100)) { now_mounted(); return; }
        if (++tries >= kTries) {
            st = St::Failed;
            con_printf("usb: can't use this device: unplug it, check it is FAT32 (MBR) and try again\n");
        }
        return;
    case St::Mounted:
        if (usb::detached() || usb::read_failures() >= 2) {
            if (usb::responds()) {                  // still there: a glitch on the line, or a stick that fails reads
                if (!false_alarm_told) { false_alarm_told = true; con_printf("usb: the stick still answers; kept\n"); }
                return;
            }
        } else {
            // In case the line never shows the stick go (DTCH) and nothing is
            // reading (a paused track is all in memory): ask it every 2 s,
            // and only two misses in a row count, so one slow answer can't
            // take a playing track away.
            if (now < next_beat) return;
            next_beat = now + kBeat;
            if (usb::responds()) { beat_misses = 0; return; }
            if (++beat_misses < 2) return;
        }
        eject();
        st = St::Absent;
        tries = 0;
        line_since = 0;
        return;
    case St::Failed:
        if (usb::line_attached()) { line_since = 0; return; }
        if (!line_since) { line_since = now; return; }
        if (now - line_since < kGone) return;
        line_since = 0;
        tries = 0;
        st = St::Absent;
        con_printf("usb: port empty\n");
        return;
    }
}
} // namespace stick
