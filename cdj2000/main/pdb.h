// The track table of a rekordbox export (PIONEER/rekordbox/export.pdb):
// each track's rekordbox ID beside its analysis file's path, so the deck
// can name the loaded track in its Link status by the ID a peer will look
// up in the same export.  Layout as Deep Symmetry documents it ("Database
// Exports") and rekordcrate reads it: 4 KB pages in linked lists, one per
// table; rows in a heap after a 0x28-byte page header, found through row
// groups at the page's end.  Read with stdio (main/files.cpp).
#pragma once
#include <stdint.h>
#include <functional>

namespace pdb {
// Every track row: its ID, the analysis path as stored ("/PIONEER/USBANLZ/...DAT")
// and its musical key ("" if none), looked up in the export's keys table.
// False when there is no export or it can't be read.
using TrackFn = std::function<void(uint32_t id, const char *anlz, const char *key)>;
bool tracks(const char *path, const TrackFn &fn);

// The playlist tree (folders and playlists) and the entries that fill them.
// A node is a folder when `folder` is set, else a playlist; `parent` is 0 at
// the root.  An entry maps a playlist to a track ID, in `idx` order.  False
// when there is no export or it can't be read (missing tables are not an error).
using PlaylistNodeFn = std::function<void(uint32_t id, uint32_t parent, int sort, bool folder, const char *name)>;
using PlaylistEntryFn = std::function<void(uint32_t playlist, uint32_t track, int idx)>;
bool playlists(const char *path, const PlaylistNodeFn &nodeFn, const PlaylistEntryFn &entryFn);
} // namespace pdb
