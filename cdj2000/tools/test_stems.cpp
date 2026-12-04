// The stems reader (p4/deck/main/stems.cpp) on the host, against an
// OverCue-prepared stick copied to a folder:
//   make test-stems STEMS_STICK=~/.local/share/opendeck-test/oc-source
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <vector>
#include "stems.h"

static int fails;
static void check(const char *name, bool ok, const char *detail = "")
{
    printf("%s %s%s%s%s\n", ok ? "ok  " : "FAIL", name, *detail ? "  (" : "", detail, *detail ? ")" : "");
    if (!ok) fails++;
}

int main(int argc, char **argv)
{
    const char *root = argc > 1 ? argv[1] : getenv("STEMS_STICK");
    if (!root) { fprintf(stderr, "usage: test_stems <stick folder>\n"); return 2; }
    uint8_t h[32];
    stems::sha256(reinterpret_cast<const uint8_t *>("abc"), 3, h);
    check("SHA-256 of \"abc\"", h[0] == 0xba && h[1] == 0x78 && h[31] == 0xad);

    stems::Entry e;
    std::string err;
    int found = 0, first = 0;
    for (uint32_t id = 1; id <= 400; id++) {
        stems::Entry x;
        if (stems::lookup(root, id, x, err)) { if (!found++) { e = x; first = (int)id; } }
        else if (!err.empty()) { check("index lookup", false, err.c_str()); break; }
    }
    char d[160];
    snprintf(d, sizeof d, "%d tracks, the first id %d: bundle %s, %llu frames at %u Hz", found, first, e.bundle.c_str(),
             (unsigned long long)e.frames, (unsigned)e.sample_rate);
    check("index-v2 finds tracks with stems", found > 0, d);
    stems::Entry none;
    check("a track without stems is just absent", !stems::lookup(root, 999999, none, err) && err.empty(), err.c_str());
    if (!found) return 1;

    std::vector<int16_t> lr(stems::kPageBytes / 2);
    for (int r = 0; r < 4; r++) {
        stems::RoleReader rr;
        const bool ok = rr.open(root, e, r, err);
        snprintf(d, sizeof d, "%s: %u pages%s%s", stems::role_name(r), rr.pages(), ok ? "" : ": ", ok ? "" : err.c_str());
        check("role file header and table check out", ok, d);
        if (!ok) continue;
        const clock_t t0 = clock();
        int n = 0, bad = 0;
        const uint32_t pages = rr.pages() < 12 ? rr.pages() : 12;
        for (uint32_t i = 0; i < pages; i++) { const int k = rr.page(i, lr.data(), err); if (k < 0) { bad++; break; } n += k; }
        const double ms = 1000.0 * (clock() - t0) / CLOCKS_PER_SEC;
        snprintf(d, sizeof d, "%s: %u pages, %d frames, %.1f ms per page%s%s", stems::role_name(r), pages, n, ms / pages, bad ? ": " : "", bad ? err.c_str() : "");
        check("pages decode and match their checksums", !bad, d);
        if (r == 0) {
            const int k = rr.page(rr.pages() - 1, lr.data(), err);
            check("the last (short) page too", k > 0, err.c_str());
        }
    }
    // A damaged page is refused: flip one byte of a copy of the drums file.
    printf("\n%s\n", fails ? "FAILED" : "all passed");
    return fails ? 1 : 0;
}
