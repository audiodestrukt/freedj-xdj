// An NFSv2 client for a linked player's media, as freedj-3000's
// crates/nfs/src/lib.rs (the reference): portmap on 111, else 50111
// (rekordbox, an unprivileged OpenDeck), mountd v1 MNT "/C/", LOOKUP names in
// UTF-16LE, READs pipelined (32 in flight, matched by xid, resent after
// 400 ms). From source port 1023: a CDJ's server wants one below 1024.
//
// Our stack takes no IP fragments, so a READ asks for 1 KB (its reply one
// frame) where the reference asks 8 KB; 24 in flight (under our Ethernet
// receive ring) keep 24 KB moving.
// Calls block their caller, yielding (coop) while they wait.
#pragma once
#include <stdint.h>

namespace nfsc {
struct Fh { uint8_t b[32]; };
// Mount the player at `ip` (network order as the stack keeps it); cached per address.
bool mount(uint32_t ip);
// A '/'-separated path from the export's root: its handle and size.
bool lookup(uint32_t ip, const char *path, Fh &fh, uint32_t &size);
// `n` bytes at `off` into `dst`: the bytes read (short at the file's end), -1 on failure.
int read(uint32_t ip, const Fh &fh, uint32_t off, void *dst, uint32_t n);
// Bytes read and READs resent, since boot (the console).
void stats(uint32_t &bytes, uint32_t &resent);
void window_info(int &window, int &srtt_us);   // the last READs' server: READs in flight, smoothed round trip
} // namespace nfsc
