/* The XDJ touch layout (common/xdj_skin.h) on the host, no emulator: every key
 * is hit where it is drawn, no two overlap, and a screen's keys answer on that
 * screen only. Built twice by `make test-skin`, as for each XDJ. */
#include <stdio.h>
#include "xdj_skin.h"

static int fails;
static void check(const char *name, int ok)
{
    printf("%s %s\n", ok ? "ok  " : "FAIL", name);
    if (!ok) fails++;
}
static int mid(xdj_rect r, int mode) { return xdj_hit_test((r.x0 + r.x1) / 2, (r.y0 + r.y1) / 2, mode); }
/* Every pixel of `r`, its corners too, is `hit`: so nothing overlaps it. */
static int all(xdj_rect r, int mode, int hit)
{
    if (r.x0 >= r.x1 || r.y0 >= r.y1) return 0;
    for (int y = r.y0; y < r.y1; y++) for (int x = r.x0; x < r.x1; x++) if (xdj_hit_test(x, y, mode) != hit) return 0;
    return 1;
}
static int inside(xdj_rect r, xdj_rect b) { return r.x0 >= b.x0 && r.x1 <= b.x1 && r.y0 >= b.y0 && r.y1 <= b.y1; }
/* Whether `hit` is anywhere on the screen in `mode`. */
static int anywhere(int mode, int lo, int hi)
{
    for (int y = 0; y < XDJ_H; y++) for (int x = 0; x < XDJ_W; x++) { const int h = xdj_hit_test(x, y, mode); if (h >= lo && h <= hi) return 1; }
    return 0;
}

int main(void)
{
    const int last = XDJ_BEATLOOP + XDJ_LOOP_KEYS - 1;
    const int modes[] = { XDJ_M_PLAY, XDJ_M_LIST, XDJ_M_PERFORM, XDJ_M_PERFORM_STEMS };
    for (unsigned m = 0; m < sizeof modes / sizeof *modes; m++) {
        const int mode = modes[m];
        if (mode >= XDJ_M_PERFORM && !XDJ_PERFORM_KEYS) continue;
        int ok = mid(xdj_link, mode) == XDJ_LINK && mid(xdj_usb, mode) == XDJ_USB && mid(xdj_slip, mode) == XDJ_SLIP &&
                 mid(xdj_half(xdj_cueloop, 0), mode) == XDJ_DELETE && mid(xdj_half(xdj_cueloop, 1), mode) == XDJ_MEMORY &&
                 mid(xdj_half(xdj_call, 0), mode) == XDJ_CALL_PREV && mid(xdj_half(xdj_call, 1), mode) == XDJ_CALL_NEXT &&
                 mid(xdj_mt, mode) == XDJ_MT && mid(xdj_time, mode) == XDJ_TIME && mid(xdj_sync, mode) == XDJ_SYNC &&
                 mid(xdj_master, mode) == XDJ_MASTER && mid(xdj_overview, mode) == XDJ_OVERVIEW && mid(xdj_range, mode) == XDJ_RANGE;
        for (int i = 0; i < XDJ_KEYS; i++) ok = ok && mid(xdj_key(i), mode) == XDJ_KEY_BROWSE + i;
        char name[64];
        snprintf(name, sizeof name, "mode %d: the keys round the band answer", mode);
        check(name, ok);
    }
    check("the playback screen: phase meter, waveform, zoom",
          mid(xdj_phase, XDJ_M_PLAY) == XDJ_PHASE && mid(xdj_wave, XDJ_M_PLAY) == XDJ_WAVE && mid(xdj_zoom, XDJ_M_PLAY) == XDJ_ZOOM);
    check("the list has the whole band", all(xdj_band, XDJ_M_LIST, XDJ_LIST));
    check("no PERFORM key on the playback screen or a list", !anywhere(XDJ_M_PLAY, XDJ_HOT, last) && !anywhere(XDJ_M_LIST, XDJ_HOT, last));
    check("a list wins over PERFORM", xdj_mode(1, 1, 1) == XDJ_M_LIST);

    if (!XDJ_PERFORM_KEYS) {                        /* the XDJ-1000MK2: the stem pads beside the waveform, as ever */
        check("PERFORM keeps the playback screen", xdj_mode(0, 1, 0) == XDJ_M_PLAY && xdj_mode(0, 1, 1) == XDJ_M_PLAY);
        int ok = 1;
        for (int i = 0; i < XDJ_STEM_PADS; i++) ok = ok && all(xdj_stem(i), XDJ_M_PLAY, XDJ_STEM + i);
        check("its stem pads are where they were", ok && xdj_stem(0).x0 == 80 && xdj_stem(0).y0 == 111 && xdj_stem(0).x1 == 146);
    } else {
        check("PERFORM's modes", xdj_mode(0, 0, 1) == XDJ_M_PLAY && xdj_mode(0, 1, 0) == XDJ_M_PERFORM && xdj_mode(0, 1, 1) == XDJ_M_PERFORM_STEMS);
        check("no stem pads on the playback screen, nor without stems",
              !anywhere(XDJ_M_PLAY, XDJ_STEM, XDJ_STEM + 3) && !anywhere(XDJ_M_PERFORM, XDJ_STEM, XDJ_STEM + 3));
        for (int mode = XDJ_M_PERFORM; mode <= XDJ_M_PERFORM_STEMS; mode++) {
            int hot = 1, loop = 1, in = 1, wide = 1;
            for (int i = 0; i < XDJ_HOT_PADS + 2; i++) {
                const xdj_rect r = xdj_hot_key(i, mode);
                hot = hot && all(r, mode, XDJ_HOT + i); in = in && inside(r, xdj_band); wide = wide && r.x1 - r.x0 >= 56;
            }
            for (int i = 0; i < XDJ_LOOP_KEYS; i++) {
                const xdj_rect r = xdj_loop_key(i, mode);
                loop = loop && all(r, mode, XDJ_BEATLOOP + i); in = in && inside(r, xdj_band); wide = wide && r.x1 - r.x0 >= 56;
            }
            printf("     mode %d:\n", mode);
            check("HOT CUE A, B, C, REC, CALL are hit all over, and nothing else there", hot && XDJ_HOT + 3 == XDJ_HOT_REC && XDJ_HOT + 4 == XDJ_HOT_CALL);
            check("BEAT LOOP's six keys too", loop);
            check("REV, QUANTIZE and the waveform strip too",
                  all(xdj_rev, mode, XDJ_REV) && all(xdj_quantize, mode, XDJ_QUANTIZE) && all(xdj_strip(mode), mode, XDJ_WAVE));
            check("inside the band, and wide enough for a finger", in && wide && inside(xdj_rev, xdj_band) && inside(xdj_strip(mode), xdj_band));
            check("the phase meter is still there", mid(xdj_phase, mode) == XDJ_PHASE);
        }
        int stems = 1;
        for (int i = 0; i < XDJ_STEM_PADS; i++) stems = stems && all(xdj_perform_stem(i), XDJ_M_PERFORM_STEMS, XDJ_STEM + i) && inside(xdj_perform_stem(i), xdj_band);
        check("the stem column's pads are hit all over, inside the band", stems);
        check("BEAT LOOP is 1/2, 1, 2, 4, 8, 16", xdj_loop_half_beats(0) == 1 && xdj_loop_half_beats(3) == 8 && xdj_loop_half_beats(5) == 32);
    }
    printf("\n%s\n", fails ? "FAILED" : "all passed");
    return fails != 0;
}
