// The CDJ-2000's deck engine (see engine.h).  The transport follows the P4
// deck's apply() and renderers (p4/deck/main/main.cpp): CUE as on a CDJ
// (back to the cue and pause while playing; from pause set it, quantized,
// and preview while held), hot cues A-C, loops (in/out, reloop, 4-beat),
// memory cue call, the tempo slider with its ranges, TEMPO RESET, MASTER TEMPO
// (WSOLA), the jog (a bend while playing, a scratch while paused), the
// DIRECTION lever.  BEAT SYNC follows the Pro DJ Link tempo master (tempo +
// continuous phase), as the nexus-class decks and the XDJ-1000MK2 do; it runs
// off the rekordbox grid, so it needs no on-device analysis.
#include "engine.h"
#include "aes67.h"
#include "xdj_skin.h"
#include "stream.h"
#include "stemstream.h"
#include "wsola.h"
#include "rekordbox.h"
#include "prolink.h"
#include "net.h"
#include "dbserver.h"
#include "pdb.h"
#include "nfsc.h"
#include "dsp.h"
#include "../dsp/stems/shared.h"   // the DSP render engine's commands
namespace stems { struct BgRead; }
stems::BgRead *files_bg_read();   // main/files.cpp
#include "tmu.h"
#include "coop.h"
#include "con.h"
#include <math.h>
#include <string.h>
#include <algorithm>
#include <string>
#include <vector>

namespace engine {
namespace {
constexpr double kRate = 44100;                 // the DAC's
constexpr int kBlock = 256;                     // frames rendered at a time
constexpr float kRanges[] = {0.06f, 0.10f, 0.16f, 1.0f};
// The jog's counter: about 3240 counts a turn (the panel's measured scale:
// 72 counts a tick, 25 ticks in the 200 degrees a nominal 33 1/3 rpm turn
// takes a second).  ⚠ To check on a deck.
constexpr float kNudgePerCount = 0.0002f, kNudgeMax = 0.3f, kNudgeDecay = 0.97f;
constexpr double kScrubFramesPerCount = 24.5;   // a turn moves a record's 1.8 s
constexpr double kScratchChase = 4.0 * 256, kScratchMaxSpeed = 8.0;
constexpr int64_t kDecodeBudgetUs = 4000;       // per pass, after the DSP is fed
// The same while a stem is muted: longer where the SH-4 makes the stems in
// real time (the CDJ-2000); the XDJ's DSP makes its own, and a long pass
// here held the screen's next frame back a panel frame (a hitch).
#if BOARD_SH7724
constexpr int64_t kStemsBudgetUs = 4000;
#else
constexpr int64_t kStemsBudgetUs = 14000;
#endif
// BEAT SYNC phase correction: speed is nudged by -gain x (beat-phase error),
// so a half-beat error pulls at the clamp and shrinks to nothing as it aligns
// -- a continuous pull onto the master's beat, not a hard snap.
constexpr float kSyncPhaseGain = 0.2f, kSyncNudgeMax = 0.1f;
// Needle search: the XDJ overview band (dd_xdj1000mk2 ov_y0..ov_y1) across the
// 800 px screen. Touch there jumps the playhead. Touch is an XDJ-only input.
// Touch: the XDJ skin's rects (common/xdj_skin.h), shared with the drawing.
constexpr int kZoomLevels = 3;
const int kBrowseRowsMax = XDJ_LIST_ROWS;   // rows the browse list shows at once

struct Track { std::string audio, anlz, key; float bpm; uint32_t id; };   // id: rekordbox's (export.pdb), 0 = none; key: musical key
std::vector<Track> list;

// The rekordbox playlist tree (folders + playlists) and its entries.
struct PlNode { uint32_t id, parent; int sort; bool folder; std::string name; };
std::vector<PlNode> plTree;
struct PlEntry { uint32_t playlist, track; int idx; };
std::vector<PlEntry> plEntries;
// The rows of the browse view as it stands (rebuilt on each navigation).
// kind: 0 folder, 1 playlist, 2 track (ref = list index), 3 all-tracks,
// 4 a linked player's media (ref = its player number), 5 one of its tracks (ref = linkList index),
// 6 a note (nothing to open: "no linked media"), 7 the tag list's tag / remove
// the loaded track, 8 a tagged track (ref = tags index).
struct BrowseRow { std::string label, tag; int kind; uint32_t ref; };
// The tracks of the linked player being browsed (LINK), from its dbserver.
// From its dbserver, or (a player without one, as FreeDJ's ESP deck) its
// export.pdb over NFS: then `path` and `anlz` name the files on its media.
struct LinkTrack { uint8_t player; uint32_t ip, id; std::string title, key, path, anlz; };
std::vector<LinkTrack> linkList;
std::vector<BrowseRow> browseRows;

// The tag list (TAG LIST): tracks tagged with TAG TRACK, or with the list's
// first row (the XDJ-700 has no TAG TRACK key mapped yet), up to 100 as on
// the unit. A stick track is known by its path, a linked player's by player
// and ID. Kept in memory; the stick's tags go when the stick does.
struct Tag { uint8_t player; uint32_t id; std::string audio, label, key; LinkTrack link; };
std::vector<Tag> tags;
constexpr size_t kTagsMax = 100;
LinkTrack loadedLink;            // the loaded track's, when it came over the link (to tag it)

struct HotCue { bool set = false, loop = false; double start = 0, end = 0; };
struct Deck {
    bool loaded = false, playing = false, previewing = false, keylock = false, quantize = true;
    bool looping = false, loopInSet = false, reverse = false, scratching = false, tempoReset = false;
    bool sync = false;                          // BEAT SYNC: follow the Link tempo master
    bool slip = false;                          // SLIP: a shadow playhead runs on underneath
    double loopStart = 0, loopEnd = 0, loopIn = 0, loopBeats = 0, slipPos = 0;
    HotCue hot[8];
    std::vector<double> mem;                    // memory cues from the stick (frames), sorted
    float fader = 0.5f, tempo = 1.0f, nudge = 0.0f, syncNudge = 0.0f;
    int range = 1;
    double scratchTarget = 0, pos = 0, cue = 0;
    int selected = 0;
    bool browsing = false;
    bool browseTree = false;      // Tree view (folders/playlists) vs Tracks view
    uint32_t browseNode = 0;      // current folder (Tree) or playlist (Tracks); 0 = root/all
    uint8_t browseLink = 0;       // the linked player whose tracks are listed (LINK); 0 = our stick
    uint8_t browseSrc = 0;        // what the list browses: 0 everything (BROWSE), 1 our stick (USB key), 2 linked media (LINK key), 3 the tag list
    int browseTop = 0;             // first visible row of the browse list
    int waveZoom = 0;             // detailed-waveform zoom level (0 = default)
    bool menuOpen = false;        // the Utility (settings) overlay
    int menuSel = 0;              // selected setting row
    bool autoCue = true;          // cue at the first beat on load (Utility)
    bool timeElapsed = false;     // big readout shows elapsed, not remaining (Utility)
    bool jogBright = true;        // jog-ring brightness (Utility; display only)
    bool perform = false;         // PERFORM: the stem pads are up (XDJ-1000MK2), or the XDJ-700's PERFORM screen
    // The XDJ-700's PERFORM keys (manual pages 16, 19, 21-23).
    HotCue hotSaved[3];           // the stick's hot cues A-C, as loaded: CALL brings them back
    bool hotRec = false, hotCall = false;       // REC / CALL is on: what a hot cue pad does
    uint8_t hotNew = 0, callLeft = 0;           // bits A-C: recorded since REC came on; still to call
    int held = XDJ_NONE;          // the touch key the finger went down on, until it lifts
    // SLIP: what is played over the background (slipPos) now, and for how long.
    enum class Over : uint8_t { None, Hot, Reverse, Loop } over = Over::None;
    double overFrom = 0, overBeats = 0;         // slipPos where it began; its length in beats, 0 = until released
    bool phaseView = false;       // the PHASE METER where the beat count is (touch it, XDJ)
    bool stemOn[3] = {true, true, true};   // drums, vocal, harmonics playing (as the pads ask)
    bool stemHeard[3] = {true, true, true};   // ... as the mix has them: it follows stemOn once the stems that takes are made
    int64_t aloneSince = 0;                     // playing with no tempo master since (us); 0 = n/a
};
Deck d;
uint32_t generation;
TrackStream stream;
StemStream stems;                // the loaded track's OverCue stems, if its stick has them
int stemsWas = -1;               // stems.state() last reported
wsola::Wsola ws;
rekordbox::Grid grid;
double wsolaLag;
bool klSync = true;              // the DSP's key lock starts again from the playhead (a seek, a mode change)

double rate() { return stream.sampleRate() ? stream.sampleRate() : kRate; }
double beatOf(double frame) { return grid.beatAt(frame * 1000.0 / rate()); }
double frameOf(double beat) { return grid.msAt(beat) * rate() / 1000.0; }
double snap(double frame) { return d.quantize && !grid.empty() ? frameOf(floor(beatOf(frame) + 0.5)) : frame; }

void seek(double frame)
{
    if (frame < 0) frame = 0;
    d.pos = frame;
    stream.setPlayhead(static_cast<size_t>(frame));
    ws.reset(); klSync = true;
    dsp::flush();                                // heard at once, not after the ring
}

void setLoop(double start, double end, double beats)
{
    d.loopStart = start; d.loopEnd = end; d.loopBeats = beats; d.looping = end > start;
}

void tempoFromFader()
{
    d.tempo = d.tempoReset ? 1.0f : 1.0f + (d.fader - 0.5f) * 2.0f * kRanges[d.range];
}

// ---- the XDJ-700's PERFORM keys, and SLIP under them ----
constexpr bool kPerformKeys = XDJ_PERFORM_KEYS;
constexpr double kNoGridBpm = 130;               // a track without a grid, as the unit takes it
unsigned msOf(double frame) { return static_cast<unsigned>(frame > 0 ? frame * 1000.0 / rate() : 0); }
double beatsBetween(double a, double b) { return grid.empty() ? (b - a) / rate() * kNoGridBpm / 60.0 : beatOf(b) - beatOf(a); }

// Something is about to play over the background: that goes on from here,
// unless something over it plays already (slipPos is only kept in step while
// it does; a jump before this one left it behind).
void slipAnchor()
{
    if (d.slip && d.playing && !d.looping && !d.reverse && d.over == Deck::Over::None) d.slipPos = d.pos;
}
// The action ends where it stands, with no return to the background (PLAY,
// CUE or a jump took over).
void slipDrop()
{
    if (d.over == Deck::Over::Reverse) d.reverse = false;
    else if (d.over != Deck::Over::None) d.looping = false;
    d.over = Deck::Over::None;
}
// False: SLIP is off, or nothing plays: the key does its plain action.
bool slipBegin(Deck::Over what, double beats)
{
    if (!d.slip || !d.playing) return false;
    slipAnchor();
    slipDrop();                                  // one after another: the last one's REV or loop ends, the background runs on
    d.over = what; d.overFrom = d.slipPos; d.overBeats = beats;
    con_printf("deck: slip, the background goes on from %u ms\n", msOf(d.slipPos));
    return true;
}
void slipReturn()
{
    if (d.over == Deck::Over::None) return;
    slipDrop();
    d.looping = false;                           // a loop REV ran in, too: the background is past it
    seek(d.slipPos);
    con_printf("deck: slip release to %u ms\n", msOf(d.slipPos));
}
// Each pass: a hot cue's 4 beats, REV's 8, the track's start or end reached,
// or its end by the background.
void slipService()
{
    if (d.over == Deck::Over::None) return;
    if (!d.playing) { d.playing = true; slipReturn(); }      // (PLAY, CUE and the fader ended it themselves)
    else if (d.overBeats > 0 && (beatsBetween(d.overFrom, d.slipPos) >= d.overBeats ||
                                 d.slipPos >= static_cast<double>(stream.frames()))) slipReturn();
}

void hotSet(int i)                               // the loop playing, or where we are
{
    HotCue &h = d.hot[i];
    h.set = true; h.loop = d.looping;
    h.start = d.looping ? d.loopStart : snap(d.pos);
    h.end = d.looping ? d.loopEnd : 0;
    con_printf("deck: hot cue %c set at %u ms%s\n", 'A' + i, msOf(h.start), h.loop ? " (loop)" : "");
}
void hotPlay(int i)
{
    const HotCue &h = d.hot[i];
    seek(h.start);
    if (h.loop) setLoop(h.start, h.end, 0); else d.looping = false;
    d.playing = true; d.previewing = false; d.scratching = false;
}

void modesOff() { d.hotRec = d.hotCall = false; d.hotNew = d.callLeft = 0; }
void performClose()                              // the XDJ-700's, when a list takes the band
{
    if (!kPerformKeys || !d.perform) return;
    d.perform = false;
    modesOff();
    con_printf("deck: perform off\n");
}
// A track goes: its modes, a key still held and what played over the
// background go with it. The XDJ-700 also leaves SLIP (as the unit) and REV.
void performReset()
{
    modesOff();
    d.held = XDJ_NONE;
    slipDrop();
    d.loopStart = d.loopEnd = d.loopBeats = 0;       // RELOOP is not for the next track
    for (HotCue &h : d.hotSaved) h = HotCue{};
    if (kPerformKeys) d.slip = d.reverse = false;
}

void performHot(int i)
{
    const uint8_t bit = static_cast<uint8_t>(1 << i);
    if (d.hotRec) { hotSet(i); d.hotNew |= bit; return; }
    if (d.hotCall) {
        if (!(d.callLeft & bit)) return;
        d.hot[i] = d.hotSaved[i];
        d.callLeft &= static_cast<uint8_t>(~bit);
        con_printf("deck: hot cue %c called\n", 'A' + i);
        if (!d.callLeft) { d.hotCall = false; con_printf("deck: hot cue call off\n"); }
        return;
    }
    if (!d.hot[i].set) { con_printf("deck: hot cue %c is empty\n", 'A' + i); return; }
    const bool over = slipBegin(Deck::Over::Hot, 4);
    hotPlay(i);
    con_printf("deck: hot cue %c at %u ms%s\n", 'A' + i, msOf(d.hot[i].start), over ? " (slip)" : "");
}
void performRec()
{
    d.hotRec = !d.hotRec; d.hotCall = false; d.hotNew = d.callLeft = 0;
    con_printf("deck: hot cue rec %s\n", d.hotRec ? "on" : "off");
}
void performCall()
{
    uint8_t saved = 0;
    for (int i = 0; i < 3; i++) if (d.hotSaved[i].set) saved |= static_cast<uint8_t>(1 << i);
    const bool on = !d.hotCall && saved;
    d.hotRec = false; d.hotNew = 0;
    d.hotCall = on; d.callLeft = on ? saved : 0;
    con_printf("deck: hot cue call %s\n", on ? "on" : saved ? "off" : "off (none saved)");
}
void performRev()
{
    if (d.over == Deck::Over::Reverse) { slipReturn(); return; }
    const bool over = !d.reverse && slipBegin(Deck::Over::Reverse, 8);
    d.reverse = !d.reverse;
    ws.reset(); klSync = true;
    con_printf("deck: reverse %s at %u ms%s\n", d.reverse ? "on" : "off", msOf(d.pos), over ? " (slip)" : "");
}

uint32_t loaded_id;      // the loaded track's rekordbox ID, for Link
char loaded_key[12];     // the loaded track's musical key ("" if none)
int loaded_no;           // the loaded track's place in the list, 1-based
uint8_t loaded_from;     // the linked player the loaded track was read from (LINK), 0 = our stick

// Load a track: `audio` (on the stick, or /link/<player>/... over NFS),
// its analysis file (may be ""), its rekordbox ID (0: none, or a linked
// player's: no stems then) and key; `beats` / `preview`, when given, the
// grid and overview from a linked player's dbserver instead of the file.
// A load in progress. A linked player's file reads over the network and
// yields while it waits: the main loop must not service the stream it is
// opening, nor take another event, until it is done.
int loading;
bool linkStreaming;                               // the link worker is inside stream.service() (a link track's read-ahead)
struct Loading { Loading() { loading++; } ~Loading() { loading--; } };

bool loadPath(const std::string &audio, const std::string &anlz, uint32_t id, const std::string &key,
              const std::vector<rekordbox::Beat> *beats, const std::vector<uint8_t> *preview, int no, uint8_t from = 0)
{
    Loading busy;
    while (linkStreaming) coop_yield();          // the link worker is mid read-ahead in the stream we replace
    // A linked player's ID is that player's: no stems of ours go with it.
    struct { const std::string &audio, &anlz, &key; uint32_t id; } t{audio, anlz, key, from ? 0u : id};
    loaded_id = 0;
    loaded_from = 0;
    loaded_key[0] = 0;
    performReset();
    d.playing = d.previewing = d.looping = d.loopInSet = d.scratching = false;
    d.loaded = false;
    dsp::flush();
    stems.close();
    stemsWas = -1;
    for (bool &on : d.stemOn) on = true;
    for (bool &on : d.stemHeard) on = true;
    stream.setOffload(dsp::track_offload());     // the XDJ's DSP decodes it, if it runs our render engine
    if (!stream.open(t.audio.c_str())) return false;
    if (t.id) {                                  // OverCue-prepared stems on the stick (CDJMODS/)
        stems::Entry e;
        std::string err;
        if (stems::lookup("/usb", t.id, e, err)) {
#if BOARD_XDJ1000MK2
            stems::set_bg_read(files_bg_read());               // stem pages off the stick by DMA, in the background
#endif
            stems.setOffload(dsp::stem_offload());   // the XDJ's DSP decodes the pages, if it runs our program
            if (!stems.open("/usb", e, stream, err)) con_printf("stems: %s\n", err.c_str());
            else if (stems.offloaded()) con_printf("stems: decoded on the DSP\n");
        } else con_printf("stems: none for track %u (%s)\n", static_cast<unsigned>(t.id), err.empty() ? stems::note.c_str() : err.c_str());
    }
    grid = rekordbox::Grid{};
    rekordbox::readAnlz(t.anlz.c_str(), nullptr, &grid.beats, &grid.preview);
    if (beats) grid.beats = *beats;
    if (preview) grid.preview = *preview;
    grid.cues = rekordbox::readCues(t.anlz.c_str());
    grid.color = rekordbox::readColorWave(t.anlz.c_str());
    for (auto &h : d.hot) h = HotCue{};
    d.mem.clear();
    const double r = rate();
    for (const auto &c : grid.cues) {
        if (c.hot >= 1 && c.hot <= 8) {
            HotCue &h = d.hot[c.hot - 1];
            h.set = true; h.loop = c.loop; h.start = c.ms * r / 1000.0; h.end = c.loopMs * r / 1000.0;
        } else if (!c.hot) {
            d.mem.push_back(c.ms * r / 1000.0);
        }
    }
    for (int i = 0; i < 3; i++) d.hotSaved[i] = d.hot[i];
    // The cue: the first memory cue, else the first beat, as a CDJ loads.
    d.cue = !d.mem.empty() ? d.mem.front() : (!grid.empty() && d.autoCue) ? grid.beats.front().ms * r / 1000.0 : 0;
    seek(d.cue);
    d.loaded = true;
    loaded_id = id;                              // our stick's ID, or the linked player's (its status names that player)
    loaded_from = from;
    loaded_no = no;
    { int j = 0; for (; j < (int)sizeof loaded_key - 1 && t.key[j]; j++) loaded_key[j] = t.key[j]; loaded_key[j] = 0; }
    generation++;
    con_printf("deck: loaded %s (%.1f s, %u Hz, %u beats, %u cues; overview %u, colour %u columns)\n", stream.name(), static_cast<double>(stream.seconds()),
               static_cast<unsigned>(stream.sampleRate()), static_cast<unsigned>(grid.beats.size()),
               static_cast<unsigned>(grid.cues.size()), static_cast<unsigned>(grid.preview.size()), static_cast<unsigned>(grid.color.size()));
    return true;
}

bool load(int i)
{
    if (i < 0 || i >= static_cast<int>(list.size())) return false;
    const Track &t = list[i];
    return loadPath(t.audio, t.anlz, t.id, t.key, nullptr, nullptr, i + 1);
}

// A linked player's track (LINK): its path, grid and overview from the
// player's dbserver, the audio over NFS (as freedj-3000 loads one).
// A linked player's track starts once a few seconds are decoded ahead: the
// read-ahead runs at the player's pace (FreeDJ's ESP deck, ~2-3x real time),
// and playing from an empty buffer was silence and glitches for seconds.
void linkPrefill()
{
    const uint32_t t0 = tmu_us();
    linkStreaming = true;
    while (stream.ahead() < static_cast<size_t>(4 * rate()) && tmu_us() - t0 < 8000000u) {
        stream.service();                        // false also while a decode job is out on the DSP: keep at it
        coop_yield();
    }
    linkStreaming = false;
    con_printf("deck: LINK %.1f s ahead after %u ms\n", static_cast<double>(stream.ahead()) / rate(), static_cast<unsigned>((tmu_us() - t0) / 1000));
}

bool loadLink(int k)
{
    if (k < 0 || k >= static_cast<int>(linkList.size())) return false;
    Loading busy;
    const LinkTrack lt = linkList[k];
    const uint32_t t0 = tmu_us();
    if (!lt.path.empty()) {                          // from its export.pdb: the files themselves, over NFS
        const std::string at = "/link/" + std::to_string(lt.player);
        con_printf("deck: LINK player %u track %u: %s%s (export.pdb)\n", lt.player, static_cast<unsigned>(lt.id), at.c_str(), lt.path.c_str());
        if (!loadPath(at + lt.path, lt.anlz.empty() ? "" : at + lt.anlz, lt.id, lt.key, nullptr, nullptr, k + 1, lt.player)) {
            con_printf("deck: LINK load failed\n"); return false;
        }
        loadedLink = lt;
        linkPrefill();
        con_printf("deck: LINK loaded in %u ms\n", static_cast<unsigned>((tmu_us() - t0) / 1000));
        return true;
    }
    std::string path;
    if (!dbclient::path(lt.ip, lt.id, path)) { con_printf("deck: player %u has no path for track %u\n", lt.player, static_cast<unsigned>(lt.id)); return false; }
    std::vector<rekordbox::Beat> beats;
    std::vector<uint8_t> blob, preview;
    if (dbclient::beat_grid(lt.ip, lt.id, blob))          // 20-byte header, then 16 a beat: in-bar, 0, BPM x100 (LE), ms (LE)
        for (size_t at = 20; at + 16 <= blob.size(); at += 16) {
            const uint8_t *e = blob.data() + at;
            const uint16_t bpm = static_cast<uint16_t>(e[2] | e[3] << 8);
            if (!e[0] || !bpm) continue;
            beats.push_back(rekordbox::Beat{static_cast<uint32_t>(e[4] | e[5] << 8 | e[6] << 16 | static_cast<uint32_t>(e[7]) << 24), bpm, e[0]});
        }
    if (dbclient::preview(lt.ip, lt.id, blob) && blob.size() >= 2)   // (height, whiteness) pairs, as PWAV's bytes
        for (size_t at = 0; at + 1 < blob.size(); at += 2) preview.push_back(static_cast<uint8_t>((blob[at] & 0x1f) | (blob[at + 1] & 7) << 5));
    const std::string audio = "/link/" + std::to_string(lt.player) + path;
    con_printf("deck: LINK player %u track %u: %s (%u beats; asked in %u ms)\n", lt.player, static_cast<unsigned>(lt.id), audio.c_str(),
               static_cast<unsigned>(beats.size()), static_cast<unsigned>((tmu_us() - t0) / 1000));
    if (!loadPath(audio, "", lt.id, lt.key, &beats, &preview, k + 1, lt.player)) { con_printf("deck: LINK load failed\n"); return false; }
    loadedLink = lt;
    linkPrefill();
    con_printf("deck: LINK loaded in %u ms\n", static_cast<unsigned>((tmu_us() - t0) / 1000));
    return true;
}

// Every linked player, by number.
std::vector<prolink::Source> linkPlayers()
{
    prolink::Source all[8];
    std::vector<prolink::Source> v(all, all + prolink::sources(all, 8));
    std::sort(v.begin(), v.end(), [](const prolink::Source &a, const prolink::Source &b) { return a.player < b.player; });
    return v;
}
// What the LINK key's list is made from, to see it change.
std::string linkState()
{
    const uint32_t ip = net::ip();
    std::string s(reinterpret_cast<const char *>(&ip), 4);
    s += static_cast<char>(prolink::player());
    for (const prolink::Source &p : linkPlayers()) { s += static_cast<char>(p.player); s += p.usb ? '+' : '-'; s += p.name; }
    return s;
}
std::string linkSeen;            // as the list now shows it

// The linked players with media to browse.
int linkSources(prolink::Source *src, int max)
{
    prolink::Source all[8];
    int n = 0;
    const int k = prolink::sources(all, 8);
    for (int i = 0; i < k && n < max; i++) if (all[i].usb) src[n++] = all[i];
    std::sort(src, src + n, [](const prolink::Source &a, const prolink::Source &b) { return a.player < b.player; });   // a steady order
    return n;
}

// The track as it plays, formed here before varispeed or keylock read it:
// a * original + sum(c[s] * stem[s]), so that the deck never makes more
// than one stem (it can't make three in real time):
//   none muted: the original (a 1, no stems)
//   one muted:  the original less it (c = -gain for that stem)
//   two muted:  the one left (a 0, c = gain for it)
//   all muted:  silence (a 0, no stems)
// `gain` is the stems' level against our decode (OverCue's loudness
// policy puts them lower). a and c move over one block, from where the
// last block left them (*0) to the targets (*1); `t` is how far into the
// block the frames are. A stem not made yet: the original plays.
double a0 = 1, a1 = 1, c0[3], c1[3];
uint8_t mixMask;                 // the stems this block's mix takes
uint32_t stemHits, stemMisses;   // reads the stems served / missed (the original played), for the console
int64_t stemUs, stemMaxUs;
int64_t renderUs, mp3Us;       // the real-time render (speed, key lock, mix, to the DSP) and the MP3 decode, since the last summary       // time spent in stems.service since the last summary line
size_t stemMade;                 // stem frames made since then

// The stems a mix takes: the one muted, or (two muted) the one left.
uint8_t stemsFor(const bool on[3])
{
    const int off = !on[0] + !on[1] + !on[2];
    uint8_t m = 0;
    for (int s = 0; s < 3; s++) if (off == 1 ? !on[s] : off == 2 ? on[s] : false) m |= static_cast<uint8_t>(1 << s);
    return m;
}

// A pad changes the mix only once the stems the new mix takes are made a
// little past the playhead: until then the mix heard stays as it was (a
// late change, never a blip of the full track). Both sets are made
// meanwhile.
void rampTargets()
{
    a0 = a1;
    for (int s = 0; s < 3; s++) { c0[s] = c1[s]; c1[s] = 0; }
    a1 = 1;
    const bool ready = stems.state() == StemStream::kReady;
    if (!ready) for (bool &on : d.stemHeard) on = true;
    else if (memcmp(d.stemHeard, d.stemOn, sizeof d.stemOn)) {
        const uint8_t want = stemsFor(d.stemOn);
        const size_t ph = static_cast<size_t>(d.pos);
        if (!want || stems.has(want, ph, static_cast<size_t>(rate() / 10))) memcpy(d.stemHeard, d.stemOn, sizeof d.stemOn);
    }
    if (ready) {
        const double k = stems.gain();
        const int off = !d.stemHeard[0] + !d.stemHeard[1] + !d.stemHeard[2];
        if (off == 1) { for (int s = 0; s < 3; s++) if (!d.stemHeard[s]) c1[s] = -k; }
        else if (off >= 2) { a1 = 0; for (int s = 0; s < 3; s++) if (d.stemHeard[s]) c1[s] = k; }
    }
    uint8_t mix = 0;
    for (int s = 0; s < 3; s++) if (c0[s] != 0 || c1[s] != 0) mix |= static_cast<uint8_t>(1 << s);
    mixMask = mix;
    // Decoded on the DSP, all three are made all the time: any mute is there
    // at once. Here, only those the mix takes (we can make one in real time).
    stems.setActive(!ready ? 0 : stems.offloaded() ? 7 : static_cast<uint8_t>(mix | stemsFor(d.stemOn)));
}

bool fetch(size_t frame, int16_t *lr, size_t n, double t)
{
    if (!stream.get(frame, lr, n)) return false;
    const uint8_t need = mixMask;
    if (!need && a0 == 1 && a1 == 1) return true;
    if (t > 1) t = 1;
    const double a = a0 + (a1 - a0) * t;
    double c[3];
    for (int s = 0; s < 3; s++) c[s] = c0[s] + (c1[s] - c0[s]) * t;
    constexpr size_t kMax = 1600;
    static int16_t st[6 * kMax];
    if (need) {
        if (n > kMax || !stems.get(frame, st, n, need)) { stemMisses++; return true; }   // (a seek ahead of them) the original
        stemHits++;
    } else {
        for (size_t i = 0; i < 6 * n && i < 6 * kMax; i++) st[i] = 0;
    }
    for (size_t i = 0; i < n; i++) for (int ch = 0; ch < 2; ch++) {
        const int16_t *p = st + 6 * i + ch;
        const double v = a * lr[2 * i + ch] + c[0] * p[0] + c[1] * p[2] + c[2] * p[4];
        lr[2 * i + ch] = static_cast<int16_t>(v > 32767.0 ? 32767.0 : v < -32768.0 ? -32768.0 : v);
    }
    return true;
}

// ---- the audio engine on the DSP (dsp::render_engine(); docs/xdj-dsp-engine.md)
// The DSP decodes the track (TrackOffload) and the stems into rings of its
// own and renders each block from them; we send a command per block and
// move the playhead by the same arithmetic as the render functions below,
// without the samples.
float speed();
uint32_t dspHits0, dspMisses0;                     // the DSP's stem counts at the last summary

bool held(int32_t a, int32_t b)                    // the track's ring holds [a, b) (clamped to the track)
{
    const int32_t total = static_cast<int32_t>(stream.frames());
    if (a < 0) a = 0;
    if (b > total) b = total;
    return static_cast<size_t>(a) >= stream.windowStart() && static_cast<size_t>(b) <= stream.windowEnd();   // decoded there (TrackOffload)
}

// The next block's command, the playhead moved past it. False: nothing to
// render (paused, or the track not in the DSP's ring yet).
__attribute__((noinline)) bool commandBlock(dspx_cmd &c)   // (inlined into service(), GCC left the FPU in double mode for an fldi1: an illegal instruction)
{
    c = dspx_cmd{};
    c.a0 = static_cast<float>(a0); c.a1 = static_cast<float>(a1);
    for (int s = 0; s < 3; s++) { c.c0[s] = static_cast<float>(c0[s]); c.c1[s] = static_cast<float>(c1[s]); }
    c.mask = mixMask;
    if (d.looping) { c.flags |= DSPX_C_LOOP; c.loop_start = d.loopStart; c.loop_end = d.loopEnd; }
    if (d.reverse) c.flags |= DSPX_C_REVERSE;
    c.pos = d.pos;
    const double total = static_cast<double>(stream.frames());
    if (d.playing && d.keylock && !d.reverse) {
        const double step = rate() / kRate, sp = speed();
        const int32_t p = static_cast<int32_t>(d.pos);
        if (!held(p, p + static_cast<int32_t>(kBlock * sp * step) + 8192)) return false;
        c.mode = DSPX_M_KEYLOCK; c.step = step; c.speed = static_cast<float>(sp);
        if (klSync) { c.flags |= DSPX_C_KLSYNC; klSync = false; }
        d.pos += kBlock * sp * step;
        if (d.looping && d.pos >= d.loopEnd) d.pos -= d.loopEnd - d.loopStart;
        if (d.pos + 1 >= total) d.playing = false;
        return true;
    }
    klSync = true;                                 // key lock, when it comes, starts from here
    if (d.playing) {
        const double step = (d.reverse ? -1 : 1) * speed() * rate() / kRate;
        const int32_t p = static_cast<int32_t>(d.pos), span = static_cast<int32_t>(kBlock * fabs(step)) + 2;
        if (!(d.reverse ? held(p - span, p + 2) : held(p, p + span))) return false;
        c.mode = DSPX_M_PITCH; c.step = step;
        for (int i = 0; i < kBlock; i++) {         // renderPitched's playhead
            if (d.pos < 0) { d.pos = 0; d.playing = false; break; }
            if (static_cast<size_t>(d.pos) + 1 >= stream.frames()) { d.playing = false; break; }
            d.pos += step;
            if (d.looping && !d.reverse && d.pos >= d.loopEnd) d.pos -= d.loopEnd - d.loopStart;
            else if (d.looping && d.reverse && d.pos < d.loopStart) d.pos += d.loopEnd - d.loopStart;
        }
        return true;
    }
    if (d.scratching) {
        const double lo = std::min(d.pos, d.scratchTarget), hi = std::max(d.pos, d.scratchTarget);
        if (!held(static_cast<int32_t>(lo) - 2, static_cast<int32_t>(hi) + 2)) return false;
        c.mode = DSPX_M_SCRATCH; c.target = d.scratchTarget;
        c.chase = static_cast<float>(kScratchChase); c.max_speed = static_cast<float>(kScratchMaxSpeed);
        bool moving = false;
        for (int i = 0; i < kBlock; i++) {         // renderScratch's playhead
            double step = (d.scratchTarget - d.pos) / kScratchChase;
            if (step > kScratchMaxSpeed) step = kScratchMaxSpeed;
            if (step < -kScratchMaxSpeed) step = -kScratchMaxSpeed;
            if (fabs(d.scratchTarget - d.pos) < 0.5) step = 0;
            if (step != 0) moving = true;
            if (step == 0) continue;
            d.pos += step;
            if (d.pos < 0) d.pos = 0;
        }
        if (!moving) { d.scratching = false; return false; }
        return true;
    }
    return false;
}

// Varispeed: linear interpolation at a fractional step; pitch follows speed.
bool renderPitched(float speed, int16_t *out)
{
    const double step = (d.reverse ? -1 : 1) * speed * rate() / kRate;
    for (int i = 0; i < kBlock; i++) {
        if (d.pos < 0) { d.pos = 0; memset(out + 2 * i, 0, (kBlock - i) * 4); d.playing = false; return true; }
        const size_t i0 = static_cast<size_t>(d.pos);
        if (i0 + 1 >= stream.frames()) { memset(out + 2 * i, 0, (kBlock - i) * 4); d.playing = false; return true; }
        int16_t two[4];
        if (!fetch(i0, two, 2, static_cast<double>(i) / kBlock)) return false;
        const float fr = static_cast<float>(d.pos - i0);
        out[2 * i] = static_cast<int16_t>(two[0] + fr * (two[2] - two[0]));
        out[2 * i + 1] = static_cast<int16_t>(two[1] + fr * (two[3] - two[1]));
        d.pos += step;
        if (d.looping && !d.reverse && d.pos >= d.loopEnd) d.pos -= d.loopEnd - d.loopStart;
        else if (d.looping && d.reverse && d.pos < d.loopStart) d.pos += d.loopEnd - d.loopStart;
    }
    return true;
}

// Scratch (paused jog): the playhead chases the jog's target.
bool renderScratch(int16_t *out)
{
    static int16_t holdL, holdR;
    bool moving = false;
    for (int i = 0; i < kBlock; i++) {
        double step = (d.scratchTarget - d.pos) / kScratchChase;
        if (step > kScratchMaxSpeed) step = kScratchMaxSpeed;
        if (step < -kScratchMaxSpeed) step = -kScratchMaxSpeed;
        if (fabs(d.scratchTarget - d.pos) < 0.5) step = 0;
        if (step != 0) moving = true;
        const size_t i0 = static_cast<size_t>(d.pos);
        int16_t two[4];
        if (step == 0 || !fetch(i0, two, 2, static_cast<double>(i) / kBlock)) { out[2 * i] = holdL; out[2 * i + 1] = holdR; continue; }
        const float fr = static_cast<float>(d.pos - i0);
        out[2 * i] = holdL = static_cast<int16_t>(two[0] + fr * (two[2] - two[0]));
        out[2 * i + 1] = holdR = static_cast<int16_t>(two[1] + fr * (two[3] - two[1]));
        d.pos += step;
        if (d.pos < 0) d.pos = 0;
    }
    return moving;
}

// MASTER TEMPO: the file resampled to 44.1 kHz, then WSOLA to `speed`.
bool renderKeylock(float speed, int16_t *out)
{
    constexpr int kFeed = 512;
    static int16_t feed[kFeed * 2];
    static int16_t raw[(kFeed * 3 + 4) * 2];
    const double step = rate() / kRate;
    ws.setSpeed(speed);
    int got = 0;
    while (got < kBlock) {
        got += ws.pullFrames(out + 2 * got, kBlock - got);
        if (got >= kBlock) break;
        if (d.looping && d.pos >= d.loopEnd) d.pos -= d.loopEnd - d.loopStart;
        const size_t base = static_cast<size_t>(d.pos), total = stream.frames();
        if (base + 1 >= total) { memset(out + 2 * got, 0, (kBlock - got) * 4); d.playing = false; return true; }
        int n = ws.inputCapacity();
        if (n > kFeed) n = kFeed;
        const double frac = d.pos - base;
        const int fit = static_cast<int>((total - 1 - base - frac) / step);
        if (n > fit) n = fit;
        if (d.looping) { const int toEnd = static_cast<int>((d.loopEnd - d.pos) / step) + 1; if (n > toEnd) n = toEnd; }
        if (n <= 0) { memset(out + 2 * got, 0, (kBlock - got) * 4); d.playing = false; return true; }
        const size_t span = static_cast<size_t>(frac + (n - 1) * step) + 2;
        if (!fetch(base, raw, span, static_cast<double>(got) / kBlock)) return false;
        for (int i = 0; i < n; i++) {
            const double x = frac + i * step;
            const size_t j = static_cast<size_t>(x);
            const float f = static_cast<float>(x - j);
            const int16_t *a0 = raw + 2 * j;
            feed[2 * i] = static_cast<int16_t>(a0[0] + f * (a0[2] - a0[0]));
            feed[2 * i + 1] = static_cast<int16_t>(a0[1] + f * (a0[3] - a0[1]));
        }
        d.pos += ws.pushFrames(feed, n) * step;
    }
    return true;
}

float speed() { const float s = d.tempo + d.nudge + d.syncNudge; return s < 0.05f ? 0.05f : s; }

// Where the listener is, in track ms: the playhead less what is queued for
// the DAC (the ring and the DSP's ping-pong buffer), and WSOLA's lag.
double heardMs()
{
    const float sp = speed();
    double lag = (dsp::queued() + 32) * sp;
    if (d.keylock) lag += wsolaLag;
    return (d.pos - lag * rate() / kRate) * 1000.0 / rate();
}

// BEAT SYNC: match the tempo master's effective BPM and pull our beats onto
// its phase.  Recomputed every service pass while synced; off when
// there is no master, or when we are the master.  Uses the heard position so
// our audible beats line up with the master's (its beatUs is esp_timer =
// tmu_us64, the same clock our beat packets use).
void syncUpdate()
{
    d.syncNudge = 0.0f;
    if (!d.sync || !d.loaded || grid.empty()) return;
    prolink::Master m;
    if (!prolink::master(m) || !m.present || m.bpm <= 0) return;
    const double ms = heardMs();
    const double ourBpm = grid.bpmAt(ms);
    if (ourBpm <= 0) return;
    // Tempo: play our grid at the master's effective BPM (the fader is inert
    // while synced), also while either of us is paused, so the BPM shows it
    // and PLAY starts at it.  Clamp to a sane varispeed range.
    double target = m.bpm / ourBpm;
    if (target < 0.5) target = 0.5;
    if (target > 2.0) target = 2.0;
    d.tempo = static_cast<float>(target);
    if (!d.playing || d.reverse || !m.beating) return;
    // Phase: fraction of a beat we are into ours vs the master into its beat,
    // both at the same instant; nudge speed to drive the error to zero.
    const double periodUs = 60e6 / m.bpm;
    const double mx = static_cast<double>(tmu_us64() - m.beatUs) / periodUs;
    const double masterPhase = mx - floor(mx);   // fraction into the master's beat, [0, 1)
    const double ourBeat = grid.beatAt(ms);
    double err = (ourBeat - floor(ourBeat)) - masterPhase;
    err -= floor(err + 0.5);                    // wrap to [-0.5, 0.5)
    float n = static_cast<float>(-kSyncPhaseGain * err);
    if (n > kSyncNudgeMax) n = kSyncNudgeMax;
    if (n < -kSyncNudgeMax) n = -kSyncNudgeMax;
    d.syncNudge = n;
}

void publish()
{
    prolink::Ours o;
    o.loaded = d.loaded;
    o.playing = d.playing;
    o.sync = d.sync;
    o.pitch = d.tempo;
    o.trackId = d.loaded ? loaded_id : 0;
    o.trackPlayer = d.loaded ? loaded_from : 0;
    o.trackSlot = 3;                             // USB: ours, or the linked player's
    o.usbMedia = !list.empty();                  // our stick's tracks, which dbserver and nfsd serve
    if (d.loaded && !grid.empty()) {
        const double ms = heardMs(), b = grid.beatAt(ms);
        o.trackBpm = grid.bpmAt(ms);
        if (b >= 0) { o.beat = static_cast<uint32_t>(b) + 1; o.beatInBar = static_cast<uint8_t>(grid.inBarAt(static_cast<long>(b))); }
        if (d.playing && !d.reverse) {
            const double next = floor(b) + 1, inMs = (grid.msAt(next) - ms) / speed();
            o.nextBeatUs = tmu_us64() + static_cast<int64_t>(inMs * 1000);
            o.nextBeat = next >= 0 ? static_cast<uint32_t>(next) + 1 : 0;
            o.nextBeatInBar = static_cast<uint8_t>(grid.inBarAt(static_cast<long>(next)));
        }
    }
    prolink::publish(o);
}
// ---- the touch browser's navigable view over the track list + playlists ----
int trackIndexById(uint32_t id)
{
    if (!id) return -1;
    for (int i = 0; i < static_cast<int>(list.size()); i++) if (list[i].id == id) return i;
    return -1;
}
const char *baseOf(const std::string &a)
{
    const size_t s = a.rfind('/');
    return a.c_str() + (s == std::string::npos ? 0 : s + 1);
}
uint32_t plParent(uint32_t id)
{
    for (const auto &nd : plTree) if (nd.id == id) return nd.parent;
    return 0;
}
// ---- Link work, off the main loop ----------------------------------------
// A linked player's track list, a load from it and its stream's read-ahead
// all wait on the network (its dbserver, NFS: hundreds of ms a read from
// FreeDJ's ESP deck). They run on this task; it yields while it waits, so
// the main loop (screen, panel, touch, audio commands) never does.
enum class LinkJob { None, List, Load };
volatile LinkJob linkJob = LinkJob::None;
uint8_t linkJobPlayer;
int linkJobRow;
void browseRebuild();
void linkPrint();

void linkList_fetch(uint8_t player)
{
    prolink::Source src[8];
    const int n = linkSources(src, 8);
    uint32_t ip = 0;
    for (int i = 0; i < n; i++) if (src[i].player == player) ip = src[i].ip;
    if (!ip) { con_printf("deck: LINK player %u gone\n", player); return; }
    const uint32_t t0 = tmu_us();
    std::vector<LinkTrack> got;
    std::vector<dbclient::Item> items;
    const char *how = "dbserver";
    if (dbclient::tracks(ip, items)) {
        for (const auto &it : items) got.push_back({player, ip, it.id, it.label, it.key, "", ""});
    } else {                                      // no dbserver: its export.pdb over NFS, as freedj-3000 falls back
        const std::string pdbPath = "/link/" + std::to_string(player) + "/PIONEER/rekordbox/export.pdb";
        const bool ok = pdb::tracks(pdbPath.c_str(), [&](const pdb::Track &t) {
            if (!t.path || !*t.path) return;
            const char *title = t.title && *t.title ? t.title : t.path;
            got.push_back({player, ip, t.id, title, t.key ? t.key : "", t.path, t.anlz ? t.anlz : ""});
        });
        if (!ok) got.clear();
        std::sort(got.begin(), got.end(), [](const LinkTrack &a, const LinkTrack &b) { return strcasecmp(a.title.c_str(), b.title.c_str()) < 0; });
        how = "export.pdb over NFS";
    }
    // Shown only if the list is still waiting on it (not closed or moved on).
    const bool waiting = d.browsing && !d.browseLink && browseRows.size() == 1 && browseRows[0].label == "Loading...";
    if (got.empty()) {
        con_printf("deck: LINK player %u: no track list\n", player);
        if (waiting) { browseRows.assign(1, BrowseRow{"No track list", "", 6, 0}); d.selected = 0; }
        return;
    }
    linkList.swap(got);
    con_printf("deck: browse LINK player %u, %d tracks by %s (%u ms)\n", player, static_cast<int>(linkList.size()), how,
               static_cast<unsigned>((tmu_us() - t0) / 1000));
    if (waiting) { d.browseLink = player; d.selected = 0; browseRebuild(); linkPrint(); }
}

void linkWorker(void *)
{
    for (;;) {
        const LinkJob job = linkJob;
        if (job == LinkJob::List) { linkList_fetch(linkJobPlayer); if (linkJob == job) linkJob = LinkJob::None; }
        else if (job == LinkJob::Load) { const int k = linkJobRow; linkJob = LinkJob::None; loadLink(k); }
        else if (!loading && d.loaded && loaded_from) {   // the link track's read-ahead
            linkStreaming = true;
            stream.service();
            linkStreaming = false;
            static uint32_t lastT, lastB, lastR;
            const uint32_t now = tmu_us();
            if (now - lastT > 5000000u) {                // how the link keeps up
                uint32_t b, r;
                nfsc::stats(b, r);
                int w, rtt;
                nfsc::window_info(w, rtt);
                if (lastT && b != lastB)
                    con_printf("link: %u KB/s, %u resent, window %d, rtt %d ms, %.1f s ahead\n", static_cast<unsigned>((b - lastB) / ((now - lastT) / 1000)),
                               static_cast<unsigned>(r - lastR), w, rtt / 1000, static_cast<double>(stream.ahead()) / rate());
                lastT = now; lastB = b; lastR = r;
            }
        }
        coop_yield();
    }
}

void linkPost(LinkJob job, uint8_t player, int row)
{
    static bool spawned;
    if (!spawned) { coop_spawn(linkWorker, nullptr, 32768, "link"); spawned = true; }
    linkJobPlayer = player; linkJobRow = row; linkJob = job;
}

int tagFind(const Tag &t)
{
    for (int i = 0; i < static_cast<int>(tags.size()); i++)
        if (tags[i].player == t.player && (t.player ? tags[i].id == t.id : tags[i].audio == t.audio)) return i;
    return -1;
}
bool tagged(const Tag &t) { return tagFind(t) >= 0; }
Tag tagOfStick(int i) { const Track &t = list[i]; return Tag{0, t.id, t.audio, baseOf(t.audio), t.key, LinkTrack{}}; }
Tag tagOfLink(const LinkTrack &lt) { return Tag{lt.player, lt.id, "", lt.title, lt.key, lt}; }
// The loaded track as a tag: false with none loaded.
bool tagOfLoaded(Tag &t)
{
    if (!d.loaded) return false;
    if (loaded_from) { t = tagOfLink(loadedLink); return true; }
    if (loaded_no < 1 || loaded_no > static_cast<int>(list.size())) return false;
    t = tagOfStick(loaded_no - 1);
    return true;
}
void tagToggle(const Tag &t)
{
    const int i = tagFind(t);
    if (i >= 0) {
        tags.erase(tags.begin() + i);
        con_printf("deck: untagged %s (%d tagged)\n", t.label.c_str(), static_cast<int>(tags.size()));
    } else if (tags.size() >= kTagsMax) {
        con_printf("deck: the tag list is full (%d)\n", static_cast<int>(kTagsMax));
    } else {
        tags.push_back(t);
        con_printf("deck: tagged %s (%d tagged)\n", t.label.c_str(), static_cast<int>(tags.size()));
    }
}
// Load a tagged track: the stick's by its path, a linked player's through
// the link worker, as from that player's list.
void tagLoad(int i)
{
    if (i < 0 || i >= static_cast<int>(tags.size())) return;
    const Tag t = tags[i];
    if (t.player) {
        int k = 0;
        for (; k < static_cast<int>(linkList.size()); k++) if (linkList[k].player == t.player && linkList[k].id == t.id) break;
        if (k == static_cast<int>(linkList.size())) linkList.push_back(t.link);
        d.browsing = false; con_printf("deck: tag list load %d %s\n", i + 1, t.label.c_str());
        linkPost(LinkJob::Load, 0, k);
        return;
    }
    for (int k = 0; k < static_cast<int>(list.size()); k++)
        if (list[k].audio == t.audio) { load(k); d.browsing = false; con_printf("deck: tag list load %d %s\n", i + 1, t.label.c_str()); return; }
    con_printf("deck: tag list: %s is not on the stick\n", t.label.c_str());
}

void browseRebuild()
{
    browseRows.clear();
    if (d.browseSrc == 3) {                           // the tag list: the loaded track's row, then the tags
        Tag lt;
        if (tagOfLoaded(lt)) {
            const bool on = tagged(lt);
            browseRows.push_back({on ? "Remove the loaded track" : "Tag the loaded track", on ? "-" : "+", 7, 0});
        }
        if (tags.empty()) browseRows.push_back({"No tagged tracks", "", 6, 0});
        for (int i = 0; i < static_cast<int>(tags.size()); i++) browseRows.push_back({tags[i].label, tags[i].key, 8, static_cast<uint32_t>(i)});
    } else if (d.browseLink) {                        // a linked player's tracks
        for (int i = 0; i < static_cast<int>(linkList.size()); i++) browseRows.push_back({linkList[i].title, linkList[i].key, 5, static_cast<uint32_t>(i)});
    } else if (d.browseTree) {                        // folders + playlists at this node
        if (d.browseNode == 0 && !list.empty() && d.browseSrc != 2) browseRows.push_back({"All Tracks", "ALL", 3, 0});
        if (d.browseNode == 0 && d.browseSrc != 1) {  // and the linked players' media (LINK)
            prolink::Source src[8];
            const int n = linkSources(src, 8);
            for (int i = 0; i < n; i++) {
                char label[48];
                snprintf(label, sizeof label, "LINK %s (player %u)", src[i].name[0] ? src[i].name : "player", src[i].player);
                browseRows.push_back({label, "LINK", 4, src[i].player});
            }
            if (d.browseSrc == 2) {                   // the LINK key: who else is there, and that nobody is
                const std::vector<prolink::Source> all = linkPlayers();
                for (const prolink::Source &p : all) {
                    if (p.usb) continue;
                    char label[48];
                    snprintf(label, sizeof label, "%s (player %u): no USB", p.name[0] ? p.name : "player", p.player);
                    browseRows.push_back({label, "", 6, 0});
                }
                if (all.empty()) {                    // with our own address: two decks showing the same one can't hear each other
                    const uint32_t ip = net::ip();
                    char label[80];
                    snprintf(label, sizeof label, "No other player heard (this is %u, %u.%u.%u.%u)", prolink::player(),
                             static_cast<unsigned>(ip & 255), static_cast<unsigned>(ip >> 8 & 255), static_cast<unsigned>(ip >> 16 & 255), static_cast<unsigned>(ip >> 24));
                    browseRows.push_back({label, "", 6, 0});
                }
                linkSeen = linkState();
            }
        }
        std::vector<const PlNode *> kids;
        if (d.browseSrc != 2) for (const auto &nd : plTree) if (nd.parent == d.browseNode) kids.push_back(&nd);
        std::sort(kids.begin(), kids.end(), [](const PlNode *a, const PlNode *b) { return a->sort != b->sort ? a->sort < b->sort : a->id < b->id; });
        for (const PlNode *nd : kids) browseRows.push_back({nd->name, nd->folder ? "DIR" : "LIST", nd->folder ? 0 : 1, nd->id});
    } else if (d.browseNode == 0) {                   // every track
        if (list.empty()) browseRows.push_back({"No USB stick", "", 6, 0});
        for (int i = 0; i < static_cast<int>(list.size()); i++) browseRows.push_back({baseOf(list[i].audio), list[i].key, 2, static_cast<uint32_t>(i)});
    } else {                                          // one playlist's tracks, in entry order
        std::vector<const PlEntry *> es;
        for (const auto &e : plEntries) if (e.playlist == d.browseNode) es.push_back(&e);
        std::sort(es.begin(), es.end(), [](const PlEntry *a, const PlEntry *b) { return a->idx < b->idx; });
        for (const PlEntry *e : es) { const int li = trackIndexById(e->track); if (li >= 0) browseRows.push_back({baseOf(list[li].audio), list[li].key, 2, static_cast<uint32_t>(li)}); }
    }
    if (!tags.empty())                                // a tagged track is marked, wherever it is listed
        for (BrowseRow &r : browseRows)
            if ((r.kind == 2 && tagged(tagOfStick(static_cast<int>(r.ref)))) ||
                (r.kind == 5 && r.ref < linkList.size() && tagged(tagOfLink(linkList[r.ref])))) r.label = "* " + r.label;
    const int n = static_cast<int>(browseRows.size());
    if (d.selected >= n) d.selected = n ? n - 1 : 0;
    if (d.selected < 0) d.selected = 0;
    d.browseTop = 0;
}
// The LINK list on the console: what is on its screen.
void linkPrint()
{
    if (d.browseSrc != 2) return;
    std::string s;
    for (int i = 0; i < static_cast<int>(browseRows.size()) && i < kBrowseRowsMax; i++) s += (i ? " | " : "") + browseRows[i].label;
    con_printf("deck: list:%s\n", s.c_str());
}
void browseScroll()
{
    if (d.selected < d.browseTop) d.browseTop = d.selected;
    if (d.selected >= d.browseTop + kBrowseRowsMax) d.browseTop = d.selected - kBrowseRowsMax + 1;
}
// The list rebuilt where it stands (a tag changed): the highlight and scroll kept.
void browseRefresh()
{
    const int sel = d.selected, top = d.browseTop;
    browseRebuild();
    const int n = static_cast<int>(browseRows.size());
    d.selected = sel < n ? sel : n ? n - 1 : 0;
    d.browseTop = top;
    browseScroll();
}
// The LINK key's list while it is open: players and their sticks come and go.
void linkWatch()
{
    if (!d.browsing || d.browseSrc != 2 || d.browseLink || !d.browseTree) return;
    if (browseRows.size() == 1 && browseRows[0].label == "Loading...") return;   // a player's tracks on their way
    if (linkState() == linkSeen) return;
    browseRefresh();
    linkPrint();
}
// Open the list at its root: everything (BROWSE), our stick (the USB key)
// or the linked players' media (the LINK key), as the unit's source keys.
void browseOpen(uint8_t src = 0)
{
    prolink::Source s[8];
    performClose();
    d.browseSrc = src;
    d.browseTree = src != 3 && (src == 2 || !plTree.empty() || (src == 0 && linkSources(s, 8) > 0));
    d.browsing = true; d.menuOpen = false; d.browseNode = 0; d.browseLink = 0; d.selected = 0;
    browseRebuild();
    con_printf("deck: browse %s, %d rows\n", src == 3 ? "TAG LIST" : src == 2 ? "LINK" : src == 1 ? "USB" : "all", static_cast<int>(browseRows.size()));
    linkPrint();
}
void browseActivate(int row)
{
    if (row < 0 || row >= static_cast<int>(browseRows.size())) return;
    const BrowseRow r = browseRows[row];
    if (r.kind == 6) return;                          // a note
    if (r.kind == 7) { Tag t; if (tagOfLoaded(t)) tagToggle(t); browseRefresh(); return; }
    if (r.kind == 8) { tagLoad(static_cast<int>(r.ref)); return; }
    if (r.kind == 2) { load(static_cast<int>(r.ref)); d.browsing = false; con_printf("deck: browse load %d %s\n", row + 1, r.label.c_str()); return; }
    if (r.kind == 5) {                                // a linked player's track: loaded by the link worker
        d.browsing = false; con_printf("deck: browse load %d %s\n", row + 1, r.label.c_str());
        linkPost(LinkJob::Load, 0, static_cast<int>(r.ref));
        return;
    }
    if (r.kind == 4) {                                // a linked player's media: its tracks, fetched by the link worker
        linkPost(LinkJob::List, static_cast<uint8_t>(r.ref), 0);
        browseRows.assign(1, BrowseRow{"Loading...", "", 6, 0});
        d.selected = 0; d.browseTop = 0;
        return;
    }
    if (r.kind == 0) { d.browseNode = r.ref; d.browseTree = true; con_printf("deck: browse folder %s\n", r.label.c_str()); }
    else if (r.kind == 1) { d.browseNode = r.ref; d.browseTree = false; con_printf("deck: browse playlist %s\n", r.label.c_str()); }
    else { d.browseNode = 0; d.browseTree = false; con_printf("deck: browse all tracks\n"); }
    d.selected = 0; browseRebuild();
    con_printf("deck: browse %d rows\n", static_cast<int>(browseRows.size()));
}
void menuCycle(int i)                             // cycle the selected Utility setting
{
    switch (i) {
    case 0: d.quantize = !d.quantize; con_printf("menu: quantize %s\n", d.quantize ? "on" : "off"); break;
    case 1: d.autoCue = !d.autoCue; con_printf("menu: auto cue %s\n", d.autoCue ? "on" : "off"); break;
    case 2: d.timeElapsed = !d.timeElapsed; con_printf("menu: time %s\n", d.timeElapsed ? "elapsed" : "remain"); break;
    case 3: d.jogBright = !d.jogBright; con_printf("menu: jog %s\n", d.jogBright ? "bright" : "dark"); break;
    }
}
void browseBack()
{
    prolink::Source src[8];
    if (d.browseSrc == 3) { d.browsing = false; con_printf("deck: tag list closed\n"); return; }   // one level: BACK closes it
    if (d.browseLink) {                                       // out of a linked player's tracks, to the root
        d.browseLink = 0; d.browseTree = true; d.browseNode = 0;
    } else if (!d.browseTree) {
        if (plTree.empty() && (d.browseSrc == 1 || !linkSources(src, 8))) { d.browsing = false; return; }   // no tree: the flat list closes
        d.browseTree = true; d.browseNode = plParent(d.browseNode);
    } else if (d.browseNode != 0) {
        d.browseNode = plParent(d.browseNode);
    } else { d.browsing = false; return; }                    // at the root: close
    d.selected = 0; browseRebuild();
    con_printf("deck: browse back\n");
    con_printf("deck: browse %d rows\n", static_cast<int>(browseRows.size()));
}
} // namespace

void begin()
{
    stream.begin(DSPX_TWINDOW);                  // 32 MB: three minutes around the playhead (8 MB, 47 s, on the XDJ-700, as the DSP's ring)
    stems.begin(8u << 20);                       // 8 MB: 14 s of three stems at 48 kHz
    stems.check_pages(false);                    // FLAC's own CRCs only: hashing every page costs too much here
    ws.begin(2);
}

void add_track(const char *audio, const char *anlz, float bpm, uint32_t id, const char *key)
{
    list.push_back(Track{audio, anlz, key ? key : "", bpm, id});
    if (list.size() == 1 && !d.loaded && !loading) load(0);   // not over a track already loaded (from a linked player)
}

int tracks() { return static_cast<int>(list.size()); }

void eject()
{
    while (loading || linkStreaming) coop_yield();   // the link worker mid-load or mid read-ahead: let it finish
    if (d.loaded && loaded_from) {
        // The loaded track came over the link, not off this stick: it plays on.
        // Only the stick's tracks and playlists go, and the list if it is open.
        list.clear();
        plTree.clear();
        plEntries.clear();
        tags.erase(std::remove_if(tags.begin(), tags.end(), [](const Tag &t) { return !t.player; }), tags.end());
        if (d.browsing) { d.browsing = false; browseRows.clear(); d.selected = d.browseTop = 0; d.browseNode = 0; d.browseTree = false; }
        generation++;
        con_printf("deck: the stick's tracks gone; the LINK track plays on\n");
        return;
    }
    performReset();
    d.playing = d.previewing = d.looping = d.loopInSet = d.scratching = false;
    d.loaded = d.browsing = false;
    dsp::flush();                                // silence now, not after the ring
    stems.close();
    stemsWas = -1;
    stream.close();
    list.clear();
    plTree.clear();
    plEntries.clear();
    tags.erase(std::remove_if(tags.begin(), tags.end(), [](const Tag &t) { return !t.player; }), tags.end());
    browseRows.clear();
    d.selected = d.browseTop = 0;
    d.browseNode = 0;
    d.browseTree = false;
    grid = rekordbox::Grid{};
    for (auto &h : d.hot) h = HotCue{};
    d.mem.clear();
    d.cue = d.pos = 0;
    loaded_id = 0;
    loaded_key[0] = 0;
    loaded_no = 0;
    generation++;
    con_printf("deck: ejected\n");
}

void add_playlist_node(uint32_t id, uint32_t parent, int sort, bool folder, const char *name)
{ plTree.push_back({id, parent, sort, folder, name}); }
void add_playlist_entry(uint32_t playlist, uint32_t track, int idx)
{ plEntries.push_back({playlist, track, idx}); }

void apply(const deck::Event &e)
{
    if (loading) return;                         // mid-load (another task's): the deck takes no events
    using deck::Type;
    switch (e.type) {
    case Type::Stem:                             // delta 1..3 toggles a stem, 4 brings them all back
        if (e.pressed && e.delta >= 1 && e.delta <= 3) d.stemOn[e.delta - 1] = !d.stemOn[e.delta - 1];
        else if (e.pressed && e.delta == 4) for (bool &on : d.stemOn) on = true;
        if (e.pressed) con_printf("stems: drums %s, vocal %s, harmonics %s%s\n", d.stemOn[0] ? "on" : "off", d.stemOn[1] ? "on" : "off",
                                  d.stemOn[2] ? "on" : "off", stems.state() == StemStream::kReady ? "" : " (no stems playing)");
        break;
    case Type::Menu:
        if (e.pressed) { d.menuOpen = !d.menuOpen; if (d.menuOpen) { d.browsing = false; performClose(); }
                         con_printf("menu: %s\n", d.menuOpen ? "open" : "closed"); }
        break;
    case Type::Browse: {
        if (d.menuOpen) {                        // the knob moves the setting selection
            const int n = menu_count();
            d.menuSel = ((d.menuSel + e.delta) % n + n) % n;
            con_printf("menu: sel %d %s=%s\n", d.menuSel, menu_label(d.menuSel), menu_value(d.menuSel));
            break;
        }
        if (!d.browsing) browseOpen();           // the knob opens the touch browser
        const int n = static_cast<int>(browseRows.size());
        if (!n) break;
        d.selected = ((d.selected + e.delta) % n + n) % n;
        browseScroll();
        con_printf("deck: browse %d/%d %s\n", d.selected + 1, n, browseRows[d.selected].label.c_str());
        break;
    }
    case Type::TagList:                          // TAG LIST: toggles the list of tagged tracks
        if (!e.pressed) break;
        if (d.browsing && d.browseSrc == 3) { d.browsing = false; con_printf("deck: tag list closed\n"); }
        else browseOpen(3);
        break;
    case Type::TagTrack: {                       // TAG TRACK: the highlighted track, or (no list) the loaded one
        if (!e.pressed || d.menuOpen) break;
        Tag t;
        bool have = false;
        if (d.browsing) {
            if (d.selected >= 0 && d.selected < static_cast<int>(browseRows.size())) {
                const BrowseRow &r = browseRows[d.selected];
                if (r.kind == 2) { t = tagOfStick(static_cast<int>(r.ref)); have = true; }
                else if (r.kind == 5 && r.ref < linkList.size()) { t = tagOfLink(linkList[r.ref]); have = true; }
                else if (r.kind == 8 && r.ref < tags.size()) { t = tags[r.ref]; have = true; }
                else if (r.kind == 7) have = tagOfLoaded(t);
            }
        } else have = tagOfLoaded(t);
        if (!have) { con_printf("deck: no track to tag\n"); break; }
        tagToggle(t);
        if (d.browsing) browseRefresh();
        break;
    }
    case Type::Back:
        if (!e.pressed) break;
        if (d.menuOpen) { d.menuOpen = false; con_printf("menu: closed\n"); }
        else if (d.browsing) browseBack();           // up a level, or close at the root
        else {                                       // closed (a track loaded): back to the list where it was
            const int sel = d.selected;
            performClose();
            d.browsing = true;
            browseRebuild();
            d.selected = sel < static_cast<int>(browseRows.size()) ? sel : 0;
            browseScroll();
            con_printf("deck: browse reopened, %d rows\n", static_cast<int>(browseRows.size()));
        }
        break;
    case Type::Load:
        if (!e.pressed) break;
        if (d.menuOpen) menuCycle(d.menuSel);
        else if (d.browsing) browseActivate(d.selected);
        break;
    case Type::PlayPause:
        if (e.pressed && d.loaded) {
            slipDrop();
            d.scratching = false;
            d.playing = !d.playing;
            d.previewing = false;
            if (!d.playing) dsp::flush();        // a CDJ stops at once
        }
        break;
    case Type::Cue:
        if (!d.loaded) break;
        if (e.pressed) {
            slipDrop();
            if (d.playing) { seek(d.cue); d.playing = false; }
            else { d.cue = snap(d.pos); if (d.cue != d.pos) seek(d.cue); d.previewing = true; d.playing = true; }
        } else if (d.previewing) {
            d.previewing = false; d.playing = false; seek(d.cue);
        }
        break;
    case Type::HotCue: {
        const int i = e.delta - 1;
        if (!e.pressed || !d.loaded || i < 0 || i > 7) break;
        slipDrop();
        if (!d.hot[i].set) hotSet(i);
        else hotPlay(i);
        break;
    }
    case Type::BeatLoop: {
        if (!e.pressed || !d.loaded) break;
        const double beats = e.position > 0 ? e.position : 4;
        slipAnchor();
        const double start = d.quantize && !grid.empty() ? std::max(0.0, frameOf(floor(beatOf(d.pos) + 1e-6))) : d.pos;
        const double end = grid.empty() ? start + beats * 60.0 / kNoGridBpm * rate() : frameOf(beatOf(start) + beats);
        setLoop(start, end, beats);
        if (beats < 1) con_printf("deck: beat loop 1/2 beat at %u ms, %u ms long\n", msOf(start), msOf(end - start));
        else con_printf("deck: beat loop %.0f beats at %u ms, %u ms long\n", beats, msOf(start), msOf(end - start));
        break;
    }
    case Type::LoopIn:
        if (e.pressed && d.loaded) { d.loopIn = snap(d.pos); d.loopInSet = true; }
        break;
    case Type::LoopOut:
        if (!e.pressed || !d.loaded) break;
        if (d.loopInSet && snap(d.pos) > d.loopIn) {
            const double out = snap(d.pos);
            slipAnchor();
            setLoop(d.loopIn, out, 0); d.loopInSet = false;
            con_printf("deck: loop %u..%u ms\n", static_cast<unsigned>(d.loopIn * 1000.0 / rate()), static_cast<unsigned>(out * 1000.0 / rate()));
        }
        break;
    case Type::ReloopExit:
        if (!e.pressed || !d.loaded) break;
        if (d.looping) { d.over = Deck::Over::None; d.looping = false; if (d.slip) { seek(d.slipPos); con_printf("deck: slip release to %u ms\n", static_cast<unsigned>(d.slipPos * 1000.0 / rate())); } }   // slip: jump to where play ran on
        else if (d.loopEnd > d.loopStart) { slipDrop(); slipAnchor(); con_printf("deck: reloop at %u ms\n", msOf(d.loopStart)); seek(d.loopStart); setLoop(d.loopStart, d.loopEnd, d.loopBeats); }
        break;
    case Type::CueCall: {
        if (!e.pressed || !d.loaded || d.mem.empty()) break;
        const double eps = 0.05 * rate();
        int pick = -1;
        const int n = static_cast<int>(d.mem.size());
        if (e.delta > 0) { for (int i = 0; i < n; i++) if (d.mem[i] > d.pos + eps) { pick = i; break; } }
        else { for (int i = n - 1; i >= 0; i--) if (d.mem[i] < d.pos - eps) { pick = i; break; } }
        if (pick < 0) break;
        d.cue = d.mem[pick];
        slipDrop();
        d.looping = false;
        seek(d.cue);
        break;
    }
    case Type::MemoryAdd:
        if (e.pressed && d.loaded) { d.mem.push_back(d.cue); for (size_t i = d.mem.size() - 1; i > 0 && d.mem[i - 1] > d.mem[i]; i--) { double t = d.mem[i]; d.mem[i] = d.mem[i - 1]; d.mem[i - 1] = t; } }
        break;
    case Type::MemoryDelete:
        if (e.pressed) for (size_t i = 0; i < d.mem.size(); i++) if (fabs(d.mem[i] - d.cue) < 0.1 * rate()) { d.mem.erase(d.mem.begin() + i); break; }
        break;
    case Type::Sync:                             // BEAT SYNC: follow the Link tempo master
        if (e.pressed && d.loaded) {
            d.sync = !d.sync;
            if (!d.sync) { d.syncNudge = 0.0f; tempoFromFader(); }   // release: back to the fader
            con_printf("deck: sync %s\n", d.sync ? "on" : "off");
        }
        break;
    case Type::TempoFader:
        d.fader = e.position;
        if (!d.sync) tempoFromFader();           // the fader is inert while synced
        break;
    case Type::TempoRange:
        if (e.pressed) { d.range = (d.range + 1) % 4; tempoFromFader(); }
        break;
    case Type::TempoReset:
        if (e.pressed) { d.tempoReset = !d.tempoReset; tempoFromFader(); }
        break;
    case Type::KeyLock:
        if (e.pressed) { d.keylock = !d.keylock; ws.reset(); klSync = true; }
        break;
    case Type::Reverse:                          // the DIRECTION lever: down = REV
        if (d.loaded) {
            const bool was = d.reverse;
            if (!was && e.pressed) slipAnchor();
            d.reverse = e.pressed;
            if (was && !d.reverse && d.slip) { seek(d.slipPos); con_printf("deck: slip release to %u ms\n", static_cast<unsigned>(d.slipPos * 1000.0 / rate())); }   // slip: resume where forward play would be
            else { ws.reset(); klSync = true; }
        }
        break;
    case Type::Quantize:
        if (e.pressed) { d.quantize = !d.quantize; con_printf("deck: quantize %s\n", d.quantize ? "on" : "off"); }
        break;
    case Type::Master:                           // take the Pro DJ Link tempo master
        if (e.pressed && d.loaded) { prolink::requestMaster(); con_printf("deck: master requested\n"); }
        break;
    case Type::Touch: {                          // a tap on the XDJ screen: what it lands on (xdj_skin.h)
        // The finger lifts (wherever it has moved to): the key it went down on
        // is released. Only what SLIP plays while a key is held listens.
        const int up = d.held;
        d.held = XDJ_NONE;
        if ((up >= XDJ_HOT && up < XDJ_HOT + XDJ_HOT_PADS && d.over == Deck::Over::Hot) ||
            (up >= XDJ_BEATLOOP && up < XDJ_BEATLOOP + XDJ_LOOP_KEYS && d.over == Deck::Over::Loop)) slipReturn();
        if (!e.pressed) break;
        const int tx = static_cast<int>(e.delta), ty = static_cast<int>(e.position);
        const bool listing = d.menuOpen || d.browsing;
        const int hit = xdj_hit_test(tx, ty, xdj_mode(listing, d.perform, stems.state() != StemStream::kNone));
        d.held = hit;
        auto press = [](deck::Type t, int16_t delta = 0) { deck::Event k{}; k.type = t; k.pressed = true; k.delta = delta; apply(k); };
        switch (hit) {
        case XDJ_LIST: {
            const int row = xdj_list_row(ty);
            if (row < 0) break;
            if (d.menuOpen) { if (row < menu_count()) { d.menuSel = row; menuCycle(row); } }
            else {
                const int i = d.browseTop + row;   // load a track, or drill into a folder / playlist
                if (i < static_cast<int>(browseRows.size())) { d.selected = i; browseActivate(i); }
            }
            break;
        }
        case XDJ_KEY_BROWSE:                     // toggles the list, as the unit's key
            if (d.browsing) { d.browsing = false; con_printf("deck: browse closed\n"); }
            else { d.menuOpen = false; browseOpen(); }
            break;
        case XDJ_KEY_MENU: press(Type::Menu); break;
        case XDJ_KEY_PERFORM:                    // the stem pads; the XDJ-700's own screen, over a list too
            if (kPerformKeys && listing) { d.browsing = d.menuOpen = false; d.perform = true; }
            else d.perform = !d.perform;
            if (!d.perform) modesOff();
            con_printf("deck: perform %s\n", d.perform ? "on" : "off");
            break;
        case XDJ_STEM: case XDJ_STEM + 1: case XDJ_STEM + 2: case XDJ_STEM + 3:
            if (d.perform) press(Type::Stem, static_cast<int16_t>(hit - XDJ_STEM + 1));
            break;
        case XDJ_HOT: case XDJ_HOT + 1: case XDJ_HOT + 2: if (d.loaded) performHot(hit - XDJ_HOT); break;
        case XDJ_HOT_REC: if (d.loaded) performRec(); break;
        case XDJ_HOT_CALL: if (d.loaded) performCall(); break;
        case XDJ_REV: if (d.loaded) performRev(); break;
        case XDJ_QUANTIZE: press(Type::Quantize); break;
        case XDJ_BEATLOOP: case XDJ_BEATLOOP + 1: case XDJ_BEATLOOP + 2:
        case XDJ_BEATLOOP + 3: case XDJ_BEATLOOP + 4: case XDJ_BEATLOOP + 5: {
            if (!d.loaded) break;
            const double beats = xdj_loop_half_beats(hit - XDJ_BEATLOOP) * 0.5;
            // The lit key leaves its loop: RELOOP/EXIT's place among the
            // XDJ-700's panel bits isn't known yet (main/hid.cpp).
            if (d.looping && d.loopBeats == beats) { press(Type::ReloopExit); con_printf("deck: beat loop off\n"); break; }
            slipBegin(Deck::Over::Loop, 0);
            deck::Event k{}; k.type = Type::BeatLoop; k.pressed = true; k.position = static_cast<float>(beats);
            apply(k);
            break;
        }
        case XDJ_KEY_TAGLIST: press(Type::TagList); break;
        case XDJ_KEY_INFO:
            con_printf("deck: that screen isn't there yet\n");
            break;
        case XDJ_LINK: browseOpen(2); break;     // the linked players' media
        case XDJ_USB: browseOpen(1); break;      // our stick
        case XDJ_SLIP: press(Type::Slip); break;
        case XDJ_MT: press(Type::KeyLock); break;
        case XDJ_SYNC: press(Type::Sync); break;
        case XDJ_MASTER: press(Type::Master); break;
        case XDJ_DELETE: press(Type::MemoryDelete); break;
        case XDJ_MEMORY: press(Type::MemoryAdd); break;
        case XDJ_CALL_PREV: press(Type::CueCall, -1); break;
        case XDJ_CALL_NEXT: press(Type::CueCall, 1); break;
        case XDJ_RANGE: press(Type::TempoRange); break;
        case XDJ_TIME: d.timeElapsed = !d.timeElapsed; break;
        case XDJ_PHASE:                          // as the unit: the beat count and the PHASE METER, in turn
            d.phaseView = !d.phaseView;
            con_printf("deck: %s\n", d.phaseView ? "phase meter" : "beat count");
            break;
        case XDJ_WAVE: case XDJ_ZOOM:            // the enlarged waveform's zoom
            if (d.loaded) { d.waveZoom = (d.waveZoom + 1) % kZoomLevels; con_printf("deck: wave zoom %d\n", d.waveZoom); }
            break;
        case XDJ_OVERVIEW:                       // needle search
            if (d.loaded && stream.frames() > 0) {
                double frac = static_cast<double>(tx - xdj_overview.x0) / (xdj_overview.x1 - xdj_overview.x0);
                frac = frac < 0 ? 0 : frac > 1 ? 1 : frac;
                slipDrop();
                seek(frac * stream.frames());
                con_printf("deck: needle seek to %u ms\n", static_cast<unsigned>(d.pos * 1000.0 / rate()));
            }
            break;
        default: break;
        }
        break;
    }
    case Type::Slip:                             // SLIP: shadow playhead runs on underneath
        if (e.pressed && d.loaded) {
            if (d.slip) slipReturn();            // what plays over the background gives way to it
            d.slip = !d.slip;
            if (d.slip) d.slipPos = d.pos;
            con_printf("deck: slip %s\n", d.slip ? "on" : "off");
        }
        break;
    case Type::BeatJump:                         // delta = beats, signed; keeps beat phase
        if (e.pressed && d.loaded && !grid.empty()) {
            double nb = beatOf(d.pos) + e.delta;
            if (nb < 0) nb = 0;
            slipDrop();
            seek(frameOf(nb));
            con_printf("deck: beat jump %+d -> beat %ld\n", static_cast<int>(e.delta), static_cast<long>(floor(beatOf(d.pos))) + 1);
        }
        break;
    case Type::LoopHalve:
        if (e.pressed && d.looping) {
            const double len = (d.loopEnd - d.loopStart) * 0.5;
            if (len > 0.02 * rate()) {           // not below ~20 ms
                d.loopEnd = d.loopStart + len; d.loopBeats *= 0.5;
                while (d.pos >= d.loopEnd) d.pos -= len;
                con_printf("deck: loop halve -> %.2f beats\n", d.loopBeats);
            }
        }
        break;
    case Type::LoopDouble:
        if (e.pressed && d.looping) {
            d.loopEnd = d.loopStart + (d.loopEnd - d.loopStart) * 2.0; d.loopBeats *= 2.0;
            con_printf("deck: loop double -> %.2f beats\n", d.loopBeats);
        }
        break;
    case Type::Jog:
        if (d.playing) {
            d.nudge += e.delta * kNudgePerCount;
            if (d.nudge > kNudgeMax) d.nudge = kNudgeMax;
            if (d.nudge < -kNudgeMax) d.nudge = -kNudgeMax;
        } else if (d.loaded) {
            if (!d.scratching) { d.scratching = true; d.scratchTarget = d.pos; ws.reset(); klSync = true; }
            d.scratchTarget += e.delta * kScrubFramesPerCount;
            if (d.scratchTarget < 0) d.scratchTarget = 0;
            if (d.scratchTarget > stream.frames()) d.scratchTarget = stream.frames();
        }
        break;
    default:
        break;
    }
}

void service()
{
    if (loading) return;                         // a load (from another task) owns the stream
    // Commands another device sent us over Link: a player's SYNC on/off, and
    // the mixer's fader-start (channel up -> play from cue, down -> back to cue).
    const int rs = prolink::takeRemoteSync();
    if (rs) {
        d.sync = (rs == 1);
        if (!d.sync) { d.syncNudge = 0.0f; tempoFromFader(); }
    }
    const int fs = prolink::takeFaderStart();
    if (fs && d.loaded) {
        slipDrop();
        if (fs == 1 && !d.playing) { seek(d.cue); d.playing = true; d.previewing = false; }
        else if (fs == 2 && d.playing) { d.playing = false; seek(d.cue); dsp::flush(); }
    }
    linkWatch();
    stream.setReverse(d.reverse && d.playing);   // frames behind the playhead, too
    slipService();                               // a slip hot cue's or REV's beats run out
    syncUpdate();                                // match the master's tempo + phase

    // Auto tempo master: a CDJ playing with no master on the network takes it
    // for itself after ~2 s (prolink then seizes, nobody having it).
    if (d.playing && !prolink::isMaster()) {
        prolink::Master m;
        const bool hasMaster = prolink::master(m) && m.present && m.claimed;
        const int64_t now = tmu_us64();
        if (hasMaster) d.aloneSince = 0;
        else if (!d.aloneSince) d.aloneSince = now;
        else if (now - d.aloneSince > 2000000) { prolink::requestMaster(); d.aloneSince = 0; }
    } else {
        d.aloneSince = 0;
    }

    // Our DSP program stopped (dsp::lost()): the track's decode was there,
    // so open it again, decoded here, and go on from the same place.
    if (dsp::lost() && d.loaded && loaded_no > 0) {
        const double at = d.pos;
        const bool was = d.playing;
        con_printf("deck: the DSP stopped: track %d again, decoded here\n", loaded_no);
        if (load(loaded_no - 1)) { seek(at); d.playing = was; }
    }

    // Feed the DSP first, a block at a time while its ring has room.
    static int16_t out[2 * kBlock];
    const int64_t r0 = tmu_us64();
    if (dsp::render_engine() && d.loaded) {       // the DSP renders: a command a block
        while (dsp::render_room() >= kBlock) {
            dspx_cmd c;
            if (!commandBlock(c)) break;
            dsp::render(&c);
            rampTargets();
            stream.setPlayhead(static_cast<size_t>(d.pos));
            if (d.slip && d.playing) {
                d.slipPos += kBlock * static_cast<double>(speed()) * rate() / kRate;
                const double fr = static_cast<double>(stream.frames());
                if (d.slipPos > fr) d.slipPos = fr;
            }
            d.nudge *= kNudgeDecay;
        }
        dsp::RenderState rs;
        if (dsp::render_state(rs)) {
            if (d.keylock) wsolaLag += (rs.kl_held - wsolaLag) * 0.02;
            stemHits += rs.hits - dspHits0; stemMisses += rs.misses - dspMisses0;
            dspHits0 = rs.hits; dspMisses0 = rs.misses;
        }
        if (aes67::running()) {                    // what the DSP rendered, to the network
            static int16_t pcm[2 * 4096];
            const int n = dsp::pcm_read(pcm, 4096);
            if (n) aes67::tap(pcm, n);
        }
    }
    while (!dsp::render_engine() && d.loaded && dsp::room() >= kBlock) {
        bool ok;
        if (d.playing) ok = d.keylock && !d.reverse ? renderKeylock(speed(), out) : renderPitched(speed(), out);
        else if (d.scratching) { ok = true; if (!renderScratch(out)) { d.scratching = false; break; } }
        else break;                              // paused: nothing to send, the DAC gets silence
        rampTargets();
        if (!ok) break;                          // not decoded yet: wait for the stream
        stream.setPlayhead(static_cast<size_t>(d.pos));
        dsp::push(out, kBlock);
        aes67::tap(out, kBlock);
        if (d.slip && d.playing) {               // the shadow playhead runs on at the forward rate
            d.slipPos += kBlock * static_cast<double>(speed()) * rate() / kRate;
            const double fr = static_cast<double>(stream.frames());
            if (d.slipPos > fr) d.slipPos = fr;
        }
        d.nudge *= kNudgeDecay;
        if (d.keylock) {
            const int held = 4096 - ws.inputCapacity() - wsola::Wsola::FRAME_N / 2;
            const double raw = (held > 0 ? held : 0) + ws.outputAvailable() * speed();
            wsolaLag += (raw - wsolaLag) * 0.02;
        }
    }
    renderUs += tmu_us64() - r0;
    // Then decode ahead, for as long as the budget allows.
    // A muted stem has to be made in real time: a longer slice then where
    // we make it (kStemsBudgetUs).
    const int64_t until = tmu_us64() + (stems.active() ? kStemsBudgetUs : kDecodeBudgetUs);
    // Shared with the stems; theirs first while they're short of the
    // playhead and the track isn't (it keeps minutes ahead).
    while (tmu_us64() < until) {
        const size_t ph = static_cast<size_t>(d.pos);
        const bool urgent = stems.active() && !stems.has(stems.active(), ph, static_cast<size_t>(4 * rate())) && stream.ahead() > 10 * rate();
        const int64_t s0 = tmu_us64();
        const size_t e0 = stems.made;
        const bool b = stems.service(stream);
        const int64_t took = tmu_us64() - s0;
        stemUs += took;
        if (took > stemMaxUs) stemMaxUs = took;
        stemMade += stems.made - e0;
        const int64_t m0 = tmu_us64();
        const bool a = urgent && b ? true : loaded_from ? false : stream.service();   // a link track: the link worker's
        mp3Us += tmu_us64() - m0;
        if (!a && !b) break;
    }
    if (stems.state() != stemsWas) {
        stemsWas = stems.state();
        if (stemsWas == StemStream::kReady)
            con_printf("stems: ready, %+d frames against our decode (correlation %.4f, level x%.2f)\n", static_cast<int>(stems.offset()),
                       static_cast<double>(stems.match()), static_cast<double>(stems.gain()));
        else if (stemsWas == StemStream::kFailed) con_printf("stems: refused: %s\n", stems.error());
        else if (stemsWas == StemStream::kAligning) con_printf("stems: found, aligning\n");
    }
    publish();
}

View view()
{
    View v{};
    v.loaded = d.loaded;
    v.playing = d.playing;
    v.keylock = d.keylock;
    v.looping = d.looping;
    v.reverse = d.reverse;
    v.tempo_reset = d.tempoReset;
    v.sync = d.sync;
    v.slip = d.slip;
    v.master = prolink::isMaster();
    v.generation = generation;
    v.auto_cue = d.autoCue;
    v.player = prolink::player();
    v.linked = prolink::peers() > 0;
    v.track_no = d.loaded ? static_cast<uint16_t>(loaded_no) : 0;
    v.source = !d.loaded ? 0 : loaded_from ? 2 : 1;
    v.mem_n = 0;
    v.perform = d.perform;
    v.hot_rec = d.hotRec; v.hot_call = d.hotCall; v.hot_new = d.hotNew; v.hot_saved = d.callLeft;
    for (int k = 0; k < 3; k++) if (d.hotCall ? d.hotSaved[k].loop : d.hot[k].set && d.hot[k].loop) v.hot_loop |= static_cast<uint8_t>(1 << k);
    v.loop_half_beats = d.looping && d.loopBeats >= 0.5 && d.loopBeats <= 64 ? static_cast<uint8_t>(d.loopBeats * 2) : 0;
    v.quantize = d.quantize; v.grid = !grid.empty();
    v.phase_view = d.phaseView;
    v.phase_ours = v.phase_master = 0xFFFF;      // none, until the grid and a master say otherwise
    v.stems = stems.state() == StemStream::kAligning ? 1 : stems.state() == StemStream::kReady ? 2 : stems.state() == StemStream::kFailed ? 3 : 0;
    v.stem_on = static_cast<uint8_t>(d.stemOn[0] | d.stemOn[1] << 1 | d.stemOn[2] << 2);
    if (d.loaded) for (double m : d.mem) if (v.mem_n < 8) v.mem_ms[v.mem_n++] = static_cast<uint32_t>(m * 1000.0 / rate());
    v.range_pct = static_cast<uint8_t>(kRanges[d.range] * 100.0f + 0.5f);
    v.tempo = d.tempo;
    v.speed = d.playing ? speed() : 0.0f;
    if (!d.loaded) return v;
    const double r = rate();
    const double heard = heardMs();
    v.pos_ms = heard > 0 ? static_cast<uint32_t>(heard) : 0;
    v.cue_ms = static_cast<uint32_t>(d.cue * 1000.0 / r);
    v.loop_in_ms = static_cast<uint32_t>(d.loopStart * 1000.0 / r);
    v.loop_out_ms = static_cast<uint32_t>(d.loopEnd * 1000.0 / r);
    v.length_ms = static_cast<uint32_t>(stream.seconds() * 1000.0f);
    for (int k = 0; k < 3; k++) v.hot_ms[k] = d.hot[k].set ? static_cast<uint32_t>(d.hot[k].start * 1000.0 / r) : 0xFFFFFFFFu;
    if (!grid.empty()) {
        v.bpm = grid.bpmAt(heard) * d.tempo;
        const double b = grid.beatAt(heard);
        v.beat_in_bar = b >= 0 ? static_cast<uint8_t>(grid.inBarAt(static_cast<long>(b))) : 0;
        // The PHASE METER (freedj-3000's draw_phase_ticks): our grid's beat
        // phase, and the tempo master's from its beat packets, each with the
        // beat-in-bar its ticks count from.
        if (b >= 0) v.phase_ours = static_cast<uint16_t>((b - floor(b)) * 1000.0);
        prolink::Master m;
        if (!v.master && prolink::master(m) && m.present && m.beating && m.bpm > 0 && m.beatInBar) {
            const double mx = static_cast<double>(tmu_us64() - m.beatUs) / (60e6 / m.bpm);   // beats since its last packet
            v.phase_master = static_cast<uint16_t>((mx - floor(mx)) * 1000.0);
            v.master_bib = static_cast<uint8_t>((m.beatInBar - 1 + static_cast<int>(floor(mx))) % 4 + 1);
            v.master_player = m.player;
        }
        v.first_beat_ms = grid.beats.front().ms;
        const float bpm0 = grid.beats.front().bpm100 / 100.0f;
        v.beat_us = bpm0 > 0 ? static_cast<uint32_t>(60e6f / bpm0) : 0;
    }
    v.rate = stream.sampleRate();
    v.peak_frames = TrackStream::kPeakFrames;
    v.peaks = static_cast<uint32_t>(stream.peakBins());
    v.colors = static_cast<uint32_t>(grid.color.size());
    v.color_per_sec = grid.color.empty() ? 0u : static_cast<uint32_t>(rekordbox::kColorWavePerSec);
    v.title = stream.name();
    v.key = loaded_key;
    return v;
}

uint8_t peak(uint32_t i) { return stream.peak(i); }
const uint8_t *preview(int *n)
{
    *n = d.loaded ? static_cast<int>(grid.preview.size()) : 0;
    return *n ? grid.preview.data() : nullptr;
}

const uint16_t *colors_data() { return grid.color.empty() ? nullptr : grid.color.data(); }
uint32_t colors_count() { return static_cast<uint32_t>(grid.color.size()); }

bool browsing() { return d.browsing; }
int wave_zoom() { return d.waveZoom; }
bool menu_open() { return d.menuOpen; }
bool time_elapsed() { return d.timeElapsed; }
int menu_count() { return 4; }
int menu_sel() { return d.menuSel; }
const char *menu_label(int i) {
    static const char *const L[] = {"QUANTIZE", "AUTO CUE", "TIME", "JOG LIGHT"};
    return (i >= 0 && i < 4) ? L[i] : "";
}
const char *menu_value(int i) {
    switch (i) {
    case 0: return d.quantize ? "ON" : "OFF";
    case 1: return d.autoCue ? "ON" : "OFF";
    case 2: return d.timeElapsed ? "ELAPSED" : "REMAIN";
    case 3: return d.jogBright ? "BRIGHT" : "DARK";
    }
    return "";
}
int browse_count() { return static_cast<int>(browseRows.size()); }
uint8_t browse_source() { return d.browsing ? d.browseSrc : 0; }
int browse_sel() { return d.selected; }
int browse_top() { return d.browseTop; }
const char *browse_title(int i) { return (i >= 0 && i < static_cast<int>(browseRows.size())) ? browseRows[i].label.c_str() : ""; }
const char *browse_key(int i) { return (i >= 0 && i < static_cast<int>(browseRows.size())) ? browseRows[i].tag.c_str() : ""; }

uint32_t peaks_decoded()
{
    // The stream decodes ahead of the playhead it was given: what it holds
    // ends at the playhead plus what is ahead of it.
    const size_t end = static_cast<size_t>(d.pos) + stream.ahead();
    return static_cast<uint32_t>(end / TrackStream::kPeakFrames);
}

bool playing() { return d.playing; }
bool loaded() { return d.loaded; }
uint32_t position_ms() { return d.loaded ? static_cast<uint32_t>(d.pos * 1000.0 / rate()) : 0; }

Lamps lamps()
{
    Lamps l{};
    l.play = d.playing && !d.previewing;
    l.cue = d.loaded && (!d.playing || d.previewing);
    l.loop_in = l.loop_out = d.looping;
    l.reloop = d.loopEnd > d.loopStart;
    l.master_tempo = d.keylock;
    l.tempo_reset = d.tempoReset;
    l.sync = d.sync;
    l.slip = d.slip;
    l.master = prolink::isMaster();
    l.quantize = d.quantize;
    return l;
}

void summary(char *out, int n)
{
    if (!d.loaded) { snprintf(out, n, "no track"); return; }
    const double ms = d.pos * 1000.0 / rate();
    if (grid.empty()) {
        snprintf(out, n, "%s  %.2f/%.1f s  %+.2f %%  %s", stream.name(), ms / 1000.0, static_cast<double>(stream.seconds()),
                 (d.tempo - 1.0) * 100.0, d.playing ? "playing" : "paused");
        return;
    }
    const double b = grid.beatAt(ms);
    snprintf(out, n, "%s  %.2f/%.1f s  %+.2f %%  %.2f BPM  beat %ld (%d/4)%s%s  %s", stream.name(), ms / 1000.0,
             static_cast<double>(stream.seconds()), (d.tempo - 1.0) * 100.0, static_cast<double>(grid.bpmAt(ms) * d.tempo),
             static_cast<long>(floor(b)) + 1, grid.inBarAt(static_cast<long>(floor(b))), d.keylock ? "  MT" : "",
             d.looping ? "  loop" : "", d.playing ? "playing" : "paused");
    if (d.slip) {                                // SLIP: where the shadow playhead is
        const size_t k = strlen(out);
        snprintf(out + k, n - k, "  slip %.2f s", d.slipPos / rate());
    }
    if (stemHits + stemMisses) {                 // stems mixed since the last line: how much was there in time
        const size_t k = strlen(out);
        snprintf(out + k, n - k, "  stems %u%%", static_cast<unsigned>(100ull * stemHits / (stemHits + stemMisses)));
        stemHits = stemMisses = 0;
    }
    if (stemUs) {                                // how fast the stems fill, and what it costs
        const size_t k = strlen(out);
        snprintf(out + k, n - k, "  fill %u.%02u s in %u ms (flac %u, rate %u), step max %u ms", static_cast<unsigned>(stemMade / static_cast<size_t>(rate())),
                 static_cast<unsigned>(stemMade % static_cast<size_t>(rate()) * 100 / static_cast<size_t>(rate())), static_cast<unsigned>(stemUs / 1000),
                 static_cast<unsigned>(stems.usFeed / 1000), static_cast<unsigned>(stems.usPull / 1000), static_cast<unsigned>(stemMaxUs / 1000));
        stemUs = 0; stemMade = 0; stemMaxUs = 0; stems.usFeed = stems.usPull = 0;
    }
    const size_t k = strlen(out);
    snprintf(out + k, n - k, "; render %u ms, mp3 %u ms (%.0f s ahead)", static_cast<unsigned>(renderUs / 1000),
             static_cast<unsigned>(mp3Us / 1000), static_cast<double>(stream.ahead()) / rate());
    renderUs = mp3Us = 0;
}
} // namespace engine
