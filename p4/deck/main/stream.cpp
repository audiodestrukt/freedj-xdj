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
extern "C" {                 // lossless-decoders: FLAC (the stems' decoder too), a C header
#define _Static_assert static_assert
#include "lossless_flac.h"
#undef _Static_assert
}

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
    uint32_t* idx = nullptr;                         // file offset of each audio frame, as far as indexed
    uint32_t nFrames = 0, idxCap = 0, spf = 1152;    // frames indexed, idx's room, samples per frame
    uint32_t scanAt = 0;                             // where the index walk goes on
    bool complete = false;                           // the walk reached the end
    uint32_t hz = 0, ns = 0;                         // the stream's rate and frame size, from the first frame
    int tagDly = 0, tagPad = 0;
    bool tag = false;
    bool pendingSeek = false;                        // a seek past the index, waiting for it
    uint64_t seekPos = 0;
    uint8_t* sbuf = nullptr;                         // the walk's own file window (decoding keeps buf)
    uint32_t sbufAt = 0, sbufLen = 0;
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
        free(idx); free(buf); free(sbuf); free(st); free(scr);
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

    // The same for the index walk, in its own buffer.
    const uint8_t* swindow(uint32_t at, uint32_t need, uint32_t& got)
    {
        if (at < sbufAt || at + need > sbufAt + sbufLen) {
            if (fseek(f, (long)at, SEEK_SET)) { got = 0; return nullptr; }
            sbufAt = at;
            sbufLen = (uint32_t)fread(sbuf, 1, kBuf, f);
        }
        got = sbufAt + sbufLen - at;
        return got ? sbuf + (at - sbufAt) : nullptr;
    }

    // Walk on through the frame headers, resyncing past junk, until
    // `upTo` frames are indexed or `bytes` of the file have been walked.
    // At the end of the file the index is complete and the length exact.
    void indexMore(uint32_t upTo, uint32_t bytes)
    {
        const uint32_t stop = scanAt + bytes;
        while (!complete && nFrames < upTo && scanAt < stop) {
            uint32_t got;
            const uint8_t* p = scanAt + 4 <= fileSize ? swindow(scanAt, 4, got) : nullptr;
            if (!p || got < 4) { finish(); return; }
            uint32_t fhz, fns;
            const uint32_t len = frameLen(p, &fhz, &fns);
            if (!len || fhz != hz || fns != ns) { scanAt++; continue; }
            if (nFrames == idxCap) {
                const uint32_t cap = idxCap ? idxCap * 2 : 8192;
                uint32_t* n = (uint32_t*)realloc(idx, cap * sizeof *idx);
                if (!n) { finish(); return; }
                idx = n; idxCap = cap;
            }
            idx[nFrames++] = scanAt;
            scanAt += len;
        }
        if (scanAt + 4 > fileSize) finish();
    }

    void finish()
    {
        complete = true;
        frames = (size_t)lengthOf(nFrames);
        ESP_LOGI(TAG, "indexed %u frames, %u Hz", (unsigned)nFrames, (unsigned)rate);
    }

    // Decoded samples of `n` frames, less the encoder's delay and padding.
    uint64_t lengthOf(uint64_t n) const
    {
        uint64_t total = n * spf;
        if (tag) {
            total = total > delay ? total - delay : 0;
            if (tagPad > 0 && total >= (uint64_t)tagPad) total -= (uint32_t)tagPad;
        }
        return total;
    }

    bool pending() const override { return pendingSeek || (!complete && next >= nFrames); }
    bool fresh = true;                               // the decoder starts again (a seek)

    // Whole frames from `next` to the offload: their bytes, from the first's
    // start to the last's plus a frame's worth (the decoder looks past a
    // frame), and its decoder runs on from the last job unless fresh.
    long offload(TrackOffload* o, size_t first, size_t want, bool reset) override
    {
        static uint8_t bytes[TrackOffload::kInBytes];
        settle();
        if (pendingSeek || out >= frames) return -1;
        if (next + TrackOffload::kMaxFrames >= nFrames && !complete) indexMore(next + TrackOffload::kMaxFrames + 2, 64 * 1024);
        if (next >= nFrames) return -1;
        const uint32_t b0 = idx[next];
        uint32_t k = 0, end = b0;
        const uint32_t room = TrackOffload::kInBytes - 16;
        while (k < TrackOffload::kMaxFrames && next + k < nFrames && (uint64_t)k * spf < want + spf) {
            uint32_t e = idx[next + k] + MPEG_MP3_MAX_PAYLOAD_BYTES;
            if (e > fileSize) e = fileSize;
            if (e - b0 > room) break;
            end = e; k++;
        }
        if (!k) return -1;
        for (uint32_t at = b0; at < end;) {
            uint32_t got;
            const uint8_t* p = window(at, end - at < kBuf ? end - at : kBuf, got);
            if (!p || !got) return -1;
            if (got > end - at) got = end - at;
            memcpy(bytes + (at - b0), p, got);
            at += got;
        }
        uint32_t offs[TrackOffload::kMaxFrames];
        for (uint32_t i = 0; i < k; i++) offs[i] = idx[next + i] - b0;
        const uint64_t samples = (uint64_t)k * spf;
        const uint32_t sk = (uint32_t)(skip < samples ? skip : samples);
        uint64_t count = samples - sk;
        if (count > frames - out) count = frames - out;
        o->write(bytes, end - b0);
        o->post(TrackOffload::kMp3 | (channels == 1 ? TrackOffload::kMono : 0) | (reset || fresh ? TrackOffload::kReset : 0),
                offs, k, end - b0, sk, first, (uint32_t)count, spf);
        fresh = false;
        skip -= sk; next += k; out += count;
        return (long)count;
    }
    bool background() override { if (complete) return false; indexMore(UINT32_MAX, 64 * 1024); return true; }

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

    // The Xing/Info tag in the first frame: false if none, else LAME
    // delay/padding (0 if none) and its audio frame count (0 if none).
    static bool vbrTag(const uint8_t* fr, uint32_t len, uint32_t side, int& dly, int& pad, uint32_t& count)
    {
        uint32_t o = 4 + side + ((fr[1] & 1) ? 0 : 2);
        if (o + 8 > len || (memcmp(fr + o, "Xing", 4) && memcmp(fr + o, "Info", 4))) return false;
        const uint8_t flags = fr[o + 7];
        dly = pad = 0;
        count = 0;
        o += 8;
        if ((flags & 1) && o + 4 <= len) count = (uint32_t)fr[o] << 24 | fr[o + 1] << 16 | fr[o + 2] << 8 | fr[o + 3];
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
        // The first frame (the one whose successor is a header too); the
        // rest of the index is walked later, as playback and seeks need it
        // and in the background (background()), so a track starts at once.
        uint32_t side = 0, count = 0;
        sbuf = (uint8_t*)malloc(kBuf + 16);
        if (!sbuf) return false;
        while (at + 4 <= fileSize) {
            p = window(at, 4, got);
            if (!p || got < 4) break;
            uint32_t fhz, fns, fside;
            const uint32_t len = frameLen(p, &fhz, &fns, &fside);
            if (!len) { at++; continue; }
            const uint8_t* q = window(at, len + 4, got);
            if (!q) break;
            if (got >= len + 4 && !frameLen(q + len)) { at++; continue; }   // a false sync
            hz = fhz; ns = fns; side = fside;
            tag = got >= len && vbrTag(q, len, side, tagDly, tagPad, count);
            if (tag) at += len;                                // the tag frame carries no audio
            break;
        }
        if (!hz) { ESP_LOGE(TAG, "not a decodable MP3"); return false; }
        spf = ns;
        rate = hz;
        scanAt = at;
        delay = tag && tagDly > 0 ? (uint32_t)tagDly : 0;
        indexMore(64, kBuf);                                   // the first frames: enough to start
        if (!nFrames) { ESP_LOGE(TAG, "not a decodable MP3"); return false; }
        // The channels as the decoder sees them (a header's mode, decoded).
        mpeg_mp3_init(st);
        mpeg_mp3_frame_info info;
        p = window(idx[0], MPEG_MP3_MAX_PAYLOAD_BYTES, got);
        mpeg_mp3_decode_planar(st, scr, p, got, nullptr, nullptr, &info);
        channels = info.channels == 1 ? 1 : 2;
        // The length until the walk ends: the tag's frame count (exact), or
        // the file over the first frame's size (constant bitrate: close).
        if (!complete) {
            uint32_t g; const uint8_t* h = window(idx[0], 4, g);
            const uint32_t len0 = h && g >= 4 ? frameLen(h) : 0;
            const uint64_t est = count ? count : len0 ? (fileSize - idx[0]) / len0 : nFrames;
            frames = (size_t)lengthOf(est);
        }
        ESP_LOGI(TAG, "first frames in %.3f s, %u Hz, %s length", (esp_timer_get_time() - t0) / 1e6, (unsigned)rate,
                 complete ? "indexed" : count ? "tagged" : "estimated");
        return seek(0);
    }

    bool seek(size_t frame) override
    {
        pendingSeek = true;
        seekPos = (uint64_t)frame + delay;                    // in decoded samples
        have = used = 0;
        out = frame;
        settle();
        return true;
    }

    // A pending seek, once the index reaches it: walk toward it a bounded
    // stretch a call (reads wait meanwhile, as for a window refill).
    void settle()
    {
        if (!pendingSeek) return;
        const uint64_t pos = seekPos;
        uint32_t i = (uint32_t)(pos / spf);
        if (!complete && i + 1 >= nFrames) { indexMore(i + 2, 256 * 1024); if (!complete && i + 1 >= nFrames) return; }
        pendingSeek = false;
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
        fresh = true;
        next = start;
        skip = pos - (uint64_t)start * spf;
        have = used = 0;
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
        settle();
        if (pendingSeek) return 0;
        while (done < n && out < frames) {
            if (used == have) {
                if (next >= nFrames && !complete) indexMore(next + 8, 64 * 1024);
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

// --- FLAC: lossless-decoders' FLAC (the stems' decoder), frame-exact seek ----
// The frames are found by their headers: each one after the first is the
// next good header (sync, fields, CRC-8) whose first sample is exactly where
// the last frame ended, so a false sync inside a frame's data can't pass.
// A frame decodes on its own: a seek starts at the frame holding the target
// and drops the samples before it, with no pre-roll. Samples are scaled to
// 16 bits (24-bit: rounded); any rate, mono or stereo.
struct FlacSource : TrackStream::Source {
    static constexpr uint32_t kBuf = 64 * 1024;      // file window: one read per refill
    static constexpr uint32_t kMaxBlock = 16384;     // FLAC's subset limit (the DSP's buffers)
    struct Frame { uint32_t off, start; uint32_t block; };
    FILE* f = nullptr;
    uint8_t* buf = nullptr;
    uint32_t bufAt = 0, bufLen = 0;
    uint8_t* sbuf = nullptr;                         // the index walk's own window
    uint32_t sbufAt = 0, sbufLen = 0;
    uint32_t fileSize = 0;
    lossless_flac_stream_info si{};
    uint8_t siRaw[TrackOffload::kFlacInfo] = {};     // STREAMINFO's body, for the DSP
    uint32_t minFrame = 0;                           // STREAMINFO's smallest frame (bytes), 0 if unknown
    uint32_t strategy = 0;                           // 0 fixed, 1 variable block size
    Frame* idx = nullptr;
    uint32_t nFrames = 0, idxCap = 0;
    bool complete = false;                           // the walk reached the last frame
    bool pendingSeek = false;
    uint64_t seekPos = 0;
    uint32_t next = 0;                               // next frame to decode / send
    uint64_t skip = 0;                               // samples of it still to drop
    uint64_t out = 0;                                // frames given out (track frame of the next one)
    int32_t* pl = nullptr;                           // decode here (read(): no offload)
    int32_t* pr = nullptr;
    uint32_t have = 0, used = 0;

    ~FlacSource() override
    {
        free(idx); free(buf); free(sbuf); free(pl); free(pr);
        if (f) fclose(f);
    }

    const uint8_t* fill(uint8_t* b, uint32_t& bAt, uint32_t& bLen, uint32_t at, uint32_t need, uint32_t& got)
    {
        if (at < bAt || at + need > bAt + bLen) {
            if (fseek(f, (long)at, SEEK_SET)) { got = 0; return nullptr; }
            bAt = at;
            bLen = (uint32_t)fread(b, 1, kBuf, f);
        }
        got = bAt + bLen > at ? bAt + bLen - at : 0;
        return got ? b + (at - bAt) : nullptr;
    }
    const uint8_t* window(uint32_t at, uint32_t need, uint32_t& got) { return fill(buf, bufAt, bufLen, at, need, got); }
    const uint8_t* swindow(uint32_t at, uint32_t need, uint32_t& got) { return fill(sbuf, sbufAt, sbufLen, at, need, got); }

    void add(uint32_t at, const lossless_flac_frame_header& h)
    {
        if (nFrames == idxCap) {
            const uint32_t cap = idxCap ? idxCap * 2 : 4096;
            Frame* n = (Frame*)realloc(idx, cap * sizeof *idx);
            if (!n) { finish(); return; }
            idx = n; idxCap = cap;
        }
        idx[nFrames++] = {at, (uint32_t)h.starting_sample, h.block_size};
    }

    // Walk on until `upTo` frames are indexed or `bytes` of the file walked.
    void indexMore(uint32_t upTo, uint32_t bytes)
    {
        uint32_t walked = 0;
        while (!complete && nFrames < upTo && walked < bytes) {
            const Frame& l = idx[nFrames - 1];
            const uint64_t want = (uint64_t)l.start + l.block;
            if (si.total_samples && want >= si.total_samples) { finish(); return; }
            // The next frame starts no sooner than the smallest frame allows.
            uint32_t from = l.off + (minFrame > 16 ? minFrame : 16), found = 0;
            lossless_flac_frame_header h{};
            bool ok = false;
            while (from < fileSize && from - l.off < LOSSLESS_FLAC_MAX_FRAME_BYTES) {
                // At least a header's worth from `from` (to the file's end);
                // swindow hands back all it holds past it, and reads the
                // stick only when the buffer runs out (a whole kBuf asked
                // for re-read 64 KB a frame: ~6x the file, on the SH-4).
                const uint32_t need = fileSize - from < 64 ? fileSize - from : 64;
                uint32_t got;
                const uint8_t* p = swindow(from, need, got);
                if (!p || got < 2) break;
                uint32_t o;
                if (lossless_flac_find_next_header(&si, p, got, 0, got, want, want, strategy, &o, &h) == LOSSLESS_FLAC_OK) {
                    found = from + o; ok = true; break;
                }
                if (from + got >= fileSize || got <= 16) break;   // the file's end
                from += got - 16;                    // a header may straddle the window's end
            }
            if (!ok) { finish(); return; }
            walked += found - l.off;
            add(found, h);
        }
    }

    void finish()
    {
        complete = true;
        if (nFrames) frames = (size_t)idx[nFrames - 1].start + idx[nFrames - 1].block;
        if (si.total_samples && si.total_samples < frames) frames = (size_t)si.total_samples;
        ESP_LOGI(TAG, "indexed %u FLAC frames, %u Hz", (unsigned)nFrames, (unsigned)rate);
    }

    bool open(const char* path)
    {
        f = fopen(path, "rb");
        if (!f) return false;
        buf = (uint8_t*)malloc(kBuf + 16);
        sbuf = (uint8_t*)malloc(kBuf + 16);
        if (!buf || !sbuf) return false;
        fseek(f, 0, SEEK_END); fileSize = (uint32_t)ftell(f);
        uint32_t got, at = 0;
        const uint8_t* p = window(0, 10, got);
        if (p && got >= 10 && !memcmp(p, "ID3", 3))           // a tagger's ID3v2 in front
            at = 10 + ((p[6] & 0x7F) << 21 | (p[7] & 0x7F) << 14 | (p[8] & 0x7F) << 7 | (p[9] & 0x7F)) + ((p[5] & 0x10) ? 10 : 0);
        p = window(at, 4, got);
        if (!p || got < 4 || memcmp(p, "fLaC", 4)) { ESP_LOGE(TAG, "not a FLAC file"); return false; }
        at += 4;
        bool haveInfo = false;
        for (bool last = false; !last;) {                     // the metadata blocks
            p = window(at, 4, got);
            if (!p || got < 4) { ESP_LOGE(TAG, "FLAC metadata cut short"); return false; }
            last = p[0] & 0x80;
            const uint32_t type = p[0] & 0x7F, len = (uint32_t)p[1] << 16 | p[2] << 8 | p[3];
            if (type == 0) {
                p = window(at + 4, 34, got);
                if (!p || got < 34 || len < 34 || lossless_flac_parse_stream_info(p, 34, &si) != LOSSLESS_FLAC_OK) {
                    ESP_LOGE(TAG, "FLAC STREAMINFO rejected"); return false;
                }
                memcpy(siRaw, p, 34);
                minFrame = (uint32_t)p[4] << 16 | p[5] << 8 | p[6];
                haveInfo = true;
            }
            at += 4 + len;
        }
        if (!haveInfo) { ESP_LOGE(TAG, "FLAC without STREAMINFO"); return false; }
        if (si.max_block_size > kMaxBlock) { ESP_LOGE(TAG, "FLAC blocks of %u samples: at most %u", (unsigned)si.max_block_size, (unsigned)kMaxBlock); return false; }
        lossless_flac_frame_header h{};
        uint32_t o;
        p = swindow(at, 16, got);
        if (!p || lossless_flac_find_next_header(&si, p, got, 0, got, 0, 0, LOSSLESS_FLAC_ANY_BLOCKING_STRATEGY, &o, &h) != LOSSLESS_FLAC_OK) {
            ESP_LOGE(TAG, "no FLAC frame after the metadata"); return false;
        }
        strategy = h.blocking_strategy;
        add(at + o, h);
        channels = si.channels == 1 ? 1 : 2;
        rate = si.sample_rate;
        // The length: STREAMINFO's (exact), else an estimate until the walk ends.
        frames = si.total_samples ? (size_t)si.total_samples : (size_t)((uint64_t)(fileSize - at) / (minFrame ? minFrame : 4096) * h.block_size);
        indexMore(64, kBuf);                                  // the first frames: enough to start
        ESP_LOGI(TAG, "FLAC %u Hz, %u bit, %s, block %u", (unsigned)rate, (unsigned)si.bits_per_sample,
                 channels == 2 ? "stereo" : "mono", (unsigned)h.block_size);
        return seek(0);
    }

    bool pending() const override { return pendingSeek || (!complete && next >= nFrames); }
    bool background() override { if (complete) return false; indexMore(UINT32_MAX, 64 * 1024); return true; }

    bool seek(size_t frame) override
    {
        pendingSeek = true;
        seekPos = frame;
        out = frame;
        have = used = 0;
        settle();
        return true;
    }

    // A pending seek, once the index has the frame holding it.
    void settle()
    {
        if (!pendingSeek) return;
        auto reached = [&] { const Frame& l = idx[nFrames - 1]; return (uint64_t)l.start + l.block > seekPos; };
        if (!complete && !reached()) { indexMore(UINT32_MAX, 256 * 1024); if (!complete && !reached()) return; }
        pendingSeek = false;
        uint32_t lo = 0, hi = nFrames;                        // the last frame starting at or before it
        while (hi - lo > 1) { const uint32_t m = (lo + hi) / 2; if (idx[m].start <= seekPos) lo = m; else hi = m; }
        next = lo;
        skip = seekPos > idx[lo].start ? seekPos - idx[lo].start : 0;
        have = used = 0;
    }

    // The frame's end: the next one's start, or the file's.
    bool frameEnd(uint32_t i, uint32_t& e) const
    {
        if (i + 1 < nFrames) { e = idx[i + 1].off; return true; }
        if (complete) { e = fileSize; return true; }
        return false;
    }

    // Whole frames from `next` to the offload, after STREAMINFO.
    long offload(TrackOffload* o, size_t first, size_t want, bool reset) override
    {
        static uint8_t bytes[TrackOffload::kInBytes];
        constexpr uint32_t kHead = TrackOffload::kFlacInfo;
        // The most a job makes: what TrackStream::serviceOff budgets for.
        constexpr uint64_t kMost = (uint64_t)TrackOffload::kMaxFrames * 1152;
        settle();
        if (pendingSeek || out >= frames) return -1;
        if (!complete && next + TrackOffload::kMaxFrames + 1 >= nFrames) indexMore(next + TrackOffload::kMaxFrames + 2, 256 * 1024);
        if (next >= nFrames) return -1;
        const uint32_t b0 = idx[next].off;
        uint32_t k = 0, end = b0;
        uint64_t samples = 0;
        while (k < TrackOffload::kMaxFrames && next + k < nFrames && samples < want + skip) {
            uint32_t e;
            if (!frameEnd(next + k, e)) break;
            if (kHead + (e - b0) > TrackOffload::kInBytes) break;
            if (k && samples + idx[next + k].block > kMost) break;
            end = e; samples += idx[next + k].block; k++;
        }
        if (!k) {
            uint32_t e;
            if (frameEnd(next, e)) ESP_LOGE(TAG, "a FLAC frame of %u bytes: too big to send", (unsigned)(e - b0));
            return -1;
        }
        memcpy(bytes, siRaw, kHead);
        for (uint32_t at = b0; at < end;) {
            uint32_t got;
            const uint8_t* p = window(at, end - at < kBuf ? end - at : kBuf, got);
            if (!p || !got) return -1;
            if (got > end - at) got = end - at;
            memcpy(bytes + kHead + (at - b0), p, got);
            at += got;
        }
        uint32_t offs[TrackOffload::kMaxFrames];
        for (uint32_t i = 0; i < k; i++) offs[i] = kHead + idx[next + i].off - b0;
        const uint32_t sk = (uint32_t)(skip < samples ? skip : samples);
        uint64_t count = samples - sk;
        if (count > frames - out) count = frames - out;
        o->write(bytes, kHead + (end - b0));
        o->post(TrackOffload::kFlac | (channels == 1 ? TrackOffload::kMono : 0) | (reset ? TrackOffload::kReset : 0),
                offs, k, kHead + (end - b0), sk, first, (uint32_t)count, 0);
        skip -= sk; next += k; out += count;
        return (long)count;
    }

    int16_t s16(int32_t v) const
    {
        const int b = si.bits_per_sample;
        if (b > 16) {
            const int s = b - 16;
            v = (v + (1 << (s - 1))) >> s;
            if (v > 32767) v = 32767;
        } else if (b < 16) {
            v <<= 16 - b;
        }
        return (int16_t)v;
    }

    // Decoded here (no offload): a frame at a time.
    size_t read(int16_t* dst, size_t n) override
    {
        size_t done = 0;
        settle();
        if (pendingSeek) return 0;
        if (!pl) {
            pl = (int32_t*)malloc(kMaxBlock * sizeof *pl);
            pr = (int32_t*)malloc(kMaxBlock * sizeof *pr);
            if (!pl || !pr) return 0;
        }
        while (done < n && out < frames) {
            if (used == have) {
                if (!complete && next + 1 >= nFrames) indexMore(next + 8, 256 * 1024);
                uint32_t e;
                if (next >= nFrames || !frameEnd(next, e)) break;
                const uint32_t b0 = idx[next].off;
                uint32_t got;
                const uint8_t* p = window(b0, e - b0, got);
                if (!p) break;
                lossless_flac_frame_info fi{};
                const uint32_t st = lossless_flac_decode_frame(&si, p, got < e - b0 ? got : e - b0, pl, channels == 2 ? pr : nullptr, kMaxBlock, &fi);
                have = idx[next].block;
                if (st != LOSSLESS_FLAC_OK) {                 // keep time
                    memset(pl, 0, have * sizeof *pl); memset(pr, 0, have * sizeof *pr);
                    ESP_LOGE(TAG, "FLAC frame %u: status %u", (unsigned)next, (unsigned)st);
                }
                used = 0;
                next++;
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

// PCM (a WAV): read here, its frames sent as they are.
long TrackStream::Source::offload(TrackOffload* o, size_t first, size_t n, bool reset)
{
    static int16_t pcm[TrackOffload::kInBytes / 2];
    const size_t most = TrackOffload::kInBytes / (2u * channels);
    if (n > most) n = most;
    const size_t got = read(pcm, n);
    if (!got) return -1;
    o->write(pcm, (uint32_t)(got * 2 * channels));
    o->post(TrackOffload::kPcm | (channels == 1 ? TrackOffload::kMono : 0) | (reset ? TrackOffload::kReset : 0), nullptr, 0,
            (uint32_t)(got * 2 * channels), 0, first, (uint32_t)got, 0);
    return (long)got;
}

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
    } else if (dot && !strcasecmp(dot, ".flac")) {
        auto* fl = new FlacSource;
        if (fl->open(path)) src = fl; else delete fl;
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
    oreset_ = true; inflight_ = false; back_ = jobBack_ = false;
    if (off_) off_->length(frames_);
    size_t bins = frames_ / kPeakFrames + 1;
    if (bins > peakCap_) bins = peakCap_;
    if (bins) memset(peaks_, 0, bins);
    peakBins_ = bins;
    open_ = true;
    ESP_LOGI(TAG, "%s: %u Hz %s, %.1f s", name_, (unsigned)rate_, src->channels == 2 ? "stereo" : "mono", seconds());
    return true;
}

// Backwards, nothing used to come before the window's start: after a jump that
// is 46 ms away, and reverse stood still there. So a second at a time is
// decoded before it, and joins the window once it reaches its start.
void TrackStream::planBack()
{
    const size_t ws = winStart_;
    if (winEnd_ <= ws) return;                      // just jumped: the window's first frames come first
    if (back_ || !reverse_ || !ws || playhead_ >= ws + 4 * (size_t)rate_) return;
    backStart_ = backPos_ = ws > rate_ ? ws - rate_ : 0;
    if (winEnd_ > backStart_ + cap_) winEnd_ = backStart_ + cap_;   // their room in the ring, from its far end
    back_ = true;
}

void TrackStream::backDone(size_t upto)
{
    backPos_ = upto;
    if (backPos_ >= winStart_) { winStart_ = backStart_; back_ = false; }
}

// Decoded elsewhere: a job in flight at a time; its frames are ours to
// count once it is done.
bool TrackStream::serviceOff()
{
    if (inflight_) {
        const int k = off_->poll();
        if (k == 0) return false;                   // the decoder's turn: nothing for us to do
        inflight_ = false;
        if (k < 0) {
            ESP_LOGE(TAG, "the decoder refused frames from %u", (unsigned)jobFirst_);
            oreset_ = true; back_ = false;
            srcPos_ = (size_t)-1;                   // seek again: start over from the window's end
            return true;
        }
        const size_t b0 = jobFirst_ / kPeakFrames;
        if (jobCount_) {
            static uint8_t pk[TrackOffload::kMaxFrames * 1152 / kPeakFrames + 4];
            const size_t nb = (jobFirst_ + jobCount_ - 1) / kPeakFrames - b0 + 1;
            off_->peaks(pk, (uint32_t)nb);
            const size_t bins = peakBins_;
            for (size_t i = 0; i < nb && b0 + i < bins; i++) if (pk[i] > peaks_[b0 + i]) peaks_[b0 + i] = pk[i];
        }
        if (jobBack_) backDone(jobFirst_ + jobCount_);
        else winEnd_ = jobFirst_ + jobCount_;
        return true;
    }
    const size_t behind = cap_ * 35 / 100;
    const size_t ph = playhead_;
    if (ph < winStart_ || ph > winEnd_ + kChunk) {
        const size_t start = ph > 2048 ? ph - 2048 : 0;
        winEnd_ = start;
        winStart_ = start;
        back_ = false;
    }
    if (src_->frames != frames_) {
        frames_ = src_->frames;
        off_->length(frames_);
        size_t bins = frames_ / kPeakFrames + 1;
        if (bins > peakCap_) bins = peakCap_;
        if (bins > peakBins_) memset(peaks_ + peakBins_, 0, bins - peakBins_);
        peakBins_ = bins;
    }
    planBack();
    size_t end = ph + (cap_ - behind);
    if (end > frames_) end = frames_;
    if (back_) end = winStart_;
    const size_t we = back_ ? backPos_ : (size_t)winEnd_;
    if (we >= end) return src_->background();
    // The most a job makes, out of the window's back before it is written.
    const size_t most = TrackOffload::kMaxFrames * 1152 + TrackOffload::kInBytes / 2;
    if (!back_ && we + most - winStart_ > cap_) winStart_ = we + most - cap_;
    if (srcPos_ != we) {
        if (!src_->seek(we)) { ESP_LOGE(TAG, "seek to %u failed", (unsigned)we); return false; }
        srcPos_ = we;
        oreset_ = true;
    }
    off_->where = back_ ? TrackOffload::kBack : winStart_ < we ? TrackOffload::kKeep : 0;
    const long got = src_->offload(off_, we, end - we, oreset_);
    if (got < 0) {
        if (src_->pending()) return true;
        if (back_) { back_ = false; return false; }
        frames_ = src_->frames = we;
        off_->length(frames_);
        return false;
    }
    oreset_ = false;
    inflight_ = true; jobBack_ = back_;
    jobFirst_ = we; jobCount_ = (size_t)got;
    srcPos_ += (size_t)got;
    return true;
}

bool TrackStream::service()
{
    if (!open_ || !src_) return false;   // closed, or detached (source gone)
    if (off_) return serviceOff();
    const size_t behind = cap_ * 35 / 100;   // keep ~25 s back for cue / jog
    const size_t ph = playhead_;

    // Playhead left the window (seek / cue far away): restart it there.
    if (ph < winStart_ || ph > winEnd_ + kChunk) {
        const size_t start = ph > 2048 ? ph - 2048 : 0;
        winEnd_ = start;     // publish "empty" before moving the start
        winStart_ = start;
        back_ = false;
    }

    // The source's length firms up as an MP3's index completes.
    if (src_->frames != frames_) {
        frames_ = src_->frames;
        size_t bins = frames_ / kPeakFrames + 1;
        if (bins > peakCap_) bins = peakCap_;
        if (bins > peakBins_) memset(peaks_ + peakBins_, 0, bins - peakBins_);
        peakBins_ = bins;
    }
    planBack();
    size_t end = ph + (cap_ - behind);
    if (end > frames_) end = frames_;
    if (back_) end = winStart_;
    const size_t we = back_ ? backPos_ : (size_t)winEnd_;
    if (we >= end) return src_->background();
    size_t n = end - we;
    if (n > kChunk) n = kChunk;

    // Free ring space by dropping the oldest frames first, so a reader never
    // accepts a slot that's about to be overwritten.
    if (!back_ && we + n - winStart_ > cap_) winStart_ = we + n - cap_;

    if (srcPos_ != we) {
        if (!src_->seek(we)) { ESP_LOGE(TAG, "seek to %u failed", (unsigned)we); return false; }
        srcPos_ = we;
    }
    const size_t got = src_->read(s_bounce, n);
    srcPos_ += got;
    if (got == 0) {
        if (src_->pending()) return true;           // the index catching up: try again
        if (back_) { back_ = false; return false; }
        frames_ = src_->frames = we;                // shorter than the header said
        return false;
    }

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
    if (back_) backDone(we + got);
    else winEnd_ = we + got;
    return true;
}

bool TrackStream::get(size_t frame, int16_t* lr, size_t n) const
{
    if (frame < winStart_ || frame + n > winEnd_) return false;
    if (off_) return off_->read(frame, lr, n);
    for (size_t i = 0; i < n; i++) {
        const int16_t* src = ring_ + ((frame + i) % cap_) * 2;
        lr[2 * i] = src[0];
        lr[2 * i + 1] = src[1];
    }
    return true;
}
