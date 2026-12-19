// SPDX-FileCopyrightText: 2026 Dan Newcome
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// Streams a WAV, MP3 or FLAC from SD through a PSRAM window around the playhead.
// A background task (service()) keeps ~25 s behind and the rest of the
// window ahead filled; the audio task reads frames with get(). Track length
// doesn't matter, and jog/cue/short seeks inside the window are instant.
// A seek outside the window restarts it there (a brief gap while it refills).
// Played backwards (setReverse()), the window also grows at its start.
#include <atomic>
#include <stddef.h>
#include <stdint.h>

// Something that decodes the track in our place, into a ring of its own
// (the XDJ's DSP: cdj2000/main/dsp_c6747.cpp, dsp/stems/track.c). A job at
// a time: the file's bytes (whole MP3 or FLAC frames, or 16-bit PCM) in,
// frames [first, first + count) of the track out, and a peak a kPeakFrames
// back. A FLAC job's bytes start with the stream's 34-byte STREAMINFO (kFlacInfo
// bytes, padded), its frames' offsets counted from the job's start.
struct TrackOffload {
    enum { kReset = 1, kMp3 = 2, kPcm = 4, kMono = 8, kFlac = 16,
           kKeep = 32,      // with kReset: what the ring holds before `first` stays
           kBack = 64 };    // frames that go before the ring's, theirs once they reach its start
    uint32_t where = 0;     // kKeep / kBack for the next job: post() adds it to the flags
    static constexpr uint32_t kFlacInfo = 36;
    static constexpr uint32_t kInBytes = 65536, kMaxFrames = 48;
    virtual void write(const void* p, uint32_t n) = 0;          // the job's bytes (from 0)
    virtual void post(uint32_t flags, const uint32_t* offs, uint32_t nfr, uint32_t len, uint32_t skip,
                      size_t first, uint32_t count, uint32_t spf) = 0;
    virtual int poll() = 0;                                      // 1 done, 0 not yet, -1 failed
    virtual void peaks(uint8_t* out, uint32_t bins) = 0;         // the last job's, from bin first / kPeakFrames
    virtual bool read(size_t frame, int16_t* lr, size_t n) const = 0;   // decoded frames back
    virtual void length(size_t frames) = 0;                      // the track's length, as it firms up
};

class TrackStream {
public:
    // Decoded elsewhere (before open()); null: here.
    void setOffload(TrackOffload* o) { off_ = o; }
    bool offloaded() const { return off_ != nullptr; }
    bool begin(size_t windowBytes);   // allocate the PSRAM window once

    // Loader-task side.
    bool open(const char* path);      // MP3 or FLAC by extension, else WAV; start filling at frame 0
    void close();
    // The source is gone (USB stick pulled): close its file but keep the
    // decoded window, so playback can continue from memory (emergency loop).
    void detach();
    bool service();                   // refill a chunk; false = nothing to do
    size_t buffered() const { return winEnd_ - winStart_; }
    // Frames decoded ahead of the playhead.
    size_t ahead() const { const size_t e = winEnd_, p = playhead_; return e > p ? e - p : 0; }

    // Audio-task side.
    bool   isOpen() const { return open_; }
    size_t frames() const { return frames_; }
    uint32_t sampleRate() const { return rate_; }
    const char* name() const { return name_; }
    float  seconds() const { return rate_ ? (float)frames_ / rate_ : 0; }
    void   setPlayhead(size_t frame) { playhead_ = frame; }
    void   setReverse(bool on) { reverse_ = on; }      // the playhead runs backwards: frames before it are wanted too
    size_t playhead() const { return playhead_; }
    size_t windowStart() const { return winStart_; }   // the decoded window: [start, end)
    size_t windowEnd() const { return winEnd_; }
    // Copy `n` stereo frames starting at `frame`. False if any are outside
    // the filled window (caller plays silence and waits).
    bool get(size_t frame, int16_t* lr, size_t n = 1) const;

    // Waveform peaks, filled in by the loader as it decodes: one byte (0..255,
    // peak |sample| of either channel) per kPeakFrames frames of the track,
    // indexed by absolute frame / kPeakFrames. 0 = silent or not decoded yet.
    // Safe to read from any task.
    static constexpr size_t kPeakFrames = 128;
    size_t  peakBins() const { return peakBins_; }
    uint8_t peak(size_t bin) const { return bin < peakBins_ ? peaks_[bin] : 0; }

    // A decoder that produces 16-bit frames sequentially and can seek by frame.
    struct Source {
        virtual ~Source() = default;
        virtual bool   seek(size_t frame) = 0;
        virtual size_t read(int16_t* out, size_t frames) = 0;  // `channels` per frame
        // read() gave nothing because the source is still getting ready
        // (an MP3's index not yet at the frame), not because it ended.
        virtual bool pending() const { return false; }
        // Work to do with spare time (an MP3's index walk); true if it did some.
        virtual bool background() { return false; }
        // A job for an offload from where the source is (track frame
        // `first`), up to about `n` frames: the frames it will make, or -1
        // if there is nothing to send (pending(), or the end).
        virtual long offload(TrackOffload* o, size_t first, size_t n, bool reset);
        uint16_t channels = 2;
        uint32_t rate = 0;
        size_t   frames = 0;
    };

private:
    bool serviceOff();
    void planBack();
    void backDone(size_t upto);
    TrackOffload* off_ = nullptr;
    bool oreset_ = true, inflight_ = false;
    size_t jobFirst_ = 0, jobCount_ = 0;
    int16_t* ring_ = nullptr;         // interleaved stereo, cap_ frames
    size_t   cap_ = 0;
    Source*  src_ = nullptr;
    uint32_t rate_ = 0;
    size_t   frames_ = 0;
    size_t   srcPos_ = 0;             // frame the source will decode next
    char     name_[64] = {};
    uint8_t* peaks_ = nullptr;        // PSRAM, peakCap_ bins (allocated once)
    size_t   peakCap_ = 0;
    std::atomic<size_t> peakBins_{0};
    std::atomic<bool>   open_{false};
    std::atomic<size_t> winStart_{0}, winEnd_{0}, playhead_{0};
    std::atomic<bool>   reverse_{false};
    bool   back_ = false, jobBack_ = false;   // [backStart_, winStart_) is being decoded; the job in flight is for it
    size_t backStart_ = 0, backPos_ = 0;      // ... and has come to backPos_
};
