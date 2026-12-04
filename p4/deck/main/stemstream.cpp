// SPDX-FileCopyrightText: 2026 Dan Newcome
// SPDX-License-Identifier: GPL-3.0-or-later
// OverCue stems streamed for playback (stemstream.h).
#include "stemstream.h"
#include <math.h>
#include <string.h>
#include "stream.h"
#include "tmu.h"

namespace {
constexpr int kHalf = 31;                       // decimate.rs: taps -31..31, odd ones only
constexpr int kTaps = (kHalf + 1) / 2;
constexpr uint32_t kPageFrames = stems::kPageBytes / 4;
float g_taps[kTaps];
int32_t g_tapq[kTaps];                          // the same in Q14: the filter runs in integers (no FPU)

void make_taps()
{
    if (g_taps[0] != 0) return;
    auto i0 = [](double x) { double s = 1, t = 1; for (int k = 1; k < 40; k++) { t *= (x / 2) * (x / 2) / (k * k); s += t; } return s; };
    const double beta = 8.0, pi = 3.14159265358979323846;
    double h[kTaps], sum = 0.5;
    for (int i = 0; i < kTaps; i++) {
        const double n = 2 * i + 1, x = pi * n / 2;
        const double w = i0(beta * sqrt(1 - (n / (kHalf + 1.0)) * (n / (kHalf + 1.0)))) / i0(beta);
        h[i] = static_cast<float>(0.5 * sin(x) / x * w);
        sum += 2 * h[i];
    }
    const double scale = 0.5 / (sum - 0.5);
    for (int i = 0; i < kTaps; i++) {
        g_taps[i] = static_cast<float>(h[i] * scale);
        g_tapq[i] = static_cast<int32_t>(lrintf(g_taps[i] * 16384.f));
    }
}

inline int16_t clamp16(float v) { return v >= 32767.f ? 32767 : v <= -32768.f ? -32768 : static_cast<int16_t>(lrintf(v)); }
} // namespace

// --- one role ------------------------------------------------------------------
void StemStream::halfbandQ14(int32_t out[16])
{
    make_taps();
    for (int i = 0; i < kTaps; i++) out[i] = g_tapq[i];
}

void StemStream::Conv::reset(int64_t t0, int32_t off)
{
    t = t0; offset = off; needs = false; ended = false; decoding = false;
    double x = (t0 + off) * ratio - 2;
    int64_t k = x < 0 ? 0 : static_cast<int64_t>(x);
    int64_t s = dec ? 2 * k - kHalf : k;
    if (s < 0) s = 0;
    page = static_cast<uint32_t>(s / kPageFrames);
    if (page >= r.pages()) page = r.pages() ? r.pages() - 1 : 0;
    srcBase = static_cast<int64_t>(page) * kPageFrames;
    midBase = !dec ? srcBase : page ? (srcBase + kHalf + 1) / 2 : 0;
    src.clear(); mid.clear();
    if (this->off) {                            // (the member, not the offset) the job in flight is for the old place
        if (ostage == 3) ostale = true; else ostage = 0;
        r.abandonStep();
        oreset = true;
        decoding = ostage != 0;
    }
}

bool StemStream::Conv::feedOff(std::string &err)
{
    waiting = false;
    switch (ostage) {
    case 0: {                                   // the page in from the stick, 16 KB a step
        if (ended) return true;
        const int k = r.startStep(page, err);
        if (k < 0) return false;
        if (k > 0) { decoding = true; return true; }
        r.frames(olen);
        oat = 0;
        ostage = 1;
        break;
    }
    case 1: {                                   // its FLAC to the decoder, 16 KB a step
        uint32_t n;
        const uint8_t *p = r.frames(n);
        const uint32_t k = n - oat < 16384 ? n - oat : 16384;
        off->write(role, oat, p + oat, k);
        oat += k;
        if (oat >= n) ostage = 2;
        break;
    }
    case 2: {
        const uint32_t flags = (dec ? StemOffload::kHalve : 0) | (page + 1 >= r.pages() ? StemOffload::kLast : 0) |
                               (oreset ? StemOffload::kReset : 0) | (direct ? StemOffload::kDirect : 0);
        off->post(role, r.streaminfo(), olen, r.want(), flags, static_cast<int32_t>(srcBase), static_cast<int32_t>(midBase),
                  static_cast<int32_t>(t), offset, midRate, trackRate);
        oreset = false;
        ostage = 3;
        break;
    }
    case 3: {
        uint32_t e = 0;
        const int k = off->poll(role, ofirst, ocount, e);
        if (k == 0) { waiting = true; break; }
        if (k < 0) { ostage = 0; ostale = false; err = "stems: the DSP refused a page (" + std::to_string(e) + ")"; return false; }
        if (ostale) { ostale = false; ostage = 0; break; }     // made for where we were before a reset
        if (direct) {                                          // there, up to track frame ofirst
            t = ofirst;
            ostage = 0;
            if (++page >= r.pages()) ended = true;
            needs = false;
            break;
        }
        if (ofirst != midBase + static_cast<int64_t>(mid.size() / 2)) {
            ostage = 0;
            err = "stems: the DSP's frames don't follow on (role " + std::to_string(role) + ", page " + std::to_string(page) + ": " +
                  std::to_string(ofirst) + ", not " + std::to_string(midBase + static_cast<int64_t>(mid.size() / 2)) + ", " +
                  std::to_string(ocount) + " frames)";
            return false;
        }
        oread = 0;
        ostage = ocount ? 4 : 0;
        if (!ocount) { if (++page >= r.pages()) ended = true; needs = false; }
        break;
    }
    case 4: {                                   // its frames back, 4096 a step
        const uint32_t k = ocount - oread < 4096 ? ocount - oread : 4096;
        const size_t at = mid.size();
        mid.resize(at + 2 * k);
        off->read(role, oread, &mid[at], k);
        oread += k;
        if (oread >= ocount) {
            ostage = 0;
            if (++page >= r.pages()) ended = true;
            needs = false;
        }
        break;
    }
    }
    decoding = ostage != 0;
    return true;
}

bool StemStream::Conv::feed(std::string &err)
{
    if (off) return feedOff(err);
    if (ended) return true;
    if (!decoding) {                            // read the page in: a step of its own
        if (pg.size() < stems::kPageBytes / 2) pg.resize(stems::kPageBytes / 2);
        if (!r.start(page, err)) return false;
        decoding = true;
        return true;
    }
    const int k = r.step(pg.data(), err);
    if (k < 0) { decoding = false; return false; }
    if (k == 0) {                               // whole and checked: it's source now
        src.insert(src.end(), pg.data(), pg.data() + 2 * r.got());
        decoding = false;
        if (++page >= r.pages()) ended = true;
        needs = false;
    }
    return true;
}

void StemStream::Conv::makeMid(int64_t upTo)
{
    if (off) return;                            // mid comes back from the decoder whole
    const int64_t srcEnd = srcBase + static_cast<int64_t>(src.size() / 2);
    int64_t m = midBase + static_cast<int64_t>(mid.size() / 2);
    if (m >= upTo) return;
    if (!dec) {
        for (; m < srcEnd && m < upTo; m++) { const int16_t *p = &src[2 * (m - srcBase)]; mid.push_back(p[0]); mid.push_back(p[1]); }
    } else {
        // Output m centres on source 2m; beyond the bank's ends is silence.
        auto at = [&](int64_t f, int c) -> int32_t {
            if (f < 0 || (ended && f >= srcEnd)) return 0;
            return src[2 * (f - srcBase) + c];
        };
        const int64_t last = ended ? (srcEnd + 1) / 2 : 0;          // past it, all silence
        while ((ended ? m < last : 2 * m + kHalf < srcEnd) && m < upTo) {
            const int64_t c0 = 2 * m;
            for (int c = 0; c < 2; c++) {
                int32_t acc = at(c0, c) * 8192 + 8192;       // the centre tap (0.5) and rounding, Q14
                if (c0 - kHalf >= srcBase && c0 + kHalf < srcEnd) {
                    const int16_t *p = &src[2 * (c0 - srcBase) + c];
                    for (int i = 0; i < kTaps; i++) { const int k = 2 * (2 * i + 1); acc += g_tapq[i] * (p[-k] + p[k]); }
                } else {
                    for (int i = 0; i < kTaps; i++) acc += g_tapq[i] * (at(c0 - (2 * i + 1), c) + at(c0 + (2 * i + 1), c));
                }
                acc >>= 14;
                mid.push_back(static_cast<int16_t>(acc > 32767 ? 32767 : acc < -32768 ? -32768 : acc));
            }
            m++;
        }
    }
    // Source no longer needed for the next mid frame.
    const int64_t keep = dec ? 2 * m - kHalf - 1 : m;
    if (keep > srcBase) {
        const int64_t drop = keep - srcBase < srcEnd - srcBase ? keep - srcBase : srcEnd - srcBase;
        src.erase(src.begin(), src.begin() + 2 * drop);
        srcBase += drop;
    }
}

bool StemStream::Conv::midAt(int64_t j, int16_t &l, int16_t &r2) const
{
    const int64_t end = midBase + static_cast<int64_t>(mid.size() / 2);
    if (j < 0 || (ended && j >= end)) { l = r2 = 0; return true; }
    if (j < midBase || j >= end) return false;
    l = mid[2 * (j - midBase)]; r2 = mid[2 * (j - midBase) + 1];
    return true;
}

int StemStream::Conv::pull(int16_t *out, int stride, int max)
{
    if (max <= 0) return 0;
    makeMid(static_cast<int64_t>(floor((t + max - 1 + offset) * ratio)) + 3);
    int n = 0;
    if (ratio == 1.0) {                         // the track's own rate (48 kHz from 96): a copy
        // In blocks from mid (as many frames as it holds from here on);
        // midAt's frame at a time cost the XDJ a sixth of its stems time.
        const int64_t end = midBase + static_cast<int64_t>(mid.size() / 2);
        while (n < max && t + offset >= midBase && t + offset < end) {
            int64_t k = end - (t + offset);
            if (k > max - n) k = max - n;
            const int16_t *p = &mid[2 * (t + offset - midBase)];
            if (stride == 2) memcpy(out + 2 * n, p, 4 * static_cast<size_t>(k));
            else for (int64_t i = 0; i < k; i++) { out[(n + i) * stride] = p[2 * i]; out[(n + i) * stride + 1] = p[2 * i + 1]; }
            n += static_cast<int>(k); t += k;
        }
        for (; n < max; n++) {
            int16_t l, r2;
            if (!midAt(t + offset, l, r2)) { needs = !ended; break; }
            out[n * stride] = l; out[n * stride + 1] = r2;
            t++;
        }
    } else for (; n < max; n++) {
        const double x = (t + offset) * ratio;
        const int64_t k = static_cast<int64_t>(floor(x));
        const float f = static_cast<float>(x - k);
        int16_t l0, r0, l1, r1, l2, r2, l3, r3;
        if (!midAt(k - 1, l0, r0) || !midAt(k, l1, r1) || !midAt(k + 1, l2, r2) || !midAt(k + 2, l3, r3)) {
            needs = !ended; break;
        }
        // Catmull-Rom
        auto cr = [f](float a, float b, float c, float d) {   // (int16 in, promoted)
            return b + 0.5f * f * (c - a + f * (2 * a - 5 * b + 4 * c - d + f * (3 * (b - c) + d - a)));
        };
        out[n * stride] = clamp16(cr(l0, l1, l2, l3));
        out[n * stride + 1] = clamp16(cr(r0, r1, r2, r3));
        t++;
    }
    // Mid frames behind the next one's taps are done with.
    const int64_t keep = static_cast<int64_t>(floor((t + offset) * ratio)) - 2;
    if (keep > midBase) {
        const int64_t have = static_cast<int64_t>(mid.size() / 2);
        const int64_t drop = keep - midBase < have ? keep - midBase : have;
        mid.erase(mid.begin(), mid.begin() + 2 * drop);
        midBase += drop;
    }
    return n;
}

// --- the stream ---------------------------------------------------------------------
bool StemStream::begin(size_t windowBytes)
{
    make_taps();
    cap_ = windowBytes / 12;
    ring_ = new int16_t[cap_ * 6];
    return ring_ != nullptr;
}

void StemStream::close()
{
    for (auto &c : conv_) c.r.close();
    full_.r.close();
    state_ = kNone;
    active_ = 0;
    for (int r = 0; r < stems::kStems; r++) ws_[r] = we_[r] = 0;
    aA_.clear(); aB_.clear(); aA8_.clear(); aB8_.clear();
    aA_.shrink_to_fit(); aB_.shrink_to_fit(); aA8_.shrink_to_fit(); aB8_.shrink_to_fit();
}

bool StemStream::open(const char *root, const stems::Entry &e, const TrackStream &track, std::string &err)
{
    close();
    err_.clear();
    if (!ring_) { err = "no window"; return false; }
    trackRate_ = track.sampleRate();
    if (!trackRate_) { err = "the track has no rate"; return false; }
    static const int roles[stems::kStems] = {stems::kDrums, stems::kVocal, stems::kHarmonics};
    for (int i = 0; i <= stems::kStems; i++) {
        Conv &c = i < stems::kStems ? conv_[i] : full_;
        if (!c.r.open(root, e, i < stems::kStems ? roles[i] : stems::kFullMix, err)) { close(); return false; }
        c.r.check_pages(checkPages_);
        c.dec = c.r.rate() == 96000;
        c.off = offload_;
        c.role = i;
        c.ostage = 0; c.oreset = true; c.ostale = false; c.waiting = false;
        c.ratio = static_cast<double>(c.dec ? 48000 : c.r.rate()) / trackRate_;
        c.midRate = c.dec ? 48000 : c.r.rate();
        c.trackRate = trackRate_;
        c.direct = offload_ && offload_->direct() && i < stems::kStems;
    }
    // Two places a second long, early (our decode reaches them moments after
    // the load; at 30 and 60 s the stems waited on it), past a bare intro.
    aW_ = trackRate_;
    aL_ = trackRate_ / 4;
    const double secs = static_cast<double>(track.frames()) / trackRate_;
    aWins_ = 0;
    const double at[2] = {secs > 40 ? 8.0 : secs * 0.25, secs > 40 ? 16.0 : secs * 0.5};
    for (double s : at) if (s * trackRate_ > aL_ + 32 && (s + 1.5) * trackRate_ < track.frames()) aAt_[aWins_++] = static_cast<size_t>(s * trackRate_);
    if (!aWins_) { err = "too short to align"; close(); return false; }
    aWin_ = 0; aPhase_ = 0;
    for (auto &l : lead_) l = trackRate_ / 2;
    state_ = kAligning;
    return true;
}

void StemStream::restart(size_t at)
{
    for (int r = 0; r < stems::kStems; r++) restartRole(r, at);
}

void StemStream::restartRole(int r, size_t at)
{
    ws_[r] = we_[r] = at;
    conv_[r].reset(static_cast<int64_t>(at), offset_);
}

bool StemStream::has(uint8_t mask, size_t frame, size_t n) const
{
    if (state_ != kReady) return false;
    for (int r = 0; r < stems::kStems; r++)
        if ((mask >> r & 1) && (frame < ws_[r] || frame + n > we_[r])) return false;
    return true;
}

bool StemStream::get(size_t frame, int16_t *out, size_t n, uint8_t mask) const
{
    if (!has(mask, frame, n)) return false;
    for (size_t i = 0; i < n; i++) memcpy(out + 6 * i, ring_ + ((frame + i) % cap_) * 6, 12);
    return true;
}

bool StemStream::service(const TrackStream &track)
{
    if (state_ == kAligning) return alignStep(track);
    if (state_ != kReady || !active_) return false;
    const size_t ph = track.playhead(), total = track.frames(), T = trackRate_;
    bool did = false;
    int feed = -1;
    size_t feedAhead = static_cast<size_t>(-1);
    // Each stem in a window of its own: a stem starting doesn't cost the
    // others theirs, and one let go keeps its window while it lasts (taken
    // up again, it is there at once).
    for (int r = 0; r < stems::kStems; r++) {
        if (!(active_ >> r & 1)) continue;
        Conv &c = conv_[r];
        size_t &ws = ws_[r], &we = we_[r], &lead = lead_[r];
        // Start where the playhead will be once the first stretch is made:
        // starting at it, a deck slower than the music over the first page
        // never got ahead, and started over for good. A start the playhead
        // passes anyway doubles the lead (up to 8 s).
        if (ph < ws && ws - ph > lead) restartRole(r, ph + lead);           // a seek back, or a stale window
        else if (ph > we && !(we > ws && ph - we < T / 2)) {                // behind, not just catching up
            if (we == ws || ph > ws) lead = lead * 2 > 8 * T ? 8 * T : lead * 2;
            restartRole(r, ph + lead);
        }
        if (c.direct) { if (ph >= ws && ph < we) lead = T / 4; continue; }  // the offload makes it (below)
        size_t target = ph + cap_ * 3 / 4;
        if (target > total) target = total;
        if (target > we + 2048) target = we + 2048;
        if (we < target) {
            if (target > ws + cap_) ws = target - cap_;
            while (static_cast<size_t>(c.t) < target) {
                const size_t slot = static_cast<size_t>(c.t) % cap_;
                size_t n = target - static_cast<size_t>(c.t);
                if (n > cap_ - slot) n = cap_ - slot;
                const int64_t p0 = tmu_us64();
                const int got = c.pull(ring_ + slot * 6 + 2 * r, 6, static_cast<int>(n));
                usPull += tmu_us64() - p0;
                made += static_cast<size_t>(got);
                if (got) did = true;
                if (got < static_cast<int>(n)) break;
            }
            we = static_cast<size_t>(c.t);
            const size_t ahead = we > ph ? we - ph : 0;
            if ((c.needs || c.decoding) && ahead < feedAhead) { feed = r; feedAhead = ahead; }
        }
        if (ph >= ws && ph < we) lead = T / 4;                              // caught up: a short lead next time
    }
    // Made elsewhere (direct): the window is as far as it has got.
    for (int r = 0; r < stems::kStems; r++) {
        Conv &c = conv_[r];
        if (!c.direct || static_cast<size_t>(c.t) <= we_[r]) continue;
        made += static_cast<size_t>(c.t) - we_[r];
        we_[r] = static_cast<size_t>(c.t);
        if (we_[r] > ws_[r] + cap_) ws_[r] = we_[r] - cap_;
    }
    // Decoded elsewhere: every stem's page job a step on (they decode side
    // by side there); waiting on one is not work done here.
    if (offload_) {
        for (int r = 0; r < stems::kStems; r++) {
            Conv &c = conv_[r];
            if (!(active_ >> r & 1) || !(c.needs || c.decoding || (c.ostage == 0 && !c.ended && we_[r] < ph + cap_ * 3 / 4))) continue;
            const int64_t f0 = tmu_us64();
            if (!c.feed(err_)) { state_ = kFailed; for (int q = 0; q < stems::kStems; q++) ws_[q] = we_[q] = 0; return true; }
            usFeed += tmu_us64() - f0;
            if (!c.waiting) did = true;
        }
        return did;
    }
    // The stem least far ahead gets a step more of its next page.
    if (feed >= 0) {
        const int64_t f0 = tmu_us64();
        if (!conv_[feed].feed(err_)) { state_ = kFailed; for (int r = 0; r < stems::kStems; r++) ws_[r] = we_[r] = 0; }
        usFeed += tmu_us64() - f0;
        did = true;
    }
    return did;
}

// Alignment: per place, 0 = our second in, 1 = the full mix in, 2 = coarse
// lags (a slice a call), 3 = fine lags; then the verdict.
bool StemStream::alignStep(const TrackStream &track)
{
    const size_t A = aAt_[aWin_], W = aW_, L = aL_;
    const size_t Bn = W + 2 * L + 32;                 // b[j] is track frame A - L - 16 + j
    switch (aPhase_) {
    case 0: {
        aA_.resize(W);
        static int16_t tmp[2 * 1024];
        for (size_t i = 0; i < W; i += 1024) {
            const size_t n = W - i < 1024 ? W - i : 1024;
            if (!track.get(A + i, tmp, n)) {
                // Not decoded (yet): wait, unless the window has passed it by.
                if (track.windowStart() > A) { err_ = "the track moved on before stems could be aligned"; state_ = kFailed; }
                return false;
            }
            for (size_t k = 0; k < n; k++) aA_[i + k] = static_cast<float>(tmp[2 * k]) + tmp[2 * k + 1];
        }
        full_.reset(static_cast<int64_t>(A - L - 16), 0);
        aB_.assign(Bn, 0.f);
        aBn_ = 0;
        aPhase_ = 1;
        return true;
    }
    case 1: {
        static int16_t tmp[2 * 4096];
        if (aBn_ < Bn) {                                 // a pull a call, or a step of a page
            const int want = static_cast<int>(Bn - aBn_ < 2048 ? Bn - aBn_ : 2048);
            const int got = full_.pull(tmp, 2, want);
            for (int k = 0; k < got; k++) aB_[aBn_ + k] = static_cast<float>(tmp[2 * k]) + tmp[2 * k + 1];
            aBn_ += got;
            if (got == want) return true;
            if (full_.needs || full_.decoding) { if (!full_.feed(err_)) state_ = kFailed; return true; }
            aBn_ = Bn;                                   // the bank ended: the rest stays silent
        }
        // Both at 1/8: box averages.
        aA8_.assign(W / 8, 0.f);
        aB8_.assign((W + 2 * L) / 8, 0.f);
        for (size_t i = 0; i < aA8_.size(); i++) for (int k = 0; k < 8; k++) aA8_[i] += aA_[8 * i + k];
        for (size_t i = 0; i < aB8_.size(); i++) for (int k = 0; k < 8; k++) aB8_[i] += aB_[16 + 8 * i + k];
        aC_ = 0; aBest_ = -2; aBestC_ = 0;
        aPhase_ = 2;
        return true;
    }
    case 2: {
        const size_t n = aA8_.size(), lags = 2 * L / 8 + 1;
        double ea = 0;
        for (float v : aA8_) ea += static_cast<double>(v) * v;
        for (int s = 0; s < 32 && static_cast<size_t>(aC_) < lags; s++, aC_++) {
            float ab = 0, eb = 0;
            const float *b = &aB8_[aC_];
            for (size_t i = 0; i < n; i++) { ab += aA8_[i] * b[i]; eb += b[i] * b[i]; }
            const double r = ea > 0 && eb > 0 ? ab / sqrt(ea * eb) : -1;
            if (r > aBest_) { aBest_ = r; aBestC_ = aC_; }
        }
        if (static_cast<size_t>(aC_) >= lags) { aPhase_ = 3; aC_ = -12 - 1; aBest_ = -2; aFineLag_ = aBestC_ * 8 - static_cast<int>(L); }
        return true;
    }
    case 3: {                                         // fine: a lag a call, +-12 around the coarse best
        const int lag0 = aBestC_ * 8 - static_cast<int>(L);
        const int lag = lag0 + ++aC_;
        double ea = 0, ab = 0, eb = 0;
        const float *b = &aB_[static_cast<size_t>(lag + static_cast<int>(L) + 16)];
        for (size_t i = 0; i < W; i++) {
            ea += static_cast<double>(aA_[i]) * aA_[i]; ab += static_cast<double>(aA_[i]) * b[i]; eb += static_cast<double>(b[i]) * b[i];
        }
        const double r = ea > 0 && eb > 0 ? ab / sqrt(ea * eb) : -1;
        if (r > aBest_) { aBest_ = r; aFineLag_ = lag; aBestGain_ = eb > 0 ? static_cast<float>(sqrt(ea / eb)) : 1.f; }
        if (aC_ < 12) return true;
        aPhase_ = 4;
        return true;
    }
    default: {
        aLag_[aWin_] = aFineLag_;
        aNcc_[aWin_] = static_cast<float>(aBest_);
        aGain_[aWin_] = aBestGain_;
        if (++aWin_ < aWins_) { aPhase_ = 0; return true; }
        // The verdict.
        ncc_ = aNcc_[0];
        for (int w = 1; w < aWins_; w++) if (aNcc_[w] < ncc_) ncc_ = aNcc_[w];
        const int drift = aWins_ > 1 ? abs(aLag_[1] - aLag_[0]) : 0;
        aA_.clear(); aB_.clear(); aA8_.clear(); aB8_.clear();
        aA_.shrink_to_fit(); aB_.shrink_to_fit(); aA8_.shrink_to_fit(); aB8_.shrink_to_fit();
        full_.r.close();
        if (ncc_ < 0.9f) { err_ = "the stems don't match this decode (correlation under 0.9)"; state_ = kFailed; return true; }
        if (drift > 1) { err_ = "the stems drift against this decode"; state_ = kFailed; return true; }
        offset_ = aLag_[0];
        gain_ = aGain_[0];
        state_ = kReady;
        restart(track.playhead());
        return true;
    }
    }
}
