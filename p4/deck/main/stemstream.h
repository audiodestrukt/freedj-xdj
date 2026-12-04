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

// Something that decodes the stems' pages in our place (the XDJ's DSP:
// cdj2000/main/dsp_c6747.cpp; the job is dsp/stems/shared.h's): a role's
// page in, its frames at the mid rate (halved from 96 kHz, or as they are)
// out, the halving's history kept across a role's pages until a reset.
struct StemOffload {
    enum { kReset = 1, kLast = 2, kHalve = 4, kDirect = 8 };
    // Direct: the drums, vocal and harmonics go on to the track's rate there
    // and stay there (the XDJ's render engine mixes them): post()'s t0 and
    // offset place them, poll()'s outFirst is then the next track frame made.
    virtual bool direct() const { return false; }
    virtual void write(int role, uint32_t at, const uint8_t *p, uint32_t n) = 0;   // into the role's page buffer
    virtual void post(int role, const uint8_t *streaminfo, uint32_t len, uint32_t pageFrames, uint32_t flags,
                      int32_t srcBase, int32_t outFirst, int32_t t0, int32_t offset, uint32_t midRate, uint32_t trackRate) = 0;
    virtual int poll(int role, int32_t &outFirst, uint32_t &outCount, uint32_t &err) = 0;   // 1 done, 0 not yet, -1 failed
    virtual void read(int role, uint32_t from, int16_t *lr, uint32_t frames) = 0;
};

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
    size_t made = 0;                            // stem frames made (for the console)
    // Which stems to make (bit per stem). None: no work at all.
    void setActive(uint8_t mask) { active_ = mask; }
    // Pages decoded elsewhere (before open()); null: here.
    void setOffload(StemOffload *o) { offload_ = o; }
    bool offloaded() const { return offload_ != nullptr; }
    // The rate-halving filter's 16 odd taps in Q14 (the centre one is 0.5),
    // for a DSP that does the same work (cdj2000/dsp/stems/main.c).
    static void halfbandQ14(int32_t out[16]);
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
    // vocal L R, harmonics L R), of which those in `mask` are good. False if
    // any of those isn't in its window.
    bool get(size_t frame, int16_t *out, size_t n, uint8_t mask) const;
    bool has(uint8_t mask, size_t frame, size_t n) const;   // the same, without the copy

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
        // Decoded elsewhere: the page's stage (0 to read it, 1 being
        // written, 2 to post, 3 posted, 4 its output being read back).
        StemOffload *off = nullptr;
        int role = 0;
        bool direct = false;                    // made into the offload's ring (StemOffload::direct)
        uint32_t midRate = 0, trackRate = 0;
        int ostage = 0;
        uint32_t oat = 0, olen = 0, ocount = 0, oread = 0;
        int32_t ofirst = 0;
        bool oreset = true, ostale = false;
        bool waiting = false;                   // the last feed() found the job not done
    private:
        bool feedOff(std::string &err);
        void makeMid(int64_t upTo);             // mid frames up to (not incl.) upTo, as src allows
        bool midAt(int64_t j, int16_t &l, int16_t &r) const;
    };

private:
    void restart(size_t at);
    void restartRole(int r, size_t at);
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
    bool checkPages_ = true;
    StemOffload *offload_ = nullptr;
    size_t lead_[stems::kStems] = {};          // where a restart starts, ahead of the playhead
    size_t ws_[stems::kStems] = {}, we_[stems::kStems] = {};   // each stem's window: [ws, we)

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
