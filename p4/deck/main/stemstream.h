// SPDX-FileCopyrightText: 2026 Dan Newcome
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// A track's OverCue stems (stems.h) as the deck plays them: drums, vocal and
// harmonics converted to the track's own rate and timeline, in a window
// around the playhead like TrackStream's. The engine mixes them in place of
// the original where it reads the track, before varispeed or keylock, so
// those need nothing more (freedj-3000's design).
//
//  - Conversion: 96 kHz pages are halved to 48 kHz by freedj-3000's
//    half-band filter (crates/stems/src/decimate.rs: Kaiser, 31 taps a
//    side), then taken to the track's rate by cubic interpolation.
//  - Alignment: OverCue cut the stems from its own decode of the file; ours
//    may start a little earlier or later (MP3 priming). Its full-mix copy is
//    correlated with our decode of the same second, at two places, as
//    freedj-3000 does (coarse at 1/8 rate over +-250 ms, then +-12 frames at
//    full rate). Under 0.9 correlation, or places disagreeing by more than a
//    frame, and the stems are refused: the original plays.
//  - Pacing: service() does a bounded slice of work a call (one page of one
//    role, or a slice of the correlation), from the engine's decode loop.
#include <stddef.h>
#include <stdint.h>
#include <string>
#include <vector>
#include "stems.h"

class TrackStream;

class StemStream {
public:
    enum State { kNone, kAligning, kReady, kFailed };

    bool begin(size_t windowBytes);             // allocate the window once
    // The track's stems, for `track` already open on it: false (with err) if
    // they can't be read. Alignment and filling then happen in service().
    bool open(const char *root, const stems::Entry &e, const TrackStream &track, std::string &err);
    void close();
    bool service(const TrackStream &track);     // a slice of work: true if it did some

    State state() const { return state_; }
    const char *error() const { return err_.c_str(); }
    // Stems ready ahead of `frame` (0 if it isn't in the window).
    size_t ahead(size_t frame) const { return state_ == kReady && frame >= winStart_ && frame < winEnd_ ? winEnd_ - frame : 0; }
    size_t windowEnd() const { return winEnd_; }
    // Which stems to make (bit per stem): only the muted ones are needed,
    // as the original less them. None: no work at all. Adding one starts
    // the window again at the playhead.
    void setActive(uint8_t mask) { if (mask & ~active_) restartAt_ = true; active_ = mask; }
    uint8_t active() const { return active_; }
    // The stems' level against our decode (OverCue's loudness policy puts
    // them lower): original - gain * stem takes a stem out.
    float gain() const { return gain_; }
    void check_pages(bool on) { checkPages_ = on; }   // before open(): see RoleReader::check_pages
    // Time in feed (FLAC, checks) and pull (rate conversion), for the console.
    int64_t usFeed = 0, usPull = 0;
    int32_t offset() const { return offset_; }  // stem = track frame + offset (track frames)
    float match() const { return ncc_; }        // the alignment's correlation
    // Stems for track frames [frame, frame + n): 6 int16 a frame (drums L R,
    // vocal L R, harmonics L R). False if any isn't in the window.
    bool get(size_t frame, int16_t *out, size_t n) const;

    // One role from page to track-rate frames, streaming.
    struct Conv {
        stems::RoleReader r;
        uint32_t page = 0;                      // the next page to decode
        bool ended = false;                     // every page is in
        bool decoding = false;                  // a page is part decoded into pg
        std::vector<int16_t> pg;                // that page
        std::vector<int16_t> src;               // source frames from srcBase (stereo)
        int64_t srcBase = 0;
        std::vector<int16_t> mid;               // 48 kHz frames (or the source as is) from midBase
        int64_t midBase = 0;
        bool dec = false;                       // halve the rate
        double ratio = 1;                       // mid frames a track frame
        int64_t t = 0;                          // the next track frame out
        int32_t offset = 0;
        void reset(int64_t t0, int32_t off);
        bool feed(std::string &err);            // a FLAC frame more of the next page; false on error
        // Up to `max` track frames into out (stride int16s apart); stops
        // where it needs a page (then needs() is true).
        int pull(int16_t *out, int stride, int max);
        bool needs = false;
    private:
        void makeMid(int64_t upTo);             // mid frames up to (not incl.) upTo, as src allows
        bool midAt(int64_t j, int16_t &l, int16_t &r) const;
    };

private:
    void restart(size_t at);
    bool alignStep(const TrackStream &track);

    int16_t *ring_ = nullptr;                   // 6 int16 a frame
    size_t cap_ = 0;
    Conv conv_[stems::kStems];
    Conv full_;                                 // the full mix, for alignment
    State state_ = kNone;
    std::string err_;
    uint32_t trackRate_ = 0;
    int32_t offset_ = 0;
    float ncc_ = 0, gain_ = 1;
    uint8_t active_ = 0;
    bool restartAt_ = false;
    size_t lead_ = 0;
    bool checkPages_ = true;                           // where a restart starts, ahead of the playhead
    size_t winStart_ = 0, winEnd_ = 0;

    // Alignment, a step at a time.
    int aPhase_ = 0, aWin_ = 0, aWins_ = 0;
    size_t aAt_[2] = {};
    int32_t aLag_[2] = {};
    float aGain_[2] = {}, aBestGain_ = 1;
    float aNcc_[2] = {};
    size_t aW_ = 0, aL_ = 0;
    std::vector<float> aA_, aB_, aA8_, aB8_;    // ours, the full mix, both at 1/8
    size_t aBn_ = 0;                            // full-mix frames in so far
    int aC_ = 0, aBestC_ = 0, aFineLag_ = 0;
    double aBest_ = -2;
};
