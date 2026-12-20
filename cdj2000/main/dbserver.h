// Pioneer's remote database ("dbserver") on our stick, as a player serves its
// own: what another player (or rekordbox, or freedj-3000's LINK browser and
// FOLLOW) asks for to browse our USB and to load one of its tracks.  The
// track's audio then goes over NFS (main/nfsd.cpp).
//
// TCP 12523 answers the port query ("RemoteDBServer" -> 1051); 1051 runs
// the request loop: greeting echo, setup, then menus (a request answered by
// an item count, then a render) and blobs.  Wire format and every reply's
// shape: freedj-3000's crates/dbserver (server.rs), which was checked
// against captures of CDJ-3000s and rekordbox.
//
// Served: the root menu (TRACK, PLAYLIST, FILENAME), all tracks, file
// names, the playlist tree and its playlists, a track's metadata and info
// (its path, for NFS), beat grid and overview waveform from its ANLZ file,
// and an empty cue list.  Tracks the export doesn't name (plain audio files)
// are served by file name, under IDs of ours (main/stick.cpp).  Asked for
// anything else, it answers as a player with no such data does ("no data",
// or 0x4003 for a menu).
#pragma once
#include <stdint.h>
#include "pdb.h"
#include <string>
#include <vector>

namespace dbserver {
void add_track(const pdb::Track &t);
void add_playlist_node(uint32_t id, uint32_t parent, int sort, bool folder, const char *name);
void add_playlist_entry(uint32_t playlist, uint32_t track, int idx);
void clear();      // the stick was pulled out: serve an empty database until the next one's tracks come
void begin();      // listen on 12523 and 1051, in a task of its own
}

// The other side: a linked player's database (freedj-3000's Client), for
// LINK browsing and loading. One session at a time, opened on first use;
// calls block, yielding while they wait. `ip` as the stack keeps it.
namespace dbclient {
struct Item { uint32_t id = 0; std::string label, label2, key; uint32_t type = 0, bpm100 = 0; };
bool tracks(uint32_t ip, std::vector<Item> &out);                  // ALL TRACKS (0x1004)
bool path(uint32_t ip, uint32_t id, std::string &out);             // the file's path on its media (0x2102), for NFS
bool beat_grid(uint32_t ip, uint32_t id, std::vector<uint8_t> &out); // 0x4602's blob: 20-byte header, 16 a beat
bool preview(uint32_t ip, uint32_t id, std::vector<uint8_t> &out);   // 0x4402's blob: (height, whiteness) pairs
}
