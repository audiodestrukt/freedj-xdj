// USB host (Renesas R8A66597 family, the SH7763's USB module; its register
// set as the SH7724/SH7763 manuals give it) and bulk-only mass storage.
//
// Control transfers run on the DCP (pipe 0): the setup packet from
// USBREQ/USBVAL/USBINDX/USBLENG on SUREQ, the data stage through CFIFO with
// PID = BUF, the status stage with CCPL.  Bulk runs on pipe 1 (OUT) and
// pipe 2 (IN), one ≤1 KB buffer at a time (a pipe's buffer: see docs/usb.md).
#include "usb.h"
#include "board.h"
#include "tmu.h"
#include "con.h"
#include <string.h>
#include <stdio.h>

namespace usb {
namespace {
constexpr uint32_t kBase = BOARD_USB_BASE;
inline volatile uint16_t &r16(uint32_t o) { return *reinterpret_cast<volatile uint16_t *>(kBase + o); }
inline volatile uint32_t &r32(uint32_t o) { return *reinterpret_cast<volatile uint32_t *>(kBase + o); }
constexpr uint32_t SYSCFG = 0x00, SYSSTS0 = 0x04, DVSTCTR0 = 0x08, CFIFO = 0x14, CFIFOSEL = 0x20, CFIFOCTR = 0x22,
    INTENB1 = 0x32, INTSTS1 = 0x42, BRDYSTS = 0x46, NRDYSTS = 0x48, BEMPSTS = 0x4A, USBREQ = 0x54, USBVAL = 0x56,
    USBINDX = 0x58, USBLENG = 0x5A, DCPCFG = 0x5C, DCPMAXP = 0x5E, DCPCTR = 0x60, PIPESEL = 0x64, PIPECFG = 0x68,
    PIPEBUF = 0x6A, PIPEMAXP = 0x6C;
inline uint32_t PIPECTR(int n) { return 0x70 + 2 * (n - 1); }
inline uint32_t PIPETRE(int n) { return 0x90 + 4 * (n - 1); }
inline uint32_t PIPETRN(int n) { return 0x92 + 4 * (n - 1); }
// DTCH / ATTCH: the port saw a device go / come (host mode).
constexpr uint16_t DTCH = 0x1000, ATTCH = 0x0800;
constexpr uint16_t FRDY = 0x2000, BCHG = 0x4000, SIGN = 0x0020, SACK = 0x0010, USBRST = 0x0040, UACT = 0x0010,
    SUREQ = 0x4000, CCPL = 0x0004, PID_BUF = 0x0001, SQCLR = 0x0100, BVAL = 0x8000, BCLR = 0x4000, DTLN = 0x0FFF;
constexpr int kOut = 1, kIn = 2;

uint8_t addr_, ep_out_, ep_in_;
uint16_t mps0_ = 8, mps_out_ = 64, mps_in_ = 64;
uint32_t blocks_, block_size_ = 512, tag_ = 1;
uint32_t stat_us, stat_bytes;
int read_fails;                                // read() calls in a row that failed (read_failures)
const char *scsi_why = "";                     // where the last SCSI command failed, for the console                   // data phases since the last stats(): time and bytes

bool wait(uint32_t reg, uint16_t mask, uint32_t ms)
{
    const int64_t until = tmu_us64() + static_cast<int64_t>(ms) * 1000;
    while (!(r16(reg) & mask)) if (tmu_us64() > until) return false;
    return true;
}

// MBW = 32 bits (0x0800): our FIFO accesses are words. In 8-bit mode (what
// a bare pipe number selects) the real controller moves one byte per access
// however wide it is, so word reads came up short; the emulator ignores MBW.
void fifo_select(int pipe)
{
    r16(CFIFOSEL) = static_cast<uint16_t>(pipe | 0x0800);
    for (int i = 0; i < 10000 && (r16(CFIFOSEL) & 0xF) != (pipe & 0xF); i++) {}
}

int fifo_read(uint8_t *dst, int max)
{
    int n = r16(CFIFOCTR) & DTLN, got = 0;
    if (n > max) n = max;
    while (got + 4 <= n) { uint32_t w = r32(CFIFO); memcpy(dst + got, &w, 4); got += 4; }
    if (got < n) { uint32_t w = r32(CFIFO); memcpy(dst + got, &w, n - got); got = n; }
    return got;
}

void fifo_write(const uint8_t *src, int n)
{
    // The port takes data only once FRDY says the pipe is on it (as Linux's
    // r8a66597 waits): uncached we never got here that soon; cached, the
    // first words of a CBW were lost and the stick stalled every command.
    for (const int64_t until = tmu_us64() + 10000; !(r16(CFIFOCTR) & FRDY) && tmu_us64() < until;) {}
    int i = 0;
    for (; i + 4 <= n; i += 4) { uint32_t w; memcpy(&w, src + i, 4); r32(CFIFO) = w; }
    // The odd tail bytes: byte stores with MBW still 32-bit, little-endian
    // lanes from the top (as Linux's r8a66597_write_fifo). Switching MBW to
    // 8-bit mid-packet lost them on the deck: 28 of a CBW's 31 bytes went out.
    const int adj = (r16(CFIFOSEL) & 0x0100) ? 0 : 3;   // BIGEND
    for (int k = 0; i < n; i++, k++) *reinterpret_cast<volatile uint8_t *>(kBase + CFIFO + adj - (k & adj)) = src[i];
    r16(CFIFOCTR) = BVAL;
}

// One control transfer on the DCP.  `data` in or out per bmRequestType bit 7.
// A control transfer that failed, with the controller's state: for bring-up.
int fail(const char *stage)
{
    static int n;
    if (n++ < 8)
        con_printf("usb: control failed at %s: INTSTS1 %04x DCPCTR %04x DVSTCTR0 %04x BRDYSTS %04x BEMPSTS %04x CFIFOSEL %04x CFIFOCTR %04x\n",
                   stage, r16(INTSTS1), r16(DCPCTR), r16(DVSTCTR0), r16(BRDYSTS), r16(BEMPSTS), r16(CFIFOSEL), r16(CFIFOCTR));
    return -1;
}

// Set the DCP up for the next stage: NAK first (a pipe may not go from STALL
// straight to BUF), then DATA1, as every control data and status stage
// starts (Linux's r8a66597-hcd does the same). Stock leaves the toggle and
// PID wherever its last transfer did; the emulator never minded.
void dcp_stage(uint16_t ctr)
{
    if ((r16(DCPCTR) & 3) == 3) r16(DCPCTR) = 2;   // out of STALL11 by STALL10 (as Linux)
    r16(DCPCTR) = 0;                            // PID = NAK
    r16(DCPCTR) = 0x0080;                       // SQSET: DATA1
    r16(DCPCTR) = ctr;
}

int control(uint8_t type, uint8_t req, uint16_t value, uint16_t index, uint16_t len, uint8_t *data)
{
    const bool in = type & 0x80;
    r16(DCPMAXP) = static_cast<uint16_t>(addr_ << 12 | mps0_);
    r16(INTSTS1) = static_cast<uint16_t>(~(SACK | SIGN));
    r16(USBREQ) = static_cast<uint16_t>(req << 8 | type);
    r16(USBVAL) = value; r16(USBINDX) = index; r16(USBLENG) = len;
    r16(DCPCTR) = SUREQ;
    if (!wait(INTSTS1, SACK | SIGN, 100) || (r16(INTSTS1) & SIGN)) return fail("setup");
    int got = 0;
    if (len && in) {
        r16(DCPCFG) = 0;                        // data stage in
        fifo_select(0);
        r16(CFIFOCTR) = BCLR;                   // no stale FRDY may pass for data
        r16(BRDYSTS) = static_cast<uint16_t>(~1u);
        dcp_stage(PID_BUF);
        while (got < len) {
            // FRDY, not BRDYSTS: on the deck the data lands in the FIFO
            // (FRDY, DTLN) without BRDYSTS ever latching; the emulator sets both.
            if (!wait(CFIFOCTR, FRDY, 200)) return fail("data in");
            r16(DCPCTR) = 0;                    // PID NAK: no more IN tokens past what we asked for
            r16(BRDYSTS) = static_cast<uint16_t>(~1u);
            const int n = fifo_read(data + got, len - got);
            got += n;
            if (n < mps0_) break;                // a short packet ends the stage
            if (got < len) r16(DCPCTR) = PID_BUF;   // the toggle carries on (SQMON)
        }
        r16(CFIFOCTR) = BCLR;                   // drop what we didn't ask for
        r16(DCPCFG) = 0;                        // status stage: OUT, the other way
    } else if (len) {
        r16(DCPCFG) = 0x0010;                   // data stage out
        fifo_select(0x20);                      // ISEL: the CPU writes the DCP
        fifo_write(data, len);
        r16(BEMPSTS) = static_cast<uint16_t>(~1u);
        dcp_stage(PID_BUF);
        if (!wait(BEMPSTS, 1, 200)) return fail("data out");
        got = len;
        r16(DCPCFG) = 0;                        // status stage: IN
    } else {
        r16(DCPCFG) = 0x0010;                   // no data stage: the status stage is an IN
    }
    // The status stage, host side (as Linux's r8a66597-hcd): after an IN data
    // stage, a zero-length OUT; otherwise a zero-length IN. CCPL is a
    // function-mode bit the host ignores; the emulator's model wants it.
    r16(BEMPSTS) = static_cast<uint16_t>(~1u);
    r16(BRDYSTS) = static_cast<uint16_t>(~1u);
    if (len && in) {
        r16(DCPCFG) = 0x0010;                   // OUT
        fifo_select(0x20);
        r16(CFIFOCTR) = BCLR | BVAL;            // a zero-length packet
    } else {
        r16(DCPCFG) = 0;                        // IN
        fifo_select(0);
        r16(CFIFOCTR) = BCLR;                   // nothing stale may pass for the ZLP
    }
    dcp_stage(CCPL | PID_BUF);
    const int64_t until = tmu_us64() + 200000;
    // Done when the zero-length OUT has left (BEMPSTS, or DCPCTR.BSTS back
    // to 1: the buffer is the CPU's again) or the zero-length IN has arrived
    // (BRDYSTS, or FRDY); on the deck the STS flags don't latch.
    if (len && in) {
        tmu_delay_us(50);                                       // let BSTS drop first (a timed wait: the code runs cached now)
        while (!(r16(BEMPSTS) & 1) && !(r16(DCPCTR) & 0x8000))
            if (tmu_us64() > until) return fail("status");
    } else {
        while (!(r16(BRDYSTS) & 1) && !(r16(CFIFOCTR) & FRDY))
            if (tmu_us64() > until) return fail("status");
        r16(CFIFOCTR) = BCLR;                   // drop the zero-length IN
    }
    r16(BEMPSTS) = static_cast<uint16_t>(~1u);
    r16(BRDYSTS) = static_cast<uint16_t>(~1u);
    return got;
}

void pipe_setup(int pipe, bool out, uint8_t ep, uint16_t mps)
{
    r16(PIPESEL) = static_cast<uint16_t>(pipe);
    // TYPE bulk (01), BFRE 0, DBLB 0, CNTMD, SHTNAK for IN, DIR, EPNUM.
    r16(PIPECFG) = static_cast<uint16_t>(0x4000 | 0x0100 | (out ? 0x0010 : 0x0080) | (ep & 0x0F));
    r16(PIPEBUF) = static_cast<uint16_t>(((1024 / 64 - 1) << 10) | (8 + 16 * (pipe - 1)));   // 1 KB from block 8 on
    r16(PIPEMAXP) = static_cast<uint16_t>(addr_ << 12 | mps);
    r16(PIPECTR(pipe)) = SQCLR;                 // DATA0, PID NAK
}

// Bulk transfers poll the pipe itself (FRDY, PIPEnCTR.BSTS) as well as the
// BRDY / BEMP status bits: on the deck the status bits don't always latch.
void bulk_diag(const char *what, int pipe)
{
    static int n;
    if (n++ < 6)
        con_printf("usb: bulk %s: PIPECTR %04x BRDYSTS %04x NRDYSTS %04x BEMPSTS %04x CFIFOSEL %04x CFIFOCTR %04x\n", what,
                   r16(PIPECTR(pipe)), r16(BRDYSTS), r16(NRDYSTS), r16(BEMPSTS), r16(CFIFOSEL), r16(CFIFOCTR));
}

bool bulk_out(const uint8_t *src, int len)
{
    fifo_select(kOut);
    r16(CFIFOCTR) = BCLR;
    fifo_write(src, len);
    r16(BEMPSTS) = static_cast<uint16_t>(~(1u << kOut));
    r16(NRDYSTS) = static_cast<uint16_t>(~(1u << kOut));
    r16(PIPECTR(kOut)) = PID_BUF;
    tmu_delay_us(50);                                   // let BSTS drop (timed: the code runs cached now)
    const int64_t until = tmu_us64() + 500000;
    bool ok = true;
    while (!(r16(BEMPSTS) & (1u << kOut)) && !(r16(PIPECTR(kOut)) & 0x8000)) {
        if ((r16(PIPECTR(kOut)) & 3) == 3 || tmu_us64() > until) { ok = false; break; }
    }
    if (!ok) bulk_diag("out", kOut);
    r16(PIPECTR(kOut)) = 0;
    return ok;
}

// Read exactly `len` (≤ 1024) bytes from the IN pipe.
int bulk_in(uint8_t *dst, int len)
{
    r16(PIPETRE(kIn)) = 0x0100;                 // TRCLR
    r16(PIPETRN(kIn)) = static_cast<uint16_t>((len + mps_in_ - 1) / mps_in_);
    r16(PIPETRE(kIn)) = 0x0200;                 // TRENB
    r16(NRDYSTS) = static_cast<uint16_t>(~(1u << kIn));
    r16(BRDYSTS) = static_cast<uint16_t>(~(1u << kIn));
    fifo_select(kIn);
    r16(PIPECTR(kIn)) = PID_BUF;
    int got = 0;
    while (got < len) {
        const int64_t until = tmu_us64() + 1000000;
        bool ready = false;
        while (!(ready = (r16(CFIFOCTR) & FRDY) != 0)) {
            if ((r16(PIPECTR(kIn)) & 3) == 3 || tmu_us64() > until) break;
        }
        if (!ready) { bulk_diag("in", kIn); break; }
        r16(BRDYSTS) = static_cast<uint16_t>(~(1u << kIn));
        const int n = fifo_read(dst + got, len - got);
        if (!n) { r16(CFIFOCTR) = BCLR; break; }
        got += n;
        if (n % mps_in_) break;                 // short packet: the device ended it
    }
    r16(PIPECTR(kIn)) = 0;
    r16(PIPETRE(kIn)) = 0;
    return got;
}

// Bulk-only reset recovery (BOT 5.3.4): Mass Storage Reset, then clear the
// halt on both bulk endpoints and start both pipes' toggles at DATA0.
void reset_recovery()
{
    control(0x21, 0xFF, 0, 0, 0, nullptr);
    control(0x02, 1, 0, ep_in_ | 0x80, 0, nullptr);
    control(0x02, 1, 0, ep_out_, 0, nullptr);
    for (int p = kOut; p <= kIn; p++) {
        if ((r16(PIPECTR(p)) & 3) == 3) r16(PIPECTR(p)) = 2;
        r16(PIPECTR(p)) = 0;
        r16(PIPECTR(p)) = SQCLR;
    }
    fifo_select(kOut);
    r16(CFIFOCTR) = BCLR;
}

#if BOARD_XDJ1000MK2
// The data phase by DMA, as stock reads the stick: DMAC0 channel 0 drains
// this block's D0FIFO (request MID/RID 0xAB, USB1 D0FIFO, as Linux's
// setup-sh7724.c has it) straight into `dst`, the pipe left on BUF for the
// whole command (PIPEnTRN packets). The CPU only waits for the end; no
// FIFO copies, no NAK between 1 KB pieces. False if it didn't finish (the
// caller falls back to reading by the CPU).
constexpr uint32_t SAR0 = 0xFE008020, DAR0 = 0xFE008024, TCR0 = 0xFE008028, CHCR0 = 0xFE00802C, DMAOR = 0xFE008060,
    DMARS0 = 0xFE009000, D0FIFO = 0x100, D0FIFOSEL = 0x28, D0FIFOCTR = 0x2A;
inline volatile uint32_t &p32(uint32_t a) { return *reinterpret_cast<volatile uint32_t *>(a); }
inline volatile uint16_t &p16(uint32_t a) { return *reinterpret_cast<volatile uint16_t *>(a); }
bool dma_ok = true, dma_failed_once;
void reset_recovery();

void dma_arm(uint8_t *dst, uint32_t len)
{
    // Out of the operand cache first (written back and dropped): the DMAC
    // writes memory, and a dirty line written back later would undo it.
    const uintptr_t a0 = reinterpret_cast<uintptr_t>(dst) & ~31u, a1 = reinterpret_cast<uintptr_t>(dst) + len;
    for (uintptr_t a = a0; a < a1; a += 32) asm volatile("ocbp @%0" : : "r"(a) : "memory");

    p32(CHCR0) = 0;                                     // stopped, TE clear
    p16(DMAOR) = 0x0001;                                // DME, AE / NMIF clear
    p16(DMARS0) = static_cast<uint16_t>((p16(DMARS0) & 0xFF00) | 0xAB);
    p32(SAR0) = (BOARD_USB_BASE + D0FIFO) & 0x1FFFFFFFu;
    p32(DAR0) = reinterpret_cast<uintptr_t>(dst) & 0x1FFFFFFFu;
    p32(TCR0) = len / 4;
    // DM increment, SM fixed, RS = the DMARS request, TS 32-bit, DE.
    p32(CHCR0) = 0x4000 | 0x0800 | 0x0010 | 0x0001;

    r16(PIPETRE(kIn)) = 0x0100;                         // TRCLR
    r16(PIPETRN(kIn)) = static_cast<uint16_t>(len / mps_in_);
    r16(PIPETRE(kIn)) = 0x0200;                         // TRENB
    r16(NRDYSTS) = static_cast<uint16_t>(~(1u << kIn));
    r16(BRDYSTS) = static_cast<uint16_t>(~(1u << kIn));
    r16(D0FIFOSEL) = static_cast<uint16_t>(kIn | 0x0800 | 0x1000);   // MBW 32, DREQE
    for (int i = 0; i < 10000 && (r16(D0FIFOSEL) & 0xF) != kIn; i++) {}
    r16(PIPECTR(kIn)) = PID_BUF;
}

// 1 still moving, 0 all of it in, -1 stopped short (the pipe stalled).
int dma_state() { return (p32(CHCR0) & 2) ? 0 : (r16(PIPECTR(kIn)) & 3) == 3 ? -1 : 1; }

void dma_stop(uint32_t len, bool done)
{
    if (!done) {
        static int n;
        if (n++ < 4)
            con_printf("usb: DMA read of %u stopped with %u words left: CHCR %08x DMAOR %04x PIPECTR %04x D0FIFOCTR %04x\n",
                       static_cast<unsigned>(len), static_cast<unsigned>(p32(TCR0)), static_cast<unsigned>(p32(CHCR0)),
                       p16(DMAOR), r16(PIPECTR(kIn)), r16(D0FIFOCTR));
    }
    p32(CHCR0) = 0;
    r16(D0FIFOSEL) = 0;
    r16(PIPECTR(kIn)) = 0;
    r16(PIPETRE(kIn)) = 0;
}

bool dma_in(uint8_t *dst, uint32_t len)
{
    dma_arm(dst, len);
    const int64_t until = tmu_us64() + 1000000;
    int st;
    while ((st = dma_state()) == 1 && tmu_us64() < until) {}
    dma_stop(len, st == 0);
    return st == 0;
}

bool csw_ok(uint32_t tag)
{
    uint8_t csw[13];
    if (bulk_in(csw, 13) != 13) { scsi_why = "no CSW"; return false; }
    uint32_t sig, ctag;
    memcpy(&sig, csw, 4); memcpy(&ctag, csw + 4, 4);
    if (sig != 0x53425355u || ctag != tag) { scsi_why = "CSW out of step"; return false; }
    if (csw[12]) { scsi_why = "command failed (status 1)"; return false; }
    return true;
}

// A read in the background (read_begin / read_poll): the command sent and
// the DMA armed; the CPU comes back for the end.
enum class Bg { Idle, Busy, Done, Failed };
Bg bg = Bg::Idle;
uint32_t bg_tag, bg_len;
int64_t bg_until;

// Bring a background read to its end (its status kept for read_poll):
// everything else that talks to the stick waits for it first.
void bg_step()
{
    if (bg != Bg::Busy) return;
    const int st = dma_state();
    if (st == 1 && tmu_us64() < bg_until) return;
    dma_stop(bg_len, st == 0);
    if (st == 0 && csw_ok(bg_tag)) { bg = Bg::Done; return; }
    bg = Bg::Failed;
    dma_ok = false;
    con_printf("usb: DMA off, reading by the CPU\n");
    reset_recovery();
}
void settle() { while (bg == Bg::Busy) bg_step(); }
#endif

// One SCSI command over bulk-only transport.  Data IN into `data`.
bool scsi(const uint8_t *cdb, int cdb_len, uint8_t *data, uint32_t data_len)
{
    uint8_t cbw[31] = {0x55, 0x53, 0x42, 0x43};
    const uint32_t tag = tag_++;
    memcpy(cbw + 4, &tag, 4);
    memcpy(cbw + 8, &data_len, 4);
    cbw[12] = data_len ? 0x80 : 0x00;
    cbw[14] = static_cast<uint8_t>(cdb_len);
    memcpy(cbw + 15, cdb, cdb_len);
    if (!bulk_out(cbw, 31)) { scsi_why = "CBW"; return false; }
    // The data phase in pieces bulk_in takes (≤ 1024 bytes; the toggle
    // carries on between them), one command for all of it.
#if BOARD_XDJ1000MK2
    if (dma_ok && data_len >= 512 && data_len % mps_in_ == 0 && !(reinterpret_cast<uintptr_t>(data) & 3)) {
        const int64_t t0 = tmu_us64();
        if (!dma_in(data, data_len)) {
            dma_ok = false;                             // by the CPU from now on
            con_printf("usb: DMA off, reading by the CPU\n");
            return false;                               // (the caller's retry recovers the stick)
        }
        stat_us += static_cast<uint32_t>(tmu_us64() - t0); stat_bytes += data_len;
        return csw_ok(tag);
    }
#endif
    const int64_t t0 = tmu_us64();
    for (uint32_t got = 0; got < data_len;) {
        const int k = static_cast<int>(data_len - got > 1024 ? 1024 : data_len - got);
        if (bulk_in(data + got, k) != k) { scsi_why = "data"; return false; }
        got += static_cast<uint32_t>(k);
    }
    stat_us += static_cast<uint32_t>(tmu_us64() - t0); stat_bytes += data_len;
    uint8_t csw[13];
    if (bulk_in(csw, 13) != 13) { scsi_why = "no CSW"; return false; }
    uint32_t sig, ctag;
    memcpy(&sig, csw, 4); memcpy(&ctag, csw + 4, 4);
    if (sig != 0x53425355u || ctag != tag) { scsi_why = "CSW out of step"; return false; }
    if (csw[12]) { scsi_why = "command failed (status 1)"; return false; }
    return true;
}
} // namespace

bool open_stick(uint32_t ms)
{
    con_printf("usb: before SYSCFG %04x SYSSTS0 %04x DVSTCTR0 %04x\n", r16(SYSCFG), r16(SYSSTS0), r16(DVSTCTR0));
    // Nothing carried over from a stick before this one (hot-plug: main/stick.cpp).
    addr_ = 0; ep_out_ = ep_in_ = 0; mps_out_ = mps_in_ = 64; blocks_ = 0; block_size_ = 512; read_fails = 0;
#if BOARD_XDJ1000MK2
    // A program before us (a reload mid-read) may have left the DMA running
    // and the IN pipe on D0FIFO: a pipe on one FIFO port can't be selected
    // on another, and every read by the CPU then failed (READ CAPACITY).
    p32(CHCR0) = 0;
    r16(D0FIFOSEL) = 0;
    r16(0x2C) = 0;                              // D1FIFOSEL
    bg = Bg::Idle; dma_ok = true; dma_failed_once = false;   // each stick gets DMA again
#endif
    // SCKE | HSE | DCFM (host) | DRPD (pull-downs) | USBE (the R8A66597 layout).
    // HSE lets the reset's chirp pick high speed: without it the stick ran
    // at full speed, 12 Mbit/s, about 1 MB/s read (stock reads it at high).
    r16(SYSCFG) = 0x04E1;
    r16(INTSTS1) = 0;
    // BCHG tells us when a device comes or goes, DTCH that it went (hot-plug:
    // detached()); SACK / SIGN end a setup stage. Enabled so the real
    // controller latches them (Linux's driver does); the CPU's interrupts
    // stay masked, we poll.
    r16(INTENB1) = BCHG | DTCH | SACK | SIGN;
    // Same for the pipes' ready / empty flags: with their enables clear the
    // real controller never sets BRDYSTS / BEMPSTS (the data sat in the FIFO,
    // FRDY set, with BRDYSTS 0). Every pipe: the bulk pipes need them too.
    r16(0x36) = 0x03FF;                         // BRDYENB
    r16(0x3A) = 0x03FF;                         // BEMPENB
    r16(0x38) = 0x03FF;                         // NRDYENB
    // A device already attached (stock enumerated it before the takeover)
    // raises no BCHG. At full or low speed the line state (SYSSTS0.LNST)
    // shows it; at high speed the idle line reads SE0 (LNST 0), but
    // DVSTCTR0.RHST still holds the speed it reset to.
    if (!wait(INTSTS1, BCHG, ms) && !(r16(SYSSTS0) & 3) && !(r16(DVSTCTR0) & 7)) {
        con_printf("usb: no device (SYSCFG %04x SYSSTS0 %04x DVSTCTR0 %04x INTSTS1 %04x)\n",
                   r16(SYSCFG), r16(SYSSTS0), r16(DVSTCTR0), r16(INTSTS1));
        return false;
    }
    r16(INTSTS1) = static_cast<uint16_t>(~BCHG);
    r16(DVSTCTR0) = USBRST;                     // bus reset, 50 ms
    tmu_delay_us(50000);
    r16(DVSTCTR0) = UACT;                       // SOFs on
    tmu_delay_us(20000);
    // Each device address's speed (DEVADDn.USBSPD, as Linux's r8a66597-hcd
    // sets it): stock enumerated the stick at high speed and left 0xC0 in
    // DEVADD0/1, so our full-speed SETUPs went out at the wrong speed and
    // the stick never ACKed (SIGN). Set them from the speed the reset chose.
    const uint16_t rhst = r16(DVSTCTR0) & 7;
    const uint16_t spd = rhst == 1 ? 0x0040 : rhst == 3 ? 0x00C0 : 0x0080;
    r16(0xD0) = spd;                            // DEVADD0: the default address
    r16(0xD2) = spd;                            // DEVADD1: the address we assign
    con_printf("usb: after reset DVSTCTR0 %04x SYSSTS0 %04x, speed %u\n", r16(DVSTCTR0), r16(SYSSTS0), rhst);

    addr_ = 0;
    mps0_ = 8;
    uint8_t d[256];
    int dn = control(0x80, 6, 0x0100, 0, 8, d);
    if (dn < 8) { con_printf("usb: no device descriptor (%d bytes)\n", dn); return false; }
    mps0_ = d[7] ? d[7] : 8;
    if (control(0x00, 5, 1, 0, 0, nullptr) < 0) { con_printf("usb: SET_ADDRESS refused\n"); return false; }
    addr_ = 1;
    tmu_delay_us(5000);
    if (control(0x80, 6, 0x0100, 0, 18, d) < 18) { con_printf("usb: full device descriptor failed\n"); return false; }
    con_printf("usb: device %04x:%04x\n", d[8] | d[9] << 8, d[10] | d[11] << 8);
    if (control(0x80, 6, 0x0200, 0, 9, d) < 9) return false;
    const int total = d[2] | d[3] << 8;
    if (control(0x80, 6, 0x0200, 0, static_cast<uint16_t>(total > 255 ? 255 : total), d) < 9) return false;
    // Find a mass-storage interface (class 8, SCSI transparent 6, bulk-only 0x50) and its bulk endpoints.
    bool msc = false;
    for (int i = 0; i + 2 <= total && i < 255; i += d[i] ? d[i] : 1) {
        if (d[i + 1] == 4) msc = d[i + 5] == 8 && d[i + 6] == 6 && d[i + 7] == 0x50;
        if (msc && d[i + 1] == 5 && (d[i + 3] & 3) == 2) {
            const uint16_t mps = static_cast<uint16_t>(d[i + 4] | d[i + 5] << 8);
            if (d[i + 2] & 0x80) { ep_in_ = d[i + 2] & 0x0F; mps_in_ = mps; }
            else { ep_out_ = d[i + 2] & 0x0F; mps_out_ = mps; }
        }
    }
    if (!ep_in_ || !ep_out_) { con_printf("usb: not a mass-storage stick\n"); return false; }
    if (control(0x00, 9, d[5], 0, 0, nullptr) < 0) { con_printf("usb: SET_CONFIGURATION failed\n"); return false; }
    con_printf("usb: config %u, bulk out ep%u in ep%u, %u/%u bytes\n", d[5], ep_out_, ep_in_, mps_out_, mps_in_);
    pipe_setup(kOut, true, ep_out_, mps_out_);
    pipe_setup(kIn, false, ep_in_, mps_in_);
    tmu_delay_us(100000);                       // some sticks want a moment after SET_CONFIGURATION

    const uint8_t tur[6] = {0};
    for (int i = 0; i < 10 && !scsi(tur, 6, nullptr, 0); i++) { reset_recovery(); tmu_delay_us(100000); }
    const uint8_t cap_cmd[10] = {0x25};
    uint8_t cap[8];
    // A stick left mid-command (a reload during a read) may answer with a
    // pending condition first: REQUEST SENSE clears it, then try again.
    bool cap_ok = false;
    for (int i = 0; i < 5 && !(cap_ok = scsi(cap_cmd, 10, cap, 8)); i++) {
        con_printf("usb: READ CAPACITY failed (%s), sense and retry\n", scsi_why);
        reset_recovery();
        const uint8_t rs[6] = {0x03, 0, 0, 0, 18, 0};
        uint8_t sense[18];
        if (scsi(rs, 6, sense, 18)) con_printf("usb: sense key %x asc %02x ascq %02x\n", sense[2] & 15, sense[12], sense[13]);
        tmu_delay_us(100000);
    }
    if (!cap_ok) { con_printf("usb: READ CAPACITY failed\n"); return false; }
    blocks_ = (static_cast<uint32_t>(cap[0]) << 24 | cap[1] << 16 | cap[2] << 8 | cap[3]) + 1;
    block_size_ = static_cast<uint32_t>(cap[4]) << 24 | cap[5] << 16 | cap[6] << 8 | cap[7];
    con_printf("usb: stick ready, %u blocks of %u bytes (%u MB)\n", blocks_, block_size_,
               static_cast<unsigned>((static_cast<uint64_t>(blocks_) * block_size_) >> 20));
    // The bus reset drove the line to SE0, which may have latched DTCH: only
    // a detach from here on counts (detached()).
    r16(INTSTS1) = static_cast<uint16_t>(~(DTCH | ATTCH | BCHG));
    return block_size_ == 512;
}

bool line_attached() { return (r16(SYSSTS0) & 3) != 0; }
bool detached() { return (r16(INTSTS1) & DTCH) != 0; }
int read_failures() { return read_fails; }

bool responds()
{
#if BOARD_XDJ1000MK2
    settle();
#endif
    if (!ep_in_ || !ep_out_) return false;
    r16(INTSTS1) = static_cast<uint16_t>(~DTCH);   // asked afresh: a stick that answers was a false alarm
    uint8_t cbw[31] = {0x55, 0x53, 0x42, 0x43};
    const uint32_t tag = tag_++;
    memcpy(cbw + 4, &tag, 4);
    cbw[14] = 6;                                   // TEST UNIT READY: no data phase, the CDB all zeros
    if (!bulk_out(cbw, 31)) return false;
    uint8_t csw[13];
    if (bulk_in(csw, 13) != 13) return false;
    uint32_t sig;
    memcpy(&sig, csw, 4);
    if (sig != 0x53425355u) return false;
    read_fails = 0;                                // passed or failed (UNIT ATTENTION, say): someone answered
    return true;
}

void close()
{
#if BOARD_XDJ1000MK2
    if (bg == Bg::Busy) dma_stop(bg_len, true);    // gone mid-read: stop the channel, no complaint
    bg = Bg::Idle;
    r16(D0FIFOSEL) = 0;
#endif
    for (int p = kOut; p <= kIn; p++) {
        if ((r16(PIPECTR(p)) & 3) == 3) r16(PIPECTR(p)) = 2;   // out of STALL by STALL10, as reset_recovery
        r16(PIPECTR(p)) = 0;                       // PID NAK
        r16(PIPETRE(p)) = 0;
    }
    fifo_select(0);
    r16(CFIFOCTR) = BCLR;
    r16(DVSTCTR0) = 0;                             // UACT off: no SOFs to an empty port (stock's idle value)
    addr_ = 0; ep_out_ = ep_in_ = 0; blocks_ = 0;
    r16(INTSTS1) = static_cast<uint16_t>(~(DTCH | ATTCH | BCHG));
}

uint32_t blocks() { return blocks_; }
void stats(char *line, int len)
{
#if BOARD_XDJ1000MK2
    const char *how = dma_ok ? "DMA" : "CPU";
#else
    const char *how = "CPU";
#endif
    snprintf(line, static_cast<size_t>(len), "%u KB in %u ms (%s)", static_cast<unsigned>(stat_bytes / 1024),
             static_cast<unsigned>(stat_us / 1000), how);
    stat_us = stat_bytes = 0;
}
uint32_t block_size() { return block_size_; }

bool read(uint32_t lba, uint32_t count, void *dst)
{
    if (!blocks_) return false;                         // no stick (never opened, or pulled out: close())
#if BOARD_XDJ1000MK2
    settle();
#endif
    uint8_t *p = static_cast<uint8_t *>(dst);
    while (count) {
        const uint32_t n = count > 64 ? 64 : count;    // 32 KB a command
        const uint8_t cdb[10] = {0x28, 0, static_cast<uint8_t>(lba >> 24), static_cast<uint8_t>(lba >> 16),
                                 static_cast<uint8_t>(lba >> 8), static_cast<uint8_t>(lba), 0, 0,
                                 static_cast<uint8_t>(n), 0};
        if (!scsi(cdb, 10, p, n * 512)) {
#if BOARD_XDJ1000MK2
            // DMA just gave up: recover the stick and read it by the CPU.
            if (dma_ok || !dma_failed_once) {
                if (!dma_ok) dma_failed_once = true;
                reset_recovery();
                if (scsi(cdb, 10, p, n * 512)) { lba += n; count -= n; p += n * 512; continue; }
            }
#endif
            read_fails++;
            return false;
        }
        lba += n; count -= n; p += n * 512;
    }
    read_fails = 0;
    return true;
}
#if BOARD_XDJ1000MK2
bool read_begin(uint32_t lba, uint32_t count, void *dst)
{
    if (!blocks_ || bg != Bg::Idle || !dma_ok || !count || count > 128 || (reinterpret_cast<uintptr_t>(dst) & 3) || mps_in_ % 4)
        return false;
    const int64_t t0 = tmu_us64();
    const uint32_t len = count * 512;
    const uint8_t cdb[10] = {0x28, 0, static_cast<uint8_t>(lba >> 24), static_cast<uint8_t>(lba >> 16),
                             static_cast<uint8_t>(lba >> 8), static_cast<uint8_t>(lba), 0, 0,
                             static_cast<uint8_t>(count), 0};
    uint8_t cbw[31] = {0x55, 0x53, 0x42, 0x43};
    bg_tag = tag_++;
    memcpy(cbw + 4, &bg_tag, 4);
    memcpy(cbw + 8, &len, 4);
    cbw[12] = 0x80;
    cbw[14] = 10;
    memcpy(cbw + 15, cdb, 10);
    if (!bulk_out(cbw, 31)) return false;
    dma_arm(static_cast<uint8_t *>(dst), len);
    bg = Bg::Busy; bg_len = len; bg_until = tmu_us64() + 1000000;
    stat_us += static_cast<uint32_t>(tmu_us64() - t0); stat_bytes += len;
    return true;
}

int read_poll()
{
    const int64_t t0 = tmu_us64();
    bg_step();
    stat_us += static_cast<uint32_t>(tmu_us64() - t0);
    switch (bg) {
    case Bg::Busy: return 1;
    case Bg::Done: bg = Bg::Idle; return 0;
    case Bg::Failed: bg = Bg::Idle; return -1;
    default: return -1;
    }
}
#else
bool read_begin(uint32_t, uint32_t, void *) { return false; }
int read_poll() { return -1; }
#endif
} // namespace usb
