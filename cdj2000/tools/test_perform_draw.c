/* The XDJ-700's PERFORM screen, drawn by the firmware's own common/deck_draw.c
 * on the host: each key's lamp for its state, the stem column (which the
 * emulator can only show with an OverCue-prepared stick), and both
 * framebuffers alike after every change of screen.
 *   build/test_perform_draw [dir]      (dir: the screens as .ppm there) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "deck_draw.c"

static uint16_t fb[2][XDJ_W * XDJ_H];
static uint8_t peaks[4000];
static int fails;
static void check(const char *name, int ok) { printf("%s %s\n", ok ? "ok  " : "FAIL", name); if (!ok) fails++; }
static uint16_t at(int x, int y) { return fb[0][y * XDJ_W + x]; }
static uint16_t lamp(xdj_rect r) { return at((r.x0 + r.x1) / 2, r.y0 + 4); }
static uint16_t face(xdj_rect r) { return at(r.x0 + 6, r.y1 - 5); }

static sl_state st = { .pos_ms = 12000, .speed_ppm = 1000000, .bpm_c = 12800, .flags = SL_LOADED, .beat_in_bar = 1, .range = 10,
                       .hot_ms = { 11000, 14000, 0xFFFFFFFFu } };
static sl_track tr = { .length_ms = 60000, .beat_us = 468750, .peak_frames = 661, .rate = 44100, .peaks = 4000, .key = "8A", .title = "PERFORM" };
static dd_xdj x = { .player = 1, .quantize = 1, .grid = 1, .perform = 1, .hot_loop = 2, .phase_ours = 0xFFFF, .phase_master = 0xFFFF, .track_no = 1 };

static void draw(const char *dir, const char *name)
{
    static const char *const rows[] = { "a row", "another" };
    dd_frame f = { .l = &dd_xdj1000mk2, .st = &st, .tr = &tr, .peaks = peaks, .peaks_max = 4000, .have_track = 1, .xdj = &x, .wave_ms_per_px = 6 };
    if (!strcmp(name, "list")) { f.browsing = 1; f.browse_titles = rows; f.browse_rows = 2; f.browse_total = 2; }
    for (int i = 0; i < 2; i++) { f.fb = fb[i]; dd_draw(&f, st.pos_ms); }
    char what[80]; snprintf(what, sizeof what, "%s: both buffers alike", name);
    check(what, !memcmp(fb[0], fb[1], sizeof fb[0]));
    if (!dir) return;
    char path[300]; snprintf(path, sizeof path, "%s/%s.ppm", dir, name);
    FILE *o = fopen(path, "wb"); if (!o) return;
    fprintf(o, "P6\n%d %d\n255\n", XDJ_W, XDJ_H);
    for (int i = 0; i < XDJ_W * XDJ_H; i++) { const uint16_t c = fb[0][i]; fputc((c >> 11) << 3, o); fputc((c >> 5 & 63) << 2, o); fputc((c & 31) << 3, o); }
    fclose(o);
}

int main(int argc, char **argv)
{
    const char *dir = argc > 1 ? argv[1] : NULL;
    for (int i = 0; i < 4000; i++) peaks[i] = (uint8_t)(40 + i * 37 % 200);
    static uint16_t play[XDJ_W * XDJ_H];
    x.perform = 0; draw(dir, "play"); memcpy(play, fb[0], sizeof play); x.perform = 1;

    const int m = XDJ_M_PERFORM, ms = XDJ_M_PERFORM_STEMS;
    draw(dir, "perform");
    check("A (a cue) green, B (a loop) orange, C (empty) dark", lamp(xdj_hot_key(0, m)) == X_GREEN && lamp(xdj_hot_key(1, m)) == X_ORANGE && lamp(xdj_hot_key(2, m)) == X_KEY_LO);
    check("no stem column for a track without stems", at(600, 208) == X_BG);
    check("QUANTIZE red: on", face(xdj_quantize) == X_RED);
    x.grid = 0; draw(dir, "nogrid"); check("QUANTIZE grey without a grid", face(xdj_quantize) == X_KEY_LO); x.grid = 1;
    x.quantize = 0; draw(dir, "quantize_off"); check("QUANTIZE unlit: off", face(xdj_quantize) == X_KEY); x.quantize = 1;

    x.hot_rec = 1; x.hot_new = 4; draw(dir, "rec");
    check("REC: the pads and its key red", lamp(xdj_hot_key(0, m)) == X_RED && lamp(xdj_hot_key(2, m)) == X_RED && face(xdj_hot_key(3, m)) == X_RED);
    x.flash = 1; draw(dir, "rec_flash");
    check("the pad recorded flashes, the others stay red", lamp(xdj_hot_key(2, m)) == X_KEY_LO && lamp(xdj_hot_key(0, m)) == X_RED);
    x.hot_rec = x.hot_new = 0; x.hot_call = 1; x.hot_saved = 2; draw(dir, "call_flash");
    check("CALL: the pad still to call goes dark", lamp(xdj_hot_key(1, m)) == X_KEY_LO);
    x.flash = 0; draw(dir, "call");
    check("... and lights in turn, the rest dark", lamp(xdj_hot_key(1, m)) == X_ORANGE && lamp(xdj_hot_key(0, m)) == X_KEY_LO && face(xdj_hot_key(4, m)) == X_BLUE);
    x.hot_call = x.hot_saved = 0;

    st.flags |= SL_REVERSE | SL_LOOPING; st.loop_in_ms = 11900; st.loop_out_ms = 13800; x.loop_half_beats = 8; draw(dir, "loop_rev");
    int only = 1;
    for (int i = 0; i < XDJ_LOOP_KEYS; i++) only = only && (face(xdj_loop_key(i, m)) == X_ORANGE) == (i == 3);
    check("a 4-beat loop lights the 4, only", only);
    check("REV lit", face(xdj_rev) == X_BLUE);
    st.flags = SL_LOADED; x.loop_half_beats = 0;

    x.stems = 2; x.stem_on = 5; draw(dir, "stems");
    check("the stem column: DRUMS and HARMONICS lit, VOCAL dark", face(xdj_perform_stem(0)) == X_BLUE && face(xdj_perform_stem(1)) == X_KEY_LO && face(xdj_perform_stem(2)) == X_BLUE);
    check("the keys are narrower for it, the gap clear", lamp(xdj_hot_key(0, ms)) == X_GREEN && at(556, 290) == X_BG && at(556, 234) == X_BG);
    x.stems = 0; draw(dir, "perform_again");
    check("the column goes with the stems", at(600, 208) == X_BG && lamp(xdj_hot_key(0, m)) == X_GREEN);
    draw(dir, "list");
    x.perform = 0; draw(dir, "play_again");
    check("back on the playback screen, nothing of PERFORM is left", !memcmp(play, fb[0], sizeof play));
    printf("\n%s\n", fails ? "FAILED" : "all passed");
    return fails != 0;
}
