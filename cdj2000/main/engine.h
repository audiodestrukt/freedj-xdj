// The CDJ-2000's deck: freedj-esp's track stream (WAV/MP3), WSOLA for
// MASTER TEMPO and the rekordbox grid, under a CDJ transport, fed to the
// DSP; the deck's state for the lamps and for Pro DJ Link.  Follows the P4
// deck's behaviour (p4/deck/main/main.cpp), on this board's single loop.
#pragma once
#include <stdint.h>
#include "deck_event.h"

namespace engine {
void begin();
// The stick's analysed tracks (from rekordbox::scan); the first is selected.
// `id`: its rekordbox ID from the stick's export.pdb (main/pdb.h), 0 = none;
// our status names it, so a peer can find the track on our stick over NFS.
void add_track(const char *audio, const char *anlz, float bpm, uint32_t id, const char *key = "");
void add_playlist_node(uint32_t id, uint32_t parent, int sort, bool folder, const char *name);
void add_playlist_entry(uint32_t playlist, uint32_t track, int idx);
int  tracks();
// The stick was pulled out: stop, unload, and forget its tracks and
// playlists (main/stick.cpp). The next stick's add_track loads its first.
void eject();
void apply(const deck::Event &e);
// Call every pass: decode ahead (within a time budget), then fill the DSP's
// ring, then tell Link.
void service();

struct Lamps { bool play, cue, loop_in, loop_out, reloop, master_tempo, tempo_reset, sync, slip, master, quantize; };
bool playing();
bool loaded();
uint32_t position_ms();

// What the screen shows (main/screen.cpp sends it to the display processor).
struct View {
    bool loaded, playing, keylock, looping, reverse, tempo_reset, sync, slip, master;
    uint32_t pos_ms, cue_ms, loop_in_ms, loop_out_ms, length_ms, hot_ms[3];
    float speed, tempo, bpm;            // bpm with the tempo; 0 = no grid
    uint8_t beat_in_bar, range_pct;
    uint32_t first_beat_ms, beat_us;    // the grid, as a constant tempo from its first beat
    uint32_t rate, peak_frames, peaks;  // the waveform: a peak per peak_frames frames
    uint32_t colors, color_per_sec;     // the colour-detail waveform (PWV5); 0 = none
    const char *title;
    const char *key;                    // musical key, "" if none
    uint32_t generation;                // goes up with every track loaded
    // The XDJ screen's extras.
    uint16_t track_no;                  // the loaded track's place in the list, 1-based (0 = none)
    uint8_t source;                     // where it is read from: 0 nothing loaded, 1 our USB, 2 a linked player (LINK)
    bool auto_cue, linked;              // AUTO CUE on; another player heard on Link
    uint8_t player;                     // our Link player number
    uint8_t mem_n;                      // memory cues, sorted, the first 8
    uint32_t mem_ms[8];
    bool perform;                       // PERFORM is up: the stem pads, or the XDJ-700's own screen
    // The XDJ-700's PERFORM keys. Bits per hot cue A-C:
    bool hot_rec, hot_call;             // REC / CALL is on
    uint8_t hot_loop, hot_new, hot_saved;   // holds a loop; recorded since REC came on; the stick's, not called yet
    uint8_t loop_half_beats;            // the beat loop playing, in half beats (0 none)
    bool quantize, grid;                // QUANTIZE on; the track has a beat grid (QUANTIZE needs one)
    bool phase_view;                    // the PHASE METER shown where the beat count is
    uint16_t phase_ours, phase_master;  // thousandths into the current beat: ours (grid), the master's (its beat packets); 0xFFFF none
    uint8_t master_bib, master_player;  // the master's beat in its bar now, and its player number
    uint8_t stems;                      // prepared stems: 0 none, 1 aligning, 2 ready, 3 refused
    uint8_t stem_on;                    // bit per stem (drums, vocal, harmonics): playing
};
View view();
uint8_t peak(uint32_t i);
// rekordbox's overview waveform for the loaded track (PWAV: 400 columns, height
// in the low 5 bits), or null with *n = 0 when the analysis has none.
const uint8_t *preview(int *n);
uint32_t peaks_decoded();               // peaks below this have been decoded
const uint16_t *colors_data();          // the loaded track's PWV5 columns (NULL if none)
uint32_t colors_count();                // how many colour columns
// Touch browse list (XDJ): the knob opens it, a tap loads a row.
bool browsing();
uint8_t browse_source();                // what the open list browses: 0 everything (or closed), 1 our USB, 2 LINK, 3 the tag list
int wave_zoom();
bool menu_open();
bool time_elapsed();
int menu_count();
int menu_sel();
const char *menu_label(int i);
const char *menu_value(int i);
int browse_count();
int browse_sel();
int browse_top();
const char *browse_title(int i);
const char *browse_key(int i);
Lamps lamps();
// One line for the console: track, position, tempo, beat.
void summary(char *out, int n);
} // namespace engine
