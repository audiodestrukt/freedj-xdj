// export.pdb's track table, and the keys table it references (see pdb.h).
#include "pdb.h"
#include <stdio.h>
#include <string.h>

namespace pdb {
namespace {
inline uint16_t le16(const uint8_t *p) { return static_cast<uint16_t>(p[0] | p[1] << 8); }
inline uint32_t le32(const uint8_t *p) { return static_cast<uint32_t>(p[0] | p[1] << 8 | p[2] << 16) | static_cast<uint32_t>(p[3]) << 24; }

constexpr uint32_t kTracks = 0;             // table type 0: tracks
constexpr uint32_t kArtists = 2;            // table type 2: artists
constexpr uint32_t kAlbums = 3;             // table type 3: albums
constexpr uint32_t kKeys = 5;               // table type 5: musical keys
constexpr uint32_t kPlTree = 7;             // table type 7: playlist tree (folders + playlists)
constexpr uint32_t kPlEntries = 8;          // table type 8: playlist entries (playlist -> track)
constexpr uint32_t kHeader = 0x28;          // the page header; the row heap follows
constexpr int kAnalyzePath = 14;            // a track row's 21 string offsets (at 0x5e): 14 = the analysis path
constexpr int kDateAdded = 10, kComment = 16, kTitle = 17, kFilePath = 20;
constexpr int kKeyId = 0x20;                // a track row's key_id (u32); the keys table names it
uint8_t page[8192];

// Up to this many keys mapped id->name (rekordbox's standard set is 24).
constexpr int kMaxKeys = 48;
struct KeyRow { uint32_t id; char name[12]; };

// A DeviceSQL string at `p` (inside the page), as ASCII: a short one (first
// byte odd: its length << 1 | 1, the byte included), or a long one (0x40
// ASCII / 0x90 UTF-16LE, then its length with the 4-byte header, a pad byte).
bool str(const uint8_t *p, const uint8_t *end, char *out, int max)
{
    if (p >= end) return false;
    int n = 0;
    if (p[0] & 1) {
        const int len = (p[0] >> 1) - 1;
        if (p + 1 + len > end) return false;
        for (int i = 0; i < len && n < max - 1; i++) out[n++] = static_cast<char>(p[1 + i]);
    } else {
        if (p + 4 > end) return false;
        const int len = le16(p + 1) - 4;
        if (len < 0 || p + 4 + len > end) return false;
        if (p[0] == 0x40) for (int i = 0; i < len && n < max - 1; i++) out[n++] = static_cast<char>(p[4 + i]);
        else if (p[0] == 0x90) for (int i = 0; i + 1 < len && n < max - 1; i += 2) { const uint16_t c = le16(p + 4 + i); out[n++] = c < 0x80 ? static_cast<char>(c) : '?'; }
        else return false;
    }
    out[n] = 0;
    return true;
}

// The same, as UTF-8 (a UTF-16 string's other characters kept, not '?').
bool str8(const uint8_t *p, const uint8_t *end, char *out, int max)
{
    if (p >= end) return false;
    if ((p[0] & 1) || p[0] == 0x40) return str(p, end, out, max);
    if (p[0] != 0x90 || p + 4 > end) return false;
    const int len = le16(p + 1) - 4;
    if (len < 0 || p + 4 + len > end) return false;
    int n = 0;
    for (int i = 0; i + 1 < len; i += 2) {
        uint32_t c = le16(p + 4 + i);
        if (c >= 0xD800 && c < 0xDC00 && i + 3 < len) {          // a surrogate pair
            const uint32_t lo = le16(p + 6 + i);
            if (lo >= 0xDC00 && lo < 0xE000) { c = 0x10000 + ((c - 0xD800) << 10) + (lo - 0xDC00); i += 2; }
        }
        const int need = c < 0x80 ? 1 : c < 0x800 ? 2 : c < 0x10000 ? 3 : 4;
        if (n + need >= max) break;
        if (need == 1) out[n++] = static_cast<char>(c);
        else if (need == 2) { out[n++] = static_cast<char>(0xC0 | c >> 6); out[n++] = static_cast<char>(0x80 | (c & 0x3F)); }
        else if (need == 3) { out[n++] = static_cast<char>(0xE0 | c >> 12); out[n++] = static_cast<char>(0x80 | (c >> 6 & 0x3F)); out[n++] = static_cast<char>(0x80 | (c & 0x3F)); }
        else { out[n++] = static_cast<char>(0xF0 | c >> 18); out[n++] = static_cast<char>(0x80 | (c >> 12 & 0x3F)); out[n++] = static_cast<char>(0x80 | (c >> 6 & 0x3F)); out[n++] = static_cast<char>(0x80 | (c & 0x3F)); }
    }
    out[n] = 0;
    return true;
}

// Names by id, from the artists or albums table.
struct Name { uint32_t id; char name[96]; };
constexpr int kMaxNames = 2048;

// The header's table list: a table's first and last page by its type.
bool table(const uint8_t *h, uint32_t ntables, uint32_t type, uint32_t &first, uint32_t &last)
{
    for (uint32_t t = 0; t < ntables; t++) {
        const uint8_t *e = h + 0x1c + 16 * t;
        if (le32(e) == type) { first = le32(e + 8); last = le32(e + 12); return true; }
    }
    return false;
}

// Walk a table's data pages (its first holds no rows), calling rowFn(row, end)
// for each present row of a page of that type.
template <class F>
void forEachRow(FILE *f, uint32_t page_size, uint32_t type, uint32_t first, uint32_t last, F rowFn)
{
    for (uint32_t pg = first, steps = 0; steps < 1u << 16; steps++) {
        if (fseek(f, static_cast<long>(pg * page_size), SEEK_SET) || fread(page, 1, page_size, f) != page_size) break;
        const uint8_t *end = page + page_size;
        const uint32_t next = le32(page + 0x0c);
        const uint8_t flags = page[0x1b];
        uint32_t rows = page[0x18];
        const uint16_t large = le16(page + 0x22);
        if (large > rows && large != 0x1fff) rows = large;
        if (le32(page + 0x08) == type && !(flags & 0x40) && rows) {
            // Row groups of 16 from the page's end, each: 16 offsets, the
            // presence flags, a padding word.
            for (uint32_t g = 0; g * 16 < rows; g++) {
                const uint8_t *ge = end - g * 0x24;
                const uint16_t present = le16(ge - 4);
                for (int i = 0; i < 16; i++) {
                    if (!(present & (1 << i))) continue;
                    const uint8_t *row = page + kHeader + le16(ge - 4 - 2 * (i + 1));
                    if (row < page + kHeader || row >= end) continue;
                    rowFn(row, end);
                }
            }
        }
        if (pg == last || next == pg) break;
        pg = next;
    }
}
} // namespace

bool tracks(const char *path, const TrackFn &fn)
{
    FILE *f = fopen(path, "r");
    if (!f) return false;
    uint8_t h[0x1c + 16 * 32];
    const size_t got = fread(h, 1, sizeof h, f);
    const uint32_t page_size = got >= 0x1c ? le32(h + 4) : 0, ntables = got >= 0x1c ? le32(h + 8) : 0;
    if (page_size < 512 || page_size > sizeof page || 0x1c + 16 * ntables > got) { fclose(f); return false; }

    uint32_t tf = 0, tl = 0, kf = 0, kl = 0;
    const bool found = table(h, ntables, kTracks, tf, tl);

    // The keys table (if any): id -> name, so a track's key_id reads out as text.
    static KeyRow keys[kMaxKeys];
    int nkeys = 0;
    if (table(h, ntables, kKeys, kf, kl))
        forEachRow(f, page_size, kKeys, kf, kl, [&](const uint8_t *row, const uint8_t *end) {
            if (nkeys >= kMaxKeys || row + 8 > end) return;
            keys[nkeys].id = le32(row);                        // name is inline after id, id2 (0x08)
            if (str(row + 8, end, keys[nkeys].name, sizeof keys[nkeys].name)) nkeys++;
        });

    // Artists: subtype (0x60, or 0x64 with a far name offset), shift, id,
    // 0x03, then the name's offset (a byte at 0x09, or a u16 at 0x0a).
    // Albums: subtype (0x80 / 0x84), shift, ?, artist id, id at 0x0c, ?,
    // 0x03, the name's offset (a byte at 0x15, or a u16 at 0x16).
    static Name artists[kMaxNames], albums[kMaxNames];
    int nart = 0, nalb = 0;
    uint32_t af = 0, al = 0;
    if (table(h, ntables, kArtists, af, al))
        forEachRow(f, page_size, kArtists, af, al, [&](const uint8_t *row, const uint8_t *end) {
            if (nart >= kMaxNames || row + 0x0c > end) return;
            const uint16_t ofs = le16(row) == 0x64 ? le16(row + 0x0a) : row[0x09];
            artists[nart].id = le32(row + 4);
            if (str8(row + ofs, end, artists[nart].name, sizeof artists[nart].name)) nart++;
        });
    if (table(h, ntables, kAlbums, af, al))
        forEachRow(f, page_size, kAlbums, af, al, [&](const uint8_t *row, const uint8_t *end) {
            if (nalb >= kMaxNames || row + 0x18 > end) return;
            const uint16_t ofs = le16(row) == 0x84 ? le16(row + 0x16) : row[0x15];
            albums[nalb].id = le32(row + 0x0c);
            if (str8(row + ofs, end, albums[nalb].name, sizeof albums[nalb].name)) nalb++;
        });
    auto named = [](const Name *t, int n, uint32_t id) -> const char * {
        if (!id) return "";
        for (int i = 0; i < n; i++) if (t[i].id == id) return t[i].name;
        return "";
    };

    if (found)
        forEachRow(f, page_size, kTracks, tf, tl, [&](const uint8_t *row, const uint8_t *end) {
            if (row + 0x5e + 2 * 21 > end) return;
            auto at = [&](int i) { return row + le16(row + 0x5e + 2 * i); };
            static char anlz[256], title[256], path[512], comment[256], added[32];
            if (!str(at(kAnalyzePath), end, anlz, sizeof anlz)) return;
            if (!str8(at(kTitle), end, title, sizeof title)) title[0] = 0;
            if (!str8(at(kFilePath), end, path, sizeof path)) path[0] = 0;
            if (!str8(at(kComment), end, comment, sizeof comment)) comment[0] = 0;
            if (!str(at(kDateAdded), end, added, sizeof added)) added[0] = 0;
            const uint32_t kid = le32(row + kKeyId);
            const char *key = "";
            for (int i = 0; i < nkeys; i++) if (keys[i].id == kid) { key = keys[i].name; break; }
            Track t{};
            t.id = le32(row + 0x48);
            t.anlz = anlz; t.key = key; t.title = title; t.path = path; t.comment = comment; t.date_added = added;
            t.artist = named(artists, nart, le32(row + 0x44));
            t.album = named(albums, nalb, le32(row + 0x40));
            t.bpm100 = le32(row + 0x38);
            t.duration_s = le16(row + 0x54);
            t.bitrate = le32(row + 0x30);
            fn(t);
        });
    fclose(f);
    return found;
}

bool playlists(const char *path, const PlaylistNodeFn &nodeFn, const PlaylistEntryFn &entryFn)
{
    FILE *f = fopen(path, "r");
    if (!f) return false;
    uint8_t h[0x1c + 16 * 32];
    const size_t got = fread(h, 1, sizeof h, f);
    const uint32_t page_size = got >= 0x1c ? le32(h + 4) : 0, ntables = got >= 0x1c ? le32(h + 8) : 0;
    if (page_size < 512 || page_size > sizeof page || 0x1c + 16 * ntables > got) { fclose(f); return false; }
    uint32_t pf = 0, pl = 0;
    // The tree: parent(0) _unknown(4) sort(8) id(0x0c) raw_is_folder(0x10) name(0x14).
    if (table(h, ntables, kPlTree, pf, pl))
        forEachRow(f, page_size, kPlTree, pf, pl, [&](const uint8_t *row, const uint8_t *end) {
            char name[128];
            if (row + 0x14 > end || !str(row + 0x14, end, name, sizeof name)) return;
            nodeFn(le32(row + 0x0c), le32(row), static_cast<int>(le32(row + 0x08)), le32(row + 0x10) != 0, name);
        });
    // The entries: entry_index(0) track_id(4) playlist_id(8).
    if (table(h, ntables, kPlEntries, pf, pl))
        forEachRow(f, page_size, kPlEntries, pf, pl, [&](const uint8_t *row, const uint8_t *end) {
            if (row + 0x0c > end) return;
            entryFn(le32(row + 0x08), le32(row + 0x04), static_cast<int>(le32(row)));
        });
    fclose(f);
    return true;
}
} // namespace pdb
