#!/usr/bin/env python3
"""A minimal rekordbox export.pdb for the tests, written from scratch: the
header page, and a track table of one empty page and one page of rows.
Only what a reader needs to tie a track's rekordbox ID to its paths (the ID
at 0x48, the 21 string offsets at 0x5e: 14 the analysis path, 17 the title,
19 the file name, 20 the file path).  Layout as Deep Symmetry documents it.

  export_pdb([(id, "/Contents/a.wav", "/PIONEER/USBANLZ/P001/00000001/ANLZ0000.DAT", "Title"), ...])
"""
import struct

PAGE = 4096


def _string(s):
    b = s.encode("ascii")
    if len(b) < 126:
        return bytes([(len(b) + 1) << 1 | 1]) + b          # short ASCII: length with the header byte, odd
    return struct.pack("<BHB", 0x40, len(b) + 4, 0) + b      # long ASCII


def _track_row(tid, path, anlz, title, key_id=0):
    strings = [""] * 21
    strings[14], strings[17], strings[19], strings[20] = anlz, title, path.rsplit("/", 1)[-1], path
    head = bytearray(0x5e + 2 * 21)
    struct.pack_into("<HH", head, 0, 0x24, 0)
    struct.pack_into("<I", head, 0x08, 44100)               # sample rate
    struct.pack_into("<I", head, 0x20, key_id)              # key_id -> keys table
    struct.pack_into("<I", head, 0x38, 12000)               # tempo x 100
    struct.pack_into("<I", head, 0x48, tid)
    body = bytearray()
    for i, s in enumerate(strings):
        struct.pack_into("<H", head, 0x5e + 2 * i, len(head) + len(body))
        body += _string(s)
    row = bytes(head + body)
    return row + b"\0" * (-len(row) % 4)


def _key_row(kid, name):
    row = struct.pack("<II", kid, kid) + _string(name)
    return row + b"\0" * (-len(row) % 4)


def _pl_tree_row(pid, parent, sort, folder, name):
    # parent(0) unknown(4) sort(8) id(0x0c) raw_is_folder(0x10) name(0x14)
    row = struct.pack("<IIIII", parent, 0, sort, pid, 1 if folder else 0) + _string(name)
    return row + b"\0" * (-len(row) % 4)


def _pl_entry_row(playlist, track, idx):
    return struct.pack("<III", idx, track, playlist)        # entry_index, track_id, playlist_id


def _page(index, kind, next_page, rows, flags):
    p = bytearray(PAGE)
    heap, offsets = bytearray(), []
    for r in rows:
        offsets.append(len(heap))
        heap += r
    assert 0x28 + len(heap) + 0x24 * ((len(rows) + 15) // 16) <= PAGE, "rows overflow the page"
    struct.pack_into("<IIII", p, 0, 0, index, kind, next_page)
    struct.pack_into("<IIBBBB", p, 0x10, 1, 0, len(rows) & 0xff, 0, 0, flags)
    struct.pack_into("<HHHHHH", p, 0x1c, PAGE - 0x28 - len(heap), len(heap), 0, len(rows), 0, 0)
    p[0x28:0x28 + len(heap)] = heap
    for g in range((len(rows) + 15) // 16):                  # row groups from the page's end
        end = PAGE - g * 0x24
        group = offsets[g * 16:g * 16 + 16]
        for i, off in enumerate(group):
            struct.pack_into("<H", p, end - 4 - 2 * (i + 1), off)
        struct.pack_into("<HH", p, end - 4, (1 << len(group)) - 1, 0)
    return bytes(p)


def export_pdb(tracks, keys=None, playlists=None, playlist_entries=None):
    """tracks: (id, path, anlz, title[, key_id]).  keys: [(id, name)].
    playlists: [(id, parent, sort, folder, name)] (the tree, type 7).
    playlist_entries: [(playlist, track, idx)] (type 8)."""
    tables = [(0, [_track_row(*t) for t in tracks])]        # (table_type, rows)
    if keys:             tables.append((5, [_key_row(*k) for k in keys]))
    if playlists:        tables.append((7, [_pl_tree_row(*p) for p in playlists]))
    if playlist_entries: tables.append((8, [_pl_entry_row(*e) for e in playlist_entries]))

    head = bytearray(PAGE)
    # Two pages per table (an empty candidate, then the rows), numbered from 1.
    laid, pg = [], 1
    for i, (typ, rows) in enumerate(tables):
        struct.pack_into("<IIII", head, 0x1c + 16 * i, typ, 0, pg, pg + 1)   # type, _, first, last
        laid.append((pg, typ, rows)); pg += 2
    # unknown, page size, ntables, next unused page, unknown, sequence, gap.
    struct.pack_into("<IIIIIII", head, 0, 0, PAGE, len(tables), pg, 5, 1, 0)

    out = bytes(head)
    for first, typ, rows in laid:
        out += _page(first, typ, first + 1, [], 0x64)        # empty candidate
        out += _page(first + 1, typ, first + 2, rows, 0x34)  # the rows
    return out
