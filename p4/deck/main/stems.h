// SPDX-FileCopyrightText: 2026 Dan Newcome
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Stems that OverCue Desktop prepared on a rekordbox stick (CDJMODS/), read
// for playback: the open, MIT-licensed format at
// https://github.com/OverCue-gg/overcue-stems-format (FORMAT.md), as
// freedj-3000's crates/stems reads it (the reference for every check here).
//
//   /CDJMODS/index-v2/current            which generation, how many hash bits
//   /CDJMODS/index-v2/<gen>/1/XX/XX/XX.IDX   a bucket: records keyed by track ID
//   /CDJMODS/index.json                  (older sticks) every track at once
//   /CDJMODS/stems/<bundle>/stems-sidecar-<role>.s16le.pgz
//
// A role file is a header, a page table and pages: each page FLAC (96 kHz:
// OVPGZ003, 44.1 kHz: OVPGZ004) of 16-bit stereo, 128 KiB expanded. Every
// table and page is checked against its SHA-256 before it is used; a check
// that fails is an error, never a guess. Nothing writes to the stick.
// Plain C++ and stdio: builds on the PC too, for testing.
#include <stdint.h>
#include <stdio.h>
#include <string>
#include <vector>

namespace stems {

enum Role { kDrums = 0, kVocal = 1, kHarmonics = 2, kFullMix = 3 };
constexpr int kStems = 3;                      // drums, vocal, harmonics: they sum to the track
constexpr uint32_t kPageBytes = 131072;
constexpr uint32_t kMaxPages = 4096;

const char *role_name(int r);                  // "drums", "vocal", "harmonics", "full-mix"

// One track's binding: where its stems are and what they hash to.
struct Entry {
    std::string bundle;                        // 16 hex: /CDJMODS/stems/<bundle>/
    uint64_t frames = 0;                       // stereo frames per role, at sample_rate
    uint32_t sample_rate = 96000;
    uint8_t table_sha[4][32], pcm_sha[4][32];  // per Role
};

// The entry for rekordbox track `id` (Device Library) on the stick at `root`
// ("/usb"): index-v2 if the stick has one, else index.json (if not too
// large to read). False with `err` empty: no stems for it; with `err` set:
// the index is damaged (and nothing is used).
bool lookup(const char *root, uint32_t id, Entry &e, std::string &err);
extern std::string note;                       // why the last lookup found nothing

// A role file whose header and page table check out against the entry.
// Pages are read, decoded and checked one at a time.
// A page read the platform can run in the background (the XDJ: the stick by
// DMA while the main loop draws), or none (the default: 16 KB a step by
// fread). begin: 1 started, 0 busy (another read: try again), -1 can't
// (read it by fread); the bytes land at dst + skip (dst word-aligned, room
// for n + 1024). poll: 1 running, 0 done, -1 failed.
struct BgRead {
    virtual int begin(FILE *f, uint32_t off, uint32_t n, uint8_t *dst, uint32_t &skip) = 0;
    virtual int poll() = 0;
protected:
    ~BgRead() = default;                        // (none is deleted through it; no atexit on the deck)
};
void set_bg_read(BgRead *r);

class RoleReader {
public:
    ~RoleReader();
    bool open(const char *root, const Entry &e, int role, std::string &err);
    void close();
    uint32_t pages() const { return static_cast<uint32_t>(pages_.size()); }
    uint32_t rate() const { return rate_; }
    uint64_t frames() const { return frames_; }
    // Page `i` into `lr` (interleaved stereo, kPageBytes / 4 frames of room):
    // its frame count, or -1 (with `err`) if it fails to read, decode or check.
    int page(uint32_t i, int16_t *lr, std::string &err);
    // The same a FLAC frame at a time, for callers that must not stall:
    // start(i) reads the page; each step() decodes one more frame of it into
    // `lr` (the page's frames from 0): 1 = more to come, 0 = the page is
    // whole and checked (got() frames), -1 = it failed (err).
    bool start(uint32_t i, std::string &err);
    // The same in steps, for a caller that can't stop for a whole page's
    // read (50 KB off a stick: 37 ms on the XDJ): 16 KB a call, 1 = more,
    // 0 = read and started (as start()), -1 = failed.
    int startStep(uint32_t i, std::string &err);
    void abandonStep() { rd_ = 0; if (bg_) drain_ = true; }   // a part-read page not wanted after all
    int step(int16_t *lr, std::string &err);
    uint32_t got() const { return got_; }
    // After start(): the page's FLAC frames (past its metadata), its
    // STREAMINFO body (34 bytes) and the frames it holds, for a decoder
    // elsewhere (StemOffload).
    const uint8_t *frames(uint32_t &n) const { n = pages_[cur_].compressed - at_; return buf_.data() + at_; }
    const uint8_t *streaminfo() const { return buf_.data() + 8; }
    uint32_t want() const { return want_; }
    // Check each page's PCM against its SHA-256 (on by default). Off, a
    // page still has every FLAC frame's CRC-16 checked by the decoder: for
    // a player that can't spare the hashing (the XDJ: most of a page's time).
    void check_pages(bool on) { check_ = on; }

private:
    struct Page { uint64_t offset; uint32_t compressed, expanded; uint8_t sha[32]; };
    FILE *f_ = nullptr;
    uint32_t rd_ = 0;                          // startStep: bytes of the page read so far
    bool bg_ = false, drain_ = false;          // a background read of ours running; not wanted any more
    uint32_t bgSkip_ = 0;
    bool parse(uint32_t i, std::string &err);  // start()'s checks, on the page read into buf_
    std::string path_;
    uint32_t rate_ = 0;
    uint64_t frames_ = 0;
    std::vector<Page> pages_;
    std::vector<uint8_t> buf_;                 // a page's compressed bytes
    // The page in progress (start/step).
    uint32_t cur_ = 0, at_ = 0, got_ = 0, want_ = 0;
    bool check_ = true;
    alignas(8) uint8_t si_[24];                // its lossless_flac_stream_info
    alignas(8) uint8_t sha_[112];              // its SHA-256 so far
};

// SHA-256, exposed for tests.
void sha256(const uint8_t *data, size_t len, uint8_t out[32]);

} // namespace stems
