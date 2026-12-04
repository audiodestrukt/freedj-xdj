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

// A role file whose header and page table check out against the entry.
// Pages are read, decoded and checked one at a time.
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

private:
    struct Page { uint64_t offset; uint32_t compressed, expanded; uint8_t sha[32]; };
    FILE *f_ = nullptr;
    std::string path_;
    uint32_t rate_ = 0;
    uint64_t frames_ = 0;
    std::vector<Page> pages_;
    std::vector<uint8_t> buf_;                 // a page's compressed bytes
};

// SHA-256, exposed for tests.
void sha256(const uint8_t *data, size_t len, uint8_t out[32]);

} // namespace stems
