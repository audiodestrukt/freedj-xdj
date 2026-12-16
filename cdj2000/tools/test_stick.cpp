// main/stick.cpp's hot-plug state machine on the host, against a fake port,
// file system and deck, with a clock the test moves: the paths the emulator
// can't reach (a stick that stops answering without the controller seeing it
// go, a false alarm, failing reads) as well as the ones it can.
//
//   make test-stick
#include "stick.h"
#include "usb.h"
#include "fat.h"
#include "pdb.h"
#include "rekordbox.h"
#include "engine.h"
#include "dbserver.h"
#include "nfsd.h"
#include "con.h"
#include "tmu.h"
#include <stdarg.h>
#include <stdio.h>
#include <string>

// ---- the fakes ------------------------------------------------------------
namespace {
int64_t now_us = 1000000;
std::string log_text;                   // the console since the last take()

struct Port {
    bool line = false;                  // a device holds a data line up
    bool enumerates = true;             // open_stick succeeds with a device in
    bool fat = true;                    // mount() succeeds
    bool dtch = false;                  // the controller saw it go
    int read_fails = 0;
    bool answers = true;                // TEST UNIT READY gets its status
    bool open = false;                  // between open_stick and close
} port;

struct Count { int open, close, mount, unmount, eject, clear, nfsd, dbserver, responds, added; } n;

std::string take() { std::string s; s.swap(log_text); return s; }
bool said(const std::string &s, const char *what) { return s.find(what) != std::string::npos; }
} // namespace

int64_t tmu_us64(void) { return now_us; }
int con_printf(const char *fmt, ...)
{
    char b[512];
    va_list ap;
    va_start(ap, fmt);
    const int k = vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    log_text += b;
    return k;
}

namespace usb {
bool open_stick(uint32_t) { n.open++; port.open = port.line && port.enumerates; port.dtch = false; port.read_fails = 0; return port.open; }
bool line_attached() { return !port.open && port.line; }
bool detached() { return port.dtch; }
int read_failures() { return port.read_fails; }
bool responds() { n.responds++; if (port.answers) { port.dtch = false; port.read_fails = 0; } return port.answers && port.line; }
void close() { n.close++; port.open = false; }
} // namespace usb

namespace fat {
bool mount() { n.mount++; return port.fat; }
void unmount() { n.unmount++; }
} // namespace fat

namespace pdb {
bool tracks(const char *, const TrackFn &) { return false; }
bool playlists(const char *, const PlaylistNodeFn &, const PlaylistEntryFn &) { return false; }
} // namespace pdb

namespace rekordbox {
void scan(const char *, const TrackFn &fn) { fn("/usb/Contents/a.wav", "/usb/PIONEER/USBANLZ/P001/00000001/ANLZ0000.DAT", 120.0f); }
} // namespace rekordbox

namespace engine {
void add_track(const char *, const char *, float, uint32_t, const char *) { n.added++; }
void add_playlist_node(uint32_t, uint32_t, int, bool, const char *) {}
void add_playlist_entry(uint32_t, uint32_t, int) {}
void eject() { n.eject++; }
} // namespace engine

namespace dbserver {
void add_track(const pdb::Track &) {}
void add_playlist_node(uint32_t, uint32_t, int, bool, const char *) {}
void add_playlist_entry(uint32_t, uint32_t, int) {}
void clear() { n.clear++; }
void begin() { n.dbserver++; }
} // namespace dbserver

namespace nfsd {
void begin() { n.nfsd++; }
} // namespace nfsd

// ---- the test -------------------------------------------------------------
namespace {
int fails;
void check(const char *name, bool ok, const std::string &detail = "")
{
    printf("%s %s%s%s\n", ok ? "ok  " : "FAIL", name, ok || detail.empty() ? "" : "  -- ", ok ? "" : detail.c_str());
    if (!ok) fails++;
}

void run(int ms)                        // the main loop, for ms of the clock, a pass every 10 ms
{
    for (int t = 0; t < ms; t += 10) {
        now_us += 10000;
        stick::service();
    }
}

void plug() { port = Port{}; port.line = true; }
} // namespace

int main()
{
    // Boot with the port empty.
    stick::begin();
    std::string s = take();
    check("boot, no stick: waits for one", said(s, "usb: waiting for a stick") && !stick::mounted(), s);
    run(1000);
    check("... and polls without opening anything", n.open == 1 && take().empty());

    // A stick plugged in: debounced, then opened, mounted and scanned.
    plug();
    run(100);
    s = take();
    check("plugged in: seen on the line", said(s, "usb: a device on the port"), s);
    check("... not opened before it has settled (200 ms)", n.open == 1 && !stick::mounted());
    run(200);
    s = take();
    check("... then opened, mounted and scanned", n.open == 2 && n.mount == 1 && stick::mounted() && n.added == 1, s);
    check("... the network services started", n.nfsd == 1 && n.dbserver == 1);

    // Mounted, answering: the heartbeat (every 2 s) keeps it.
    const int r0 = n.responds;
    run(10000);
    check("a stick that answers is kept, asked every 2 s", stick::mounted() && n.eject == 0 && n.responds - r0 == 5,
          std::to_string(n.responds - r0) + " asks in 10 s");

    // One missed heartbeat isn't enough; a miss, an answer, a miss neither.
    port.answers = false;
    run(2000);
    check("one missed heartbeat: kept", stick::mounted() && n.eject == 0);
    port.answers = true;
    run(2000);
    port.answers = false;
    run(2000);
    check("miss, answer, miss: kept (two in a row count)", stick::mounted() && n.eject == 0);

    // Two in a row, and the controller never saw it go: ejected.
    run(2000);
    s = take();
    check("two missed heartbeats in a row, no DTCH: ejected", !stick::mounted() && n.eject == 1, s);
    check("... the deck, the dbserver, the FAT and the port all let go",
          n.clear == 1 && n.unmount >= 1 && n.close >= 1 && said(s, "usb: stick removed"), s);

    // DTCH on a stick that still answers: a glitch, kept (said once).
    port = Port{};
    plug();
    run(400);
    check("plugged in again: mounted", stick::mounted());
    check("... the network services not started twice", n.nfsd == 1 && n.dbserver == 1);
    take();
    port.dtch = true;
    run(200);
    port.dtch = true;
    run(200);
    s = take();
    check("DTCH but it still answers: kept", stick::mounted() && n.eject == 1 && said(s, "usb: the stick still answers; kept"), s);
    check("... said once", s.find("still answers") == s.rfind("still answers"), s);

    // Reads failing, and it doesn't answer: ejected without waiting for the heartbeat.
    port.read_fails = 2;
    port.answers = false;
    run(100);
    check("two failed reads and no answer: ejected at once", !stick::mounted() && n.eject == 2);
    take();

    // A device that can't be used: two tries, then left alone until pulled out.
    port = Port{};
    plug();
    port.fat = false;
    const int open0 = n.open;
    run(1000);
    s = take();
    check("no FAT: tried twice, then given up on", n.open - open0 == 2 && said(s, "usb: can't use this device"),
          std::to_string(n.open - open0) + " tries; " + s);
    check("... each failed try lets go of the port", !port.open && !stick::mounted());
    run(5000);
    check("... and not tried again while it stays in", n.open - open0 == 2);
    port.line = false;
    run(300);
    check("pulled out: not free before half a second", !said(log_text, "usb: port empty"));
    run(300);
    s = take();
    check("... then the port is free", said(s, "usb: port empty"), s);
    plug();
    run(400);
    check("and the next stick mounts", stick::mounted());

    // Boot again with a device in that doesn't come up (it never enumerates):
    // the boot's try counts, so one more, not two.
    port.read_fails = 2;
    port.answers = false;
    run(100);
    take();
    port = Port{};
    plug();
    port.enumerates = false;
    const int open1 = n.open;
    stick::begin();
    s = take();
    check("boot with a device that doesn't come up: waits", !stick::mounted() && said(s, "usb: waiting for a stick"), s);
    run(1000);
    s = take();
    check("... one more try, then given up on", n.open - open1 == 2 && said(s, "can't use this device"),
          std::to_string(n.open - open1) + " tries in all; " + s);

    printf("\n%s\n", fails ? (std::to_string(fails) + " failed").c_str() : "all passed");
    return fails ? 1 : 0;
}
