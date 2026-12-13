// The XDJ-1000MK2's DSP (a TI C6747) from the main board: boot our program
// (dsp/audio_c6747.s) through its host port (UHPI) and feed it PCM.  See
// docs/audio.md.
//
// The host port sits on the SH7724's area 6 (CS6, 0x18000000; 0xB8000000
// uncached), four 32-bit registers 256 KB apart: HPIC, HPIA (the DSP address
// of the next data access), HPID with HPIA moving on by 4 after each access,
// HPID with HPIA left alone.  The bus is 16 bits wide, so a write to HPIC
// carries its half-word twice.  To start the DSP: our program into L2, its
// entry in the boot word (0x11800000), then DSPINT.  As cdj-nxs2-qemu's
// board model and TI's UHPI guide (SPRUFL8) have it.
#include "dsp.h"
#include "../dsp/stems/shared.h"   // the stems program's addresses and jobs
#include "stemstream.h"
#include "stream.h"
#include "tmu.h"
#include "con.h"
#include <string.h>
#include <stddef.h>
#include <stdio.h>

extern "C" const uint8_t dsp_image[], dsp_image_end[];   // build/dsp_stems.bin (main/dsp_blob.S)
extern "C" const uint8_t dsp_monitor[], dsp_monitor_end[];   // build/dsp_monitor.bin

namespace dsp {
namespace {
constexpr uint32_t kHpi = 0xB8000000u;          // area 6, P2
volatile uint32_t &hpic() { return *reinterpret_cast<volatile uint32_t *>(kHpi); }
volatile uint32_t &hpia() { return *reinterpret_cast<volatile uint32_t *>(kHpi + 0x40000); }
volatile uint32_t &hpid_inc() { return *reinterpret_cast<volatile uint32_t *>(kHpi + 0x80000); }
volatile uint32_t &hpid() { return *reinterpret_cast<volatile uint32_t *>(kHpi + 0xC0000); }
constexpr uint32_t kHwob = 0x00010001u, kDspint = 0x00020002u;

constexpr uint32_t kBoot = 0x11800000u, kLoad = DSPX_ENTRY, kCtl = DSPX_CTL, kRing = DSPX_RING;
constexpr uint32_t kMonitor = 0x11818000u, kMbox = 0x11818100u;   // dsp/monitor_c6747.s
constexpr uint32_t kMonMagic = 0x4D4A4446u, kStop = 0x504F5453u;  // 'FDJM' (waiting), 'STOP'
constexpr uint32_t kInt15Vec = 0x118001E0u, kStockVecMvkh = 0x006002EAu;   // stock's ISTP + 15 * 32; its MVKH 0xC005 (at +8)
constexpr uint32_t kMagic = 0x314A4446u, kMask = 8191;

uint32_t rd(uint32_t a) { hpia() = a; return hpid(); }
void wr(uint32_t a, uint32_t v) { hpia() = a; hpid() = v; }
} // namespace

// Without our program on the DSP (a deck after a takeover: see boot()),
// nothing on the host port is ours: the words at the control block are
// stock's, changing under us, and the playhead (engine heardMs, from
// queued()) jumped about with them. Then a silent sink stands in: it takes
// 44.1 kHz of frames by the clock, so a deck still plays, scrolls and keeps
// time, just without sound.
namespace {
bool running;
bool engine_on;                                 // the render engine (render_engine())
uint32_t cmd_w;                                 // commands written
struct Sink {
    int q = 0;                                  // frames queued
    uint64_t played = 0;                        // frames taken
    int64_t at = 0;
    void tick()
    {
        const int64_t now = tmu_us64();
        if (!at) at = now;
        const int64_t n = (now - at) * 44100 / 1000000;
        if (n <= 0) return;
        at += n * 1000000 / 44100;
        played += static_cast<uint64_t>(n);
        q = n >= q ? 0 : q - static_cast<int>(n);
    }
} sink;
constexpr int kSinkFrames = (kMask + 1) / 2 - 1;
} // namespace

namespace {
void load(uint32_t at, const uint8_t *p, uint32_t n)
{
    hpia() = at;
    for (uint32_t i = 0; i < n; i += 4) {
        uint32_t w = 0;
        memcpy(&w, p + i, n - i < 4 ? n - i : 4);
        hpid_inc() = w;
    }
}

bool waitFor(uint32_t a, uint32_t v, int ms)
{
    const int64_t until = tmu_us64() + ms * 1000;
    while (tmu_us64() < until) if (rd(a) == v) return true;
    return false;
}

// Our programs start from a resident monitor (dsp/monitor_c6747.s) at the
// start of the L2 stock leaves unused: it waits in its mailbox for an entry
// address, so a program of ours can be loaded and started again with no
// power cycle (resetting the chip from the host port hangs MAIN's bus).
// To get the monitor waiting:
// - stock's program running (after a takeover; its INT15 vector at
//   0x118001E0 holds MVKH 0xC005 at +8): load the monitor and point
//   INT15's vector at it (MVK/MVKH into B0, B B0, NOP 5); DSPINT, which
//   stock takes as INT15 (INTMUX3 event 0x22), then starts it;
// - our program running ('FDJ1' in its control block): ask it to stop, and
//   it goes back to the monitor;
// - nothing running (the boot ROM: power-on, the emulator): the boot word.
// All of L2 below 0x11818000 is stock's live state: loading over it
// wrecked stock's program and then locked up the host port.
bool monitor()
{
    if (rd(kMbox) == kMonMagic) return true;
    if (rd(kCtl) == kMagic) {
        wr(kCtl + 16, kStop);
        if (waitFor(kMbox, kMonMagic, 200)) return true;
    }
    load(kMonitor, dsp_monitor, static_cast<uint32_t>(dsp_monitor_end - dsp_monitor));
    if (rd(kInt15Vec + 8) == kStockVecMvkh) {
        const uint32_t vec[8] = {
            0x0000002Au | (kMonitor & 0xFFFFu) << 7,   // mvk  .S2 entry, b0
            0x0000006Au | (kMonitor >> 16) << 7,       // mvkh .S2 entry, b0
            0x00000362u,                               // b    .S2 b0
            0x00008000u,                               // nop  5
            0, 0, 0, 0,                                // nop
        };
        hpia() = kInt15Vec;
        for (uint32_t w : vec) hpid_inc() = w;
    } else {
        wr(kBoot, kMonitor);
    }
    hpic() = kHwob | kDspint;
    return waitFor(kMbox, kMonMagic, 500);
}
} // namespace

// How fast the host port moves words, each way (for the stems: pages to
// the DSP, PCM back): 16 KB into the ring and back, its write index left
// alone, so nothing of it plays.
uint32_t portWriteKBs, portReadKBs, portBad;
void measure()
{
    constexpr uint32_t kWords = 4096;
    int64_t t0 = tmu_us64();
    hpia() = kRing;
    for (uint32_t i = 0; i < kWords; i++) hpid_inc() = i;
    const int64_t tw = tmu_us64() - t0;
    t0 = tmu_us64();
    hpia() = kRing;
    uint32_t bad = 0;
    for (uint32_t i = 0; i < kWords; i++) bad += hpid_inc() != i;
    const int64_t tr = tmu_us64() - t0;
    portWriteKBs = static_cast<uint32_t>(16000000 / (tw ? tw : 1));
    portReadKBs = static_cast<uint32_t>(16000000 / (tr ? tr : 1));
    portBad = bad;
}

bool boot()
{
    hpic() = kHwob;                             // half-words in order, as the firmware sets it
    if (!monitor()) return running = false;
    load(kLoad, dsp_image, static_cast<uint32_t>(dsp_image_end - dsp_image));
    wr(kCtl, 0);                                // no stale magic from before
    int32_t taps[16];                           // the stems' rate halving: the same filter as ours
    StemStream::halfbandQ14(taps);
    wr(DSPX_HDR, 0);
    hpia() = DSPX_HDR + 16;
    for (int32_t t : taps) hpid_inc() = static_cast<uint32_t>(t);
    hpia() = DSPX_ENG_IN;                       // the engine's blocks from zero: no commands, empty rings
    for (int i = 0; i < 64; i++) hpid_inc() = 0;
    cmd_w = 0; engine_on = false;
    wr(kMbox + 4, kLoad);                       // go
    const int64_t until = tmu_us64() + 500000;
    while (tmu_us64() < until) {
        if (rd(kCtl) != kMagic) continue;
        // The render engine answers once its first poll has run.
        while (tmu_us64() < until && rd(DSPX_ENG_OUT) != DSPX_VERSION) {}
        engine_on = rd(DSPX_ENG_OUT) == DSPX_VERSION;
        con_printf("dsp: %s\n", engine_on ? "the audio engine runs on the DSP" : "the DSP plays the PCM we send");
        measure();
        return running = true;
    }
    return running = false;
}

int room()
{
    if (!running) { sink.tick(); return kSinkFrames - sink.q; }
    const uint32_t w = rd(kCtl + 4), r = rd(kCtl + 8);
    return static_cast<int>(((r - w - 1) & kMask) / 2);
}

// The render engine (render_engine()): commands we have written, the
// DSP's count of those it rendered.
namespace {
int pending() { return static_cast<int>(cmd_w - rd(DSPX_ENG_OUT + offsetof(dspx_eng_out, cmd_r))); }
}

int queued()
{
    if (!running) { sink.tick(); return sink.q; }
    const uint32_t w = rd(kCtl + 4), r = rd(kCtl + 8);
    const int pcm = static_cast<int>(((w - r) & kMask) / 2);
    return engine_on ? pcm + pending() * static_cast<int>(DSPX_BLOCK) : pcm;
}

void push(const int16_t *lr, int frames)
{
    if (!running) { sink.tick(); sink.q += frames; return; }
    uint32_t w = rd(kCtl + 4);
    hpia() = kRing + 4 * w;
    for (int i = 0; i < 2 * frames; i++) {
        hpid_inc() = static_cast<uint32_t>(static_cast<uint16_t>(lr[i])) << 16;
        w = (w + 1) & kMask;
        if (w == 0) hpia() = kRing;             // the ring wraps: the host port's address doesn't
    }
    wr(kCtl + 4, w);                            // after the samples: the DSP sees them whole
}

void flush()
{
    if (!running) { sink.q = 0; return; }
    if (engine_on) { wr(DSPX_ENG_IN + offsetof(dspx_eng_in, flush_to), cmd_w); return; }   // the DSP drops them
    wr(kCtl + 4, rd(kCtl + 8));
}

static_assert(sizeof(dspx_cmd) <= 128 && offsetof(dspx_cmd, pos) == 16 && offsetof(dspx_cmd, speed) == 56, "the DSP's layout");
static_assert(sizeof(dspx_job) <= 128, "a job's slot");
static_assert(sizeof(dspx_eng_in) == 128 && sizeof(dspx_eng_out) == 128 && offsetof(dspx_eng_out, kl_pos) == 16, "the DSP's layout");

bool render_engine() { return engine_on; }

int render_room()
{
    if (!engine_on) return 0;
    const uint32_t w = rd(kCtl + 4), r = rd(kCtl + 8);
    const int pcm_room = static_cast<int>(((r - w - 1) & kMask) / 2);
    const int p = pending();
    if (p >= static_cast<int>(DSPX_NCMD) - 1) return 0;
    return pcm_room - p * static_cast<int>(DSPX_BLOCK);
}

void render(void *cmd)
{
    dspx_cmd &c = *static_cast<dspx_cmd *>(cmd);
    c.seq = cmd_w;
    const uint32_t *w = reinterpret_cast<const uint32_t *>(&c);
    hpia() = DSPX_CMD(cmd_w);
    for (size_t i = 0; i < sizeof c / 4; i++) hpid_inc() = w[i];
    cmd_w++;
    wr(DSPX_ENG_IN + offsetof(dspx_eng_in, cmd_w), cmd_w);     // after the command: the DSP sees it whole
}

void ring_write(int k, int32_t first, const int16_t *lr, int n)
{
    uint32_t slot = static_cast<uint32_t>(first) & (DSPX_RFRAMES - 1);
    hpia() = DSPX_RING_AT(k) + 4 * slot;
    for (int i = 0; i < n; i++) {
        hpid_inc() = static_cast<uint32_t>(static_cast<uint16_t>(lr[2 * i])) | static_cast<uint32_t>(static_cast<uint16_t>(lr[2 * i + 1])) << 16;
        if (++slot == DSPX_RFRAMES) { slot = 0; hpia() = DSPX_RING_AT(k); }
    }
}

void ring_publish(int k, int32_t lo, int32_t hi)
{
    hpia() = DSPX_ENG_IN + offsetof(dspx_eng_in, lo) + 4 * k;
    hpid() = static_cast<uint32_t>(lo);
    hpia() = DSPX_ENG_IN + offsetof(dspx_eng_in, hi) + 4 * k;
    hpid() = static_cast<uint32_t>(hi);
}

void track_frames(uint32_t n) { if (engine_on) wr(DSPX_ENG_IN + offsetof(dspx_eng_in, frames), n); }

bool render_state(RenderState &st)
{
    if (!engine_on) return false;
    dspx_eng_out o{};
    uint32_t *w = reinterpret_cast<uint32_t *>(&o);
    hpia() = DSPX_ENG_OUT;
    for (size_t i = 0; i < 8; i++) w[i] = hpid_inc();          // up to render_cycles
    st.kl_pos = o.kl_pos; st.kl_held = o.kl_held; st.hits = o.hits; st.misses = o.misses; st.cycles = o.render_cycles;
    return true;
}

int pcm_read(int16_t *lr, int max)
{
    static uint32_t at;
    static bool primed;
    if (!engine_on) return 0;
    const uint32_t w = rd(kCtl + 4);
    if (!primed) { at = w; primed = true; return 0; }
    int n = static_cast<int>(((w - at) & kMask) / 2);
    if (n > max) { at = (w - 2 * static_cast<uint32_t>(max)) & kMask; n = max; }
    hpia() = kRing + 4 * at;
    for (int i = 0; i < 2 * n; i++) {
        lr[i] = static_cast<int16_t>(hpid_inc() >> 16);
        at = (at + 1) & kMask;
        if (at == 0) hpia() = kRing;
    }
    return n;
}

const char *port_speed()
{
    static char b[64];
    if (!portWriteKBs) return "";
    snprintf(b, sizeof b, ", host port w %u r %u KB/s%s", (unsigned)portWriteKBs, (unsigned)portReadKBs, portBad ? " BAD" : "");
    return b;
}

uint32_t halves() { if (!running) { sink.tick(); return static_cast<uint32_t>(sink.played / 16); } return rd(kCtl + 12); }
// The stems' pages, decoded by our DSP program (dsp/stems/main.c): its
// jobs, through the host port.
namespace {
struct DspStems : StemOffload {
    void write(int role, uint32_t at, const uint8_t *p, uint32_t n) override
    {
        if (at == 0) inSum[role] = 0;
        hpia() = DSPX_IN(role) + at;
        for (uint32_t i = 0; i < n; i += 4) {
            uint32_t w = 0;
            memcpy(&w, p + i, n - i < 4 ? n - i : 4);
            if (i + 4 <= n) inSum[role] += w;        // (the DSP sums whole words of in_len)
            hpid_inc() = w;
        }
    }
    uint32_t inSum[DSPX_ROLES] = {};
    bool direct() const override { return engine_on; }
    void post(int role, const uint8_t *si, uint32_t len, uint32_t pageFrames, uint32_t flags, int32_t srcBase, int32_t outFirst,
              int32_t t0, int32_t offset, uint32_t midRate, uint32_t trackRate) override
    {
        const uint32_t j = DSPX_JOB(role);
        wr(j + offsetof(dspx_job, mid_rate), midRate);
        wr(j + offsetof(dspx_job, track_rate), trackRate);
        wr(j + offsetof(dspx_job, t0), static_cast<uint32_t>(t0));
        wr(j + offsetof(dspx_job, offset), static_cast<uint32_t>(offset));
        wr(j + offsetof(dspx_job, flags), flags);
        wr(j + offsetof(dspx_job, in_len), len);
        wr(j + offsetof(dspx_job, page_frames), pageFrames);
        wr(j + offsetof(dspx_job, src_base), static_cast<uint32_t>(srcBase));
        wr(j + offsetof(dspx_job, out_first), static_cast<uint32_t>(outFirst));
        uint8_t b[36] = {};
        memcpy(b, si, 34);
        hpia() = j + offsetof(dspx_job, streaminfo);
        for (int i = 0; i < 36; i += 4) { uint32_t w; memcpy(&w, b + i, 4); hpid_inc() = w; }
        wr(j + offsetof(dspx_job, state), DSPX_POSTED);           // last: the job is whole
    }
    int poll(int role, int32_t &outFirst, uint32_t &outCount, uint32_t &err) override
    {
        const uint32_t j = DSPX_JOB(role);
        const uint32_t st = rd(j + offsetof(dspx_job, state));
        if (st == DSPX_DONE) {
            const bool direct = rd(j + offsetof(dspx_job, flags)) & DSPX_DIRECT;
            outFirst = static_cast<int32_t>(rd(j + (direct ? offsetof(dspx_job, t_next) : offsetof(dspx_job, out_first))));
            outCount = rd(j + offsetof(dspx_job, out_count));
            jobCycles += rd(j + offsetof(dspx_job, cycles));
            wr(j + offsetof(dspx_job, state), DSPX_IDLE);
            return 1;
        }
        if (st == DSPX_ERROR) {
            err = rd(j + offsetof(dspx_job, err));
            con_printf("dsp: role %d page error %u at byte %u of %u; words sum %08x here, %08x there\n", role,
                       static_cast<unsigned>(err), static_cast<unsigned>(rd(j + offsetof(dspx_job, err_at))),
                       static_cast<unsigned>(rd(j + offsetof(dspx_job, in_len))), static_cast<unsigned>(inSum[role]),
                       static_cast<unsigned>(rd(j + offsetof(dspx_job, in_sum))));
            wr(j + offsetof(dspx_job, state), DSPX_IDLE);
            return -1;
        }
        return 0;
    }
    void read(int role, uint32_t from, int16_t *lr, uint32_t frames) override
    {
        hpia() = DSPX_OUT(role) + 4 * from;
        for (uint32_t i = 0; i < frames; i++) {
            const uint32_t w = hpid_inc();
            lr[2 * i] = static_cast<int16_t>(w & 0xFFFF);
            lr[2 * i + 1] = static_cast<int16_t>(w >> 16);
        }
    }
    uint64_t jobCycles = 0;
} dspStems;

// The track's decode, by our DSP program (dsp/stems/track.c).
struct DspTrack : TrackOffload {
    static_assert(sizeof(dspx_tjob) == 64 + 4 * DSPX_TMAXFR && DSPX_TMAXFR == kMaxFrames && DSPX_TIN_BYTES == kInBytes, "the DSP's layout");
    static_assert(DSPX_TFRAMES * 4 >= (32u << 20), "the ring holds engine.cpp's window");
    static_assert(+kFlac == +DSPX_T_FLAC && +kMp3 == +DSPX_T_MP3 && +kPcm == +DSPX_T_PCM && +kMono == +DSPX_T_MONO
                  && +kReset == +DSPX_T_RESET && kFlacInfo == DSPX_TFLAC_INFO, "the track job's flags and FLAC header, both sides");
    void write(const void *p, uint32_t n) override
    {
        const uint8_t *b = static_cast<const uint8_t *>(p);
        hpia() = DSPX_TIN;
        for (uint32_t i = 0; i < n; i += 4) {
            uint32_t w = 0;
            memcpy(&w, b + i, n - i < 4 ? n - i : 4);
            hpid_inc() = w;
        }
    }
    void post(uint32_t flags, const uint32_t *offs, uint32_t nfr, uint32_t len, uint32_t skip, size_t first, uint32_t count,
              uint32_t spf) override
    {
        const uint32_t w[8] = {DSPX_IDLE, flags, len, nfr, skip, static_cast<uint32_t>(first), count, spf};
        hpia() = DSPX_TJOB;
        for (uint32_t v : w) hpid_inc() = v;
        hpia() = DSPX_TJOB + offsetof(dspx_tjob, off);
        for (uint32_t i = 0; i < nfr; i++) hpid_inc() = offs[i];
        wr(DSPX_TJOB, DSPX_POSTED);                                 // last: the job is whole
        posted++;
    }
    int poll() override
    {
        const uint32_t st = rd(DSPX_TJOB);
        if (st == DSPX_DONE) { cycles += rd(DSPX_TJOB + offsetof(dspx_tjob, cycles)); wr(DSPX_TJOB, DSPX_IDLE); return 1; }
        if (st == DSPX_ERROR) {
            con_printf("dsp: track job refused (%u)\n", static_cast<unsigned>(rd(DSPX_TJOB + offsetof(dspx_tjob, err))));
            wr(DSPX_TJOB, DSPX_IDLE);
            return -1;
        }
        return 0;
    }
    void peaks(uint8_t *out, uint32_t bins) override
    {
        hpia() = DSPX_TPEAKS;
        for (uint32_t i = 0; i < bins; i += 4) {
            const uint32_t w = hpid_inc();
            memcpy(out + i, &w, bins - i < 4 ? bins - i : 4);
        }
    }
    bool read(size_t frame, int16_t *lr, size_t n) const override
    {
        uint32_t slot = static_cast<uint32_t>(frame) & (DSPX_TFRAMES - 1);
        hpia() = DSPX_TRACK + 4 * slot;
        for (size_t i = 0; i < n; i++) {
            const uint32_t w = hpid_inc();
            lr[2 * i] = static_cast<int16_t>(w & 0xFFFF);
            lr[2 * i + 1] = static_cast<int16_t>(w >> 16);
            if (++slot == DSPX_TFRAMES) { slot = 0; hpia() = DSPX_TRACK; }
        }
        return true;
    }
    void length(size_t frames) override { track_frames(static_cast<uint32_t>(frames)); }
    uint64_t cycles = 0;
    uint32_t posted = 0;
} dspTrack;
} // namespace

TrackOffload *track_offload() { return engine_on ? &dspTrack : nullptr; }

int load_pct()
{
    static uint32_t now0, work0;
    if (!running || rd(DSPX_HDR) != DSPX_MAGIC) return -1;
    const uint32_t now = rd(DSPX_HDR + offsetof(dspx_hdr, now)), work = rd(DSPX_HDR + offsetof(dspx_hdr, work));
    const uint32_t dn = now - now0, dw = work - work0;
    now0 = now; work0 = work;
    if (!dn || dw > dn) return -1;
    return static_cast<int>(static_cast<uint64_t>(dw) * 100 / dn);
}

StemOffload *stem_offload()
{
    return running && rd(DSPX_HDR) == DSPX_MAGIC ? &dspStems : nullptr;
}

} // namespace dsp
