// The CDJ-2000's USB host (the SH7763's R8A66597-family module at
// 0xFE400000) and a mass-storage (bulk-only, SCSI) device on it: enough to
// read the stick's sectors.  Polled.  See docs/usb.md.
#pragma once
#include <stdint.h>

namespace usb {
// Wait up to `ms` for a device, reset it, enumerate it, and find a
// mass-storage interface.  True when a stick is ready to read.
bool open_stick(uint32_t ms);
// The stick's size, from READ CAPACITY: blocks and bytes per block.
uint32_t blocks();
uint32_t block_size();
// Read `count` 512-byte sectors from `lba`.  True on success.
bool read(uint32_t lba, uint32_t count, void *dst);
// The same in the background (the XDJ's DMA): read_begin sends the command
// and starts the transfer (false: can't now -- one already running, or no
// DMA: use read()); read_poll: 1 still running, 0 done, -1 failed. ≤ 128
// sectors, `dst` word-aligned. Any other call to the stick waits for it.
bool read_begin(uint32_t lba, uint32_t count, void *dst);
int read_poll();
// The data read since the last call, for the console: "N KB in M ms (DMA)".
void stats(char *line, int len);

// Hot-plug, polled (main/stick.cpp).
// A device holds a data line up (SYSSTS0.LNST J or K) on the idle port: one
// was just plugged in and has not been reset yet. Only meaningful while the
// port is idle (before open_stick, or after close).
bool line_attached();
// The controller saw the stick go (INTSTS1.DTCH) since open_stick finished.
bool detached();
// read() calls in a row that failed (0 after one that worked, or responds()).
int read_failures();
// The stick still answers a TEST UNIT READY with a status wrapper (good or
// not): it is there, whatever DTCH said.
bool responds();
// Forget the stick: its pipes NAK, the port stops sending SOFs (UACT off, as
// stock leaves an empty port), so the next stick shows on the line again.
void close();
} // namespace usb
