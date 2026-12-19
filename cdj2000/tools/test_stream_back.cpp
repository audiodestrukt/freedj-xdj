// The track stream's window played backwards (p4/deck/main/stream.cpp), on the
// host: after a jump, frames before it must come as reverse goes there, exact,
// decoded here and by an offload (a stand-in for dsp/stems/track.c, with its
// rules for what its ring holds).
#include <stdio.h>
#include <string.h>
#include <vector>
#include "stream.h"

static int fails;
static void check(const char *name, bool ok) { printf("%s %s\n", ok ? "ok  " : "FAIL", name); if (!ok) fails++; }
static constexpr uint32_t kCap = 1 << 19, kRate = 44100, kFrames = kRate * 60;      // 12 s held of a minute
static uint32_t word(size_t f) { return (uint32_t)f * 2654435761u; }                // every frame its own

struct Ring : TrackOffload {
    std::vector<uint32_t> r = std::vector<uint32_t>(kCap), in = std::vector<uint32_t>(kInBytes / 4);
    long lo = 0, hi = 0, blo = 0, bhi = 0;
    int state = 0, refused = 0, every = 0, backs = 0;
    void write(const void *p, uint32_t n) override { memcpy(in.data(), p, n); }
    void post(uint32_t flags, const uint32_t *, uint32_t, uint32_t, uint32_t, size_t first, uint32_t count, uint32_t) override
    {
        flags |= where;
        const bool back = flags & kBack;
        const long f = (long)first;
        if (flags & kReset) {
            if (back) { blo = bhi = f; if (hi > blo + (long)kCap) hi = blo + kCap; }
            else if ((flags & kKeep) && f >= lo && f <= hi) hi = f;
            else lo = hi = f;
        } else if (f != (back ? bhi : hi)) { state = -1; refused++; return; }
        for (uint32_t i = 0; i < count; i++) r[(first + i) % kCap] = in[i];
        if (back) { backs++; bhi = f + count; if (blo < lo && bhi >= lo) lo = blo; }
        else { hi = f + count; if (hi - lo > (long)kCap) lo = hi - kCap; }
        state = 1;
    }
    int poll() override { if (every++ % 3) return 0; const int s = state; state = 0; return s; }     // a job takes a while
    void peaks(uint8_t *out, uint32_t bins) override { memset(out, 0, bins); }
    bool read(size_t f, int16_t *lr, size_t n) const override
    {
        if ((long)f < lo || (long)(f + n) > hi) return false;       // what the DSP would play as silence
        for (size_t i = 0; i < n; i++) memcpy(lr + 2 * i, &r[(f + i) % kCap], 4);
        return true;
    }
    void length(size_t) override {}
};

static bool exact(const TrackStream &ts, size_t f, size_t n)
{
    std::vector<uint32_t> b(n);
    if (!ts.get(f, (int16_t *)b.data(), n)) return false;
    for (size_t i = 0; i < n; i++) if (b[i] != word(f + i)) return false;
    return true;
}
// The playhead `secs` on from `at` in 256-frame steps, `calls` services a step;
// false if it ever has to wait longer than `wait` steps in a row, or hears a wrong frame.
static bool run(TrackStream &ts, size_t &at, int dir, double secs, int calls, int wait)
{
    ts.setReverse(dir < 0);
    int stuck = 0;
    for (long left = (long)(secs * kRate / 256); left > 0;) {
        for (int i = 0; i < calls; i++) ts.service();
        const size_t from = dir < 0 ? at - 256 : at;
        if (from < ts.windowStart() || from + 256 > ts.windowEnd()) { if (++stuck > wait) { printf("     stuck at %zu, window %zu..%zu\n", at, ts.windowStart(), ts.windowEnd()); return false; } continue; }
        if (!exact(ts, from, 256)) { printf("     wrong at %zu, window %zu..%zu\n", from, ts.windowStart(), ts.windowEnd()); return false; }
        stuck = 0; left--;
        at = dir < 0 ? from : at + 256;
        ts.setPlayhead(at);
    }
    return true;
}

int main()
{
    const char *path = "build/test_stream_back.wav";
    FILE *f = fopen(path, "wb");
    const uint32_t bytes = kFrames * 4, h[11] = {0x46464952, 36 + bytes, 0x45564157, 0x20746d66, 16, 0x00020001, kRate, kRate * 4, 0x00100004, 0x61746164, bytes};
    if (!f) return 2;
    fwrite(h, 4, 11, f);
    for (size_t i = 0; i < kFrames; i++) { const uint32_t w = word(i); fwrite(&w, 4, 1, f); }
    fclose(f);
    static TrackStream ts;
    static Ring ring;
    ts.begin(kCap * 4);
    for (TrackOffload *o : {(TrackOffload *)nullptr, (TrackOffload *)&ring}) {
        printf("     %s:\n", o ? "decoded by an offload" : "decoded here");
        ts.setOffload(o);
        check("the track opens", ts.open(path));
        size_t at = 40 * kRate;
        ts.setPlayhead(at);
        check("backwards right after a jump: 20 s, further than the window holds, every frame exact", run(ts, at, -1, 20, 8, 60));
        check("forwards again past where it turned", run(ts, at, 1, 30, 8, 60));
        check("and back once more", run(ts, at, -1, 5, 8, 60));
        at = 3 * kRate; ts.setPlayhead(at);
        check("to the track's first frame", run(ts, at, -1, 2.99, 8, 60) && ts.windowStart() == 0);
        // Jumps while frames are on their way.
        bool ok = true;
        for (int i = 0; i < 400 && ok; i++) {
            at = (size_t)(2 + (i * 7919u) % 55) * kRate; ts.setPlayhead(at);
            ok = run(ts, at, i & 1 ? -1 : 1, 0.02 + 0.01 * (i % 13), 1 + i % 3, 200);
        }
        check("jumping about, both ways", ok);
        ts.setReverse(false);
    }
    check("no job refused, and some were for reverse", !ring.refused && ring.backs > 20);
    remove(path);
    printf("\n%s\n", fails ? "FAILED" : "all passed");
    return fails != 0;
}
