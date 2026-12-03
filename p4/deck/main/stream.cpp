// SPDX-FileCopyrightText: 2026 Dan Newcome
// SPDX-License-Identifier: GPL-3.0-or-later
#include "stream.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "mp3.h"            // backspin-dj/mpeg-decoders

static const char* TAG = "stream";

static constexpr size_t kChunk = 2304;   // frames per refill (2 MP3 frames; 9 KB stereo)
static int16_t s_bounce[kChunk * 2];     // internal RAM: fast SD DMA

static uint32_t u32(const uint8_t* p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static uint16_t u16(const uint8_t* p) { return p[0] | p[1] << 8; }

// --- WAV: 16-bit PCM, read straight from the file ---------------------------
namespace {

struct WavSource : TrackStream::Source {
    FILE* f = nullptr;
    long  dataOffset = 0;
    ~WavSource() override { if (f) fclose(f); }

    bool open(const char* path)
    {
        f = fopen(path, "rb");
        if (!f) return false;
        uint8_t hdr[12];
        if (fread(hdr, 1, 12, f) != 12 || memcmp(hdr, "RIFF", 4) || memcmp(hdr + 8, "WAVE", 4)) {
            ESP_LOGE(TAG, "not a WAV file"); return false;
        }
        uint16_t format = 0, bits = 0;
        uint32_t dataBytes = 0;
        bool haveFmt = false, haveData = false;
        while (!haveData) {
            uint8_t ch[8];
            if (fread(ch, 1, 8, f) != 8) break;
            const uint32_t len = u32(ch + 4);
            if (!memcmp(ch, "fmt ", 4)) {
                uint8_t fmt[40] = {};
                const size_t n = len < sizeof fmt ? len : sizeof fmt;
                if (fread(fmt, 1, n, f) != n) break;
                if (len > n) fseek(f, len - n, SEEK_CUR);
                format = u16(fmt); channels = u16(fmt + 2); rate = u32(fmt + 4); bits = u16(fmt + 14);
                if (format == 0xFFFE && len >= 26) format = u16(fmt + 24);  // WAVE_FORMAT_EXTENSIBLE
                haveFmt = true;
            } else if (!memcmp(ch, "data", 4)) {
                dataBytes = len;
                haveData = true;
            } else {
                fseek(f, len + (len & 1), SEEK_CUR);
            }
        }
        if (!haveFmt || !haveData || format != 1 || bits != 16 || channels < 1 || channels > 2) {
            ESP_LOGE(TAG, "need 16-bit PCM mono/stereo (fmt=%u bits=%u ch=%u)", format, bits, channels);
            return false;
        }
        dataOffset = ftell(f);
        frames = dataBytes / (channels * 2);
        return true;
    }
    bool seek(size_t frame) override { return fseek(f, dataOffset + (long)frame * channels * 2, SEEK_SET) == 0; }
    size_t read(int16_t* out, size_t n) override { return fread(out, channels * 2, n, f); }
};

// --- MP3: backspin-dj/mpeg-decoders, sample-accurate seek via a frame index --
// The decoder takes one Layer III frame at a time; this is the rest of what
// minimp3_ex did for us, kept to its numbers so rekordbox's grids still land
// on the same samples: the ID3v2 tag skipped, a Xing/Info first frame
// skipped (its LAME delay + 529 trimmed from the start, its padding - 529
// from the end), seeks starting 2 frames early and further back until 511
// bytes of bit reservoir are behind the target, their output discarded.
struct Mp3Source : TrackStream::Source {
    static constexpr uint32_t kBuf = 16 * 1024;     // file window: one read per refill
    FILE* f = nullptr;
    uint8_t* buf = nullptr;                          // kBuf + guard
    uint32_t bufAt = 0, bufLen = 0;                  // file offset and bytes in buf
    uint32_t fileSize = 0;
    uint32_t* idx = nullptr;                         // file offset of each audio frame
    uint32_t nFrames = 0, spf = 1152;                // frames, samples per frame
    uint32_t delay = 0;                              // decoded samples trimmed from the start
    mpeg_mp3_state* st = nullptr;
    mpeg_mp3_scratch* scr = nullptr;
    float pl[MPEG_MP3_MAX_FRAME_SAMPLES], pr[MPEG_MP3_MAX_FRAME_SAMPLES];
    uint32_t next = 0;                               // next frame to decode
    uint64_t skip = 0;                               // decoded samples still to drop
    uint32_t have = 0, used = 0;                     // samples in pl/pr, taken of them
    uint64_t out = 0;                                // frames given out since the seek target 0

    ~Mp3Source() override
    {
        free(idx); free(buf); free(st); free(scr);
        if (f) fclose(f);
    }

    // At least `need` bytes from file offset `at` in buf (fewer at the end).
    const uint8_t* window(uint32_t at, uint32_t need, uint32_t& got)
    {
        if (at < bufAt || at + need > bufAt + bufLen) {
            if (fseek(f, (long)at, SEEK_SET)) { got = 0; return nullptr; }
            bufAt = at;
            bufLen = (uint32_t)fread(buf, 1, kBuf, f);
        }
        got = bufAt + bufLen - at;
        return got ? buf + (at - bufAt) : nullptr;
    }

    // A Layer III header: its frame length in bytes, 0 if it isn't one.
    static uint32_t frameLen(const uint8_t* h, uint32_t* hz = nullptr, uint32_t* samples = nullptr, uint32_t* side = nullptr)
    {
        if (h[0] != 0xFF || (h[1] & 0xE0) != 0xE0) return 0;
        const int ver = h[1] >> 3 & 3, layer = h[1] >> 1 & 3, bri = h[2] >> 4, sri = h[2] >> 2 & 3;
        if (ver == 1 || layer != 1 || bri == 0 || bri == 15 || sri == 3) return 0;
        static const uint16_t br1[15] = {0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320};
        static const uint16_t br2[15] = {0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160};
        static const uint32_t sr[3] = {44100, 48000, 32000};
        const bool m1 = ver == 3;
        const uint32_t rate = sr[sri] >> (m1 ? 0 : ver == 2 ? 1 : 2);
        const uint32_t kbps = m1 ? br1[bri] : br2[bri];
        const uint32_t ns = m1 ? 1152 : 576;
        if (hz) *hz = rate;
        if (samples) *samples = ns;
        if (side) { const bool mono = (h[3] >> 6) == 3; *side = m1 ? (mono ? 17 : 32) : (mono ? 9 : 17); }
        return ns / 8 * kbps * 1000 / rate + (h[2] >> 1 & 1);
    }

    // The Xing/Info tag in the first frame: -1 none, else LAME delay/padding (0 if none).
    static bool vbrTag(const uint8_t* fr, uint32_t len, uint32_t side, int& dly, int& pad)
    {
        uint32_t o = 4 + side + ((fr[1] & 1) ? 0 : 2);
        if (o + 8 > len || (memcmp(fr + o, "Xing", 4) && memcmp(fr + o, "Info", 4))) return false;
        const uint8_t flags = fr[o + 7];
        dly = pad = 0;
        o += 8;
        if (flags & 1) o += 4;
        if (flags & 2) o += 4;
        if (flags & 4) o += 100;
        if (flags & 8) o += 4;
        if (o + 36 <= len && fr[o]) {
            const uint8_t* t = fr + o + 21;
            dly = ((t[0] << 4) | (t[1] >> 4)) + 529;
            pad = (((t[1] & 0xF) << 8) | t[2]) - 529;
        }
        return true;
    }

    bool open(const char* path)
    {
        f = fopen(path, "rb");
        if (!f) return false;
        buf = (uint8_t*)malloc(kBuf + 16);
        st = (mpeg_mp3_state*)malloc(sizeof *st);
        scr = (mpeg_mp3_scratch*)malloc(sizeof *scr);
        if (!buf || !st || !scr) return false;
        fseek(f, 0, SEEK_END); fileSize = (uint32_t)ftell(f);
        const int64_t t0 = esp_timer_get_time();
        uint32_t got, at = 0;
        const uint8_t* p = window(0, 10, got);
        if (p && got >= 10 && !memcmp(p, "ID3", 3))         // ID3v2: syncsafe size, then a footer if flagged
            at = 10 + ((p[6] & 0x7F) << 21 | (p[7] & 0x7F) << 14 | (p[8] & 0x7F) << 7 | (p[9] & 0x7F)) + ((p[5] & 0x10) ? 10 : 0);
        // The index: every frame's offset, resyncing past junk. The first is
        // the one whose successor is a header too.
        uint32_t cap = 0, hz = 0, side = 0, ns = 0;
        int dly = 0, pad = 0;
        bool first = true, tag = false;
        while (at + 4 <= fileSize) {
            p = window(at, 4, got);
            if (!p || got < 4) break;
            uint32_t fhz, fns, fside;
            const uint32_t len = frameLen(p, &fhz, &fns, &fside);
            if (!len || (!first && (fhz != hz || fns != ns))) { at++; continue; }
            if (first) {
                const uint8_t* q = window(at, len + 4, got);
                if (!q) break;
                if (got >= len + 4 && !frameLen(q + len)) { at++; continue; }   // a false sync
                hz = fhz; ns = fns; side = fside; first = false;
                tag = got >= len && vbrTag(q, len, side, dly, pad);
                if (tag) { at += len; continue; }            // the tag frame carries no audio
            }
            if (nFrames == cap) {
                cap = cap ? cap * 2 : 8192;
                uint32_t* n = (uint32_t*)realloc(idx, cap * sizeof *idx);
                if (!n) return false;
                idx = n;
            }
            idx[nFrames++] = at;
            at += len;
        }
        if (!nFrames) { ESP_LOGE(TAG, "not a decodable MP3"); return false; }
        spf = ns;
        rate = hz;
        // The channels as the decoder sees them (a header's mode, decoded).
        mpeg_mp3_init(st);
        mpeg_mp3_frame_info info;
        p = window(idx[0], MPEG_MP3_MAX_PAYLOAD_BYTES, got);
        mpeg_mp3_decode_planar(st, scr, p, got, nullptr, nullptr, &info);
        channels = info.channels == 1 ? 1 : 2;
        uint64_t total = (uint64_t)nFrames * spf;
        if (tag) {
            delay = dly > 0 ? (uint32_t)dly : 0;
            total = total > delay ? total - delay : 0;
            if (pad > 0 && total >= (uint64_t)pad) total -= (uint32_t)pad;
        }
        frames = (size_t)total;
        ESP_LOGI(TAG, "indexed %u frames in %.2f s, %u Hz", (unsigned)nFrames, (esp_timer_get_time() - t0) / 1e6, (unsigned)rate);
        return seek(0);
    }

    bool seek(size_t frame) override
    {
        const uint64_t pos = (uint64_t)frame + delay;         // in decoded samples
        uint32_t i = (uint32_t)(pos / spf);
        if (i >= nFrames) i = nFrames ? nFrames - 1 : 0;
        uint32_t start = i > 2 ? i - 2 : 0;
        for (int fill = 511; start && fill > 0; start--) {     // the reservoir behind it
            uint32_t got, side = 0;
            const uint8_t* h = window(idx[start - 1], 4, got);
            if (!h || got < 4) break;
            const uint32_t len = frameLen(h, nullptr, nullptr, &side);
            if (!len) break;
            fill -= (int)len - 4 - (int)side - ((h[1] & 1) ? 0 : 2);
        }
        mpeg_mp3_init(st);
        next = start;
        skip = pos - (uint64_t)start * spf;
        have = used = 0;
        out = frame;
        return true;
    }

    static int16_t s16(float v)
    {
        float x = v * 32768.0f;
        if (x >= 32767.0f) return 32767;
        if (x <= -32768.0f) return -32768;
        return (int16_t)(x >= 0 ? x + 0.5f : x - 0.5f);
    }

    size_t read(int16_t* dst, size_t n) override
    {
        size_t done = 0;
        while (done < n && out < frames) {
            if (used == have) {
                if (next >= nFrames) break;
                uint32_t got;
                const uint8_t* p = window(idx[next], MPEG_MP3_MAX_PAYLOAD_BYTES, got);
                if (!p) break;
                mpeg_mp3_frame_info info;
                have = mpeg_mp3_decode_planar(st, scr, p, got, pl, pr, &info);
                used = 0;
                next++;
                if (!have) have = spf, memset(pl, 0, sizeof pl), memset(pr, 0, sizeof pr);   // keep time
                if (skip) { const uint32_t k = skip < have ? (uint32_t)skip : have; used = k; skip -= k; }
                continue;
            }
            size_t k = have - used;
            if (k > n - done) k = n - done;
            if (k > frames - out) k = (size_t)(frames - out);
            for (size_t j = 0; j < k; j++) {
                if (channels == 2) { dst[2 * (done + j)] = s16(pl[used + j]); dst[2 * (done + j) + 1] = s16(pr[used + j]); }
                else dst[done + j] = s16(pl[used + j]);
            }
            used += (uint32_t)k; done += k; out += k;
        }
        return done;
    }
};

} // namespace

// --- window ------------------------------------------------------------------

bool TrackStream::begin(size_t windowBytes)
{
    cap_ = windowBytes / 4;
    ring_ = (int16_t*)heap_caps_malloc(cap_ * 4, MALLOC_CAP_SPIRAM);
    if (!ring_) { ESP_LOGE(TAG, "can't allocate %u KB window in PSRAM", (unsigned)(windowBytes / 1024)); return false; }
    // Peaks for up to 30 min at 48 kHz (~660 KB); longer tracks just lose
    // the waveform past that point.
    peakCap_ = 30 * 60 * 48000 / kPeakFrames;
    peaks_ = (uint8_t*)heap_caps_calloc(peakCap_, 1, MALLOC_CAP_SPIRAM);
    if (!peaks_) peakCap_ = 0;
    ESP_LOGI(TAG, "window %.1f MB = %.0f s at 44.1 kHz", windowBytes / 1048576.0, cap_ / 44100.0);
    return true;
}

void TrackStream::close()
{
    open_ = false;
    delete src_;
    src_ = nullptr;
    winStart_ = winEnd_ = playhead_ = 0;
    frames_ = 0;
    peakBins_ = 0;
}

void TrackStream::detach()
{
    delete src_;
    src_ = nullptr;
}

bool TrackStream::open(const char* path)
{
    close();
    if (!ring_) return false;
    const char* dot = strrchr(path, '.');
    Source* src = nullptr;
    if (dot && !strcasecmp(dot, ".mp3")) {
        auto* m = new Mp3Source;
        if (m->open(path)) src = m; else delete m;
    } else {
        auto* w = new WavSource;
        if (w->open(path)) src = w; else delete w;
    }
    if (!src) { ESP_LOGE(TAG, "can't play %s", path); return false; }

    src_ = src;
    rate_ = src->rate;
    frames_ = src->frames;
    srcPos_ = 0;
    const char* base = strrchr(path, '/');
    snprintf(name_, sizeof name_, "%s", base ? base + 1 : path);
    winStart_ = winEnd_ = playhead_ = 0;
    size_t bins = frames_ / kPeakFrames + 1;
    if (bins > peakCap_) bins = peakCap_;
    if (bins) memset(peaks_, 0, bins);
    peakBins_ = bins;
    open_ = true;
    ESP_LOGI(TAG, "%s: %u Hz %s, %.1f s", name_, (unsigned)rate_, src->channels == 2 ? "stereo" : "mono", seconds());
    return true;
}

bool TrackStream::service()
{
    if (!open_ || !src_) return false;   // closed, or detached (source gone)
    const size_t behind = cap_ * 35 / 100;   // keep ~25 s back for cue / jog
    const size_t ph = playhead_;

    // Playhead left the window (seek / cue far away): restart it there.
    if (ph < winStart_ || ph > winEnd_ + kChunk) {
        const size_t start = ph > 2048 ? ph - 2048 : 0;
        winEnd_ = start;     // publish "empty" before moving the start
        winStart_ = start;
    }

    size_t end = ph + (cap_ - behind);
    if (end > frames_) end = frames_;
    const size_t we = winEnd_;
    if (we >= end) return false;
    size_t n = end - we;
    if (n > kChunk) n = kChunk;

    // Free ring space by dropping the oldest frames first, so a reader never
    // accepts a slot that's about to be overwritten.
    if (we + n - winStart_ > cap_) winStart_ = we + n - cap_;

    if (srcPos_ != we) {
        if (!src_->seek(we)) { ESP_LOGE(TAG, "seek to %u failed", (unsigned)we); return false; }
        srcPos_ = we;
    }
    const size_t got = src_->read(s_bounce, n);
    srcPos_ += got;
    if (got == 0) { frames_ = we; return false; }  // shorter than the header said

    const uint16_t ch = src_->channels;
    const size_t bins = peakBins_;
    for (size_t i = 0; i < got; i++) {
        int16_t* dst = ring_ + ((we + i) % cap_) * 2;
        if (ch == 2) { dst[0] = s_bounce[2 * i]; dst[1] = s_bounce[2 * i + 1]; }
        else         { dst[0] = dst[1] = s_bounce[i]; }
        // Waveform peak for this frame's bin (max-merge, so re-decoding the
        // same region after a seek is harmless).
        const int a = abs(dst[0]) > abs(dst[1]) ? abs(dst[0]) : abs(dst[1]);
        const uint8_t v = a >= 32640 ? 255 : (uint8_t)(a >> 7);
        const size_t bin = (we + i) / kPeakFrames;
        if (bin < bins && v > peaks_[bin]) peaks_[bin] = v;
    }
    winEnd_ = we + got;
    return true;
}

bool TrackStream::get(size_t frame, int16_t* lr, size_t n) const
{
    if (frame < winStart_ || frame + n > winEnd_) return false;
    for (size_t i = 0; i < n; i++) {
        const int16_t* src = ring_ + ((frame + i) % cap_) * 2;
        lr[2 * i] = src[0];
        lr[2 * i + 1] = src[1];
    }
    return true;
}
