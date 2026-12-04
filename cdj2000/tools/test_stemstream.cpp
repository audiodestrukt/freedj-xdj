// Stems played (p4/deck/main/stemstream.cpp) on the host: a track from an
// OverCue-prepared stick through the deck's own TrackStream (MP3 decoder and
// all), its stems aligned to that decode, and their sum against it.
//   make test-stemstream STEMS_STICK=~/.local/share/opendeck-test/oc-source
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string>
#include <time.h>
#include <vector>
#include "stream.h"
#include "stemstream.h"

static int fails;
static void check(const char *name, bool ok, const char *detail = "")
{
    printf("%s %s%s%s%s\n", ok ? "ok  " : "FAIL", name, *detail ? "  (" : "", detail, *detail ? ")" : "");
    if (!ok) fails++;
}
static double cpu_ms() { return 1000.0 * clock() / CLOCKS_PER_SEC; }

// Correlation of the stems' sum with the track over [at, at + n).
static double sum_match(TrackStream &ts, StemStream &ss, size_t at, size_t n, double *gain)
{
    std::vector<int16_t> a(2 * n), s(6 * n);
    if (!ts.get(at, a.data(), n) || !ss.get(at, s.data(), n, 7)) return -2;
    double ab = 0, aa = 0, bb = 0;
    for (size_t i = 0; i < n; i++) for (int c = 0; c < 2; c++) {
        const double x = a[2 * i + c], y = s[6 * i + c] + s[6 * i + 2 + c] + s[6 * i + 4 + c];
        ab += x * y; aa += x * x; bb += y * y;
    }
    *gain = bb > 0 ? sqrt(aa / bb) : 0;
    return ab / sqrt(aa * bb);
}

int main(int argc, char **argv)
{
    const char *root = argc > 1 ? argv[1] : getenv("STEMS_STICK");
    if (!root) { fprintf(stderr, "usage: test_stemstream <stick folder>\n"); return 2; }
    struct T { uint32_t id; const char *path; } tracks[] = {
        {110, "/Contents/Davani/Brand New Funk/002 - Davani - Brand New Funk.mp3"},
        {114, "/Contents/MXK/Time Out/016 - MXK - Time Out.mp3"},
    };
    TrackStream ts;
    StemStream ss;
    ts.begin(32u << 20);
    ss.begin(12u << 20);
    for (const T &t : tracks) {
        const std::string path = std::string(root) + t.path;
        check("the track opens", ts.open(path.c_str()), t.path);
        stems::Entry e;
        std::string err;
        check("its stems are in the index", stems::lookup(root, t.id, e, err), err.c_str());
        check("and open", ss.open(root, e, ts, err), err.c_str());
        const double c0 = cpu_ms();
        double alignMs = 0;
        int steps = 0;
        while (ss.state() == StemStream::kAligning && steps < 200000) {
            ts.service();
            const double s0 = cpu_ms();
            ss.service(ts);
            alignMs += cpu_ms() - s0;
            steps++;
        }
        char d[200];
        snprintf(d, sizeof d, "offset %d frames (%.2f ms), correlation %.4f, %.0f ms CPU in %d steps (%.0f ms with the track's decode)%s%s",
                 static_cast<int>(ss.offset()), 1000.0 * ss.offset() / ts.sampleRate(), static_cast<double>(ss.match()), alignMs, steps,
                 cpu_ms() - c0, ss.state() == StemStream::kFailed ? ": " : "", ss.state() == StemStream::kFailed ? ss.error() : "");
        check("stems align to our decode", ss.state() == StemStream::kReady, d);
        if (ss.state() != StemStream::kReady) continue;

        // Play from 40 s, all three made (as if all muted): the window fills around the playhead.
        ss.setActive(7);
        const size_t at = 40 * ts.sampleRate();
        ts.setPlayhead(at);
        const double f0 = cpu_ms();
        int16_t probe[6];
        for (int i = 0; i < 100000 && !(ss.get(at + 3 * ts.sampleRate(), probe, 1, 7) && ts.windowEnd() > at + 4 * ts.sampleRate()); i++) {
            ts.service(); ss.service(ts);
        }
        double gain = 0;
        const double r = sum_match(ts, ss, at + ts.sampleRate(), ts.sampleRate(), &gain);
        snprintf(d, sizeof d, "correlation %.4f, level x%.2f; filled 3 s in %.0f ms CPU", r, gain, cpu_ms() - f0);
        check("drums + vocal + harmonics match the track", r > 0.95, d);

        // Fill rate: frames of stems made per ms of CPU, steady state.
        const double g0 = cpu_ms();
        size_t start = at + 3 * ts.sampleRate(), made = 0;
        for (int i = 0; i < 400; i++) { ss.service(ts); }
        int16_t x[6];
        while (ss.get(start + made + 1, x, 1, 7)) made++;
        const double ms = cpu_ms() - g0;
        snprintf(d, sizeof d, "%.1f s of stems in %.0f ms CPU: %.1f%% of real time here", made / double(ts.sampleRate()), ms,
                 100.0 * ms / (1000.0 * made / ts.sampleRate()));
        check("stems keep up", made > 0, d);
    }
    printf("\n%s\n", fails ? "FAILED" : "all passed");
    return fails ? 1 : 0;
}
