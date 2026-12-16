// The dbserver (see dbserver.h).
#include "dbserver.h"
#include "net_hw.h"
#include "coop.h"
#include "con.h"
#include "prolink.h"
#include "rekordbox.h"
#include "tmu.h"
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>
#include <algorithm>

namespace dbserver {
namespace {
constexpr uint16_t kQueryPort = 12523, kDbPort = 1051;
constexpr uint32_t kMagic = 0x872349ae;

namespace kind {
constexpr uint16_t SETUP = 0x0000, ROOT_MENU = 0x1000, ALL_TRACKS = 0x1004, FILENAME_MENU = 0x1013, PLAYLIST = 0x1105,
                   METADATA = 0x2002, ARTWORK = 0x2003, WAVE_PREVIEW = 0x2004, TRACK_INFO = 0x2102, CUES = 0x2104,
                   BEAT_GRID = 0x2204, LOAD_INFO = 0x2504, WAVE_DETAIL = 0x2904, CUES_EXT = 0x2b04,
                   ANLZ_TAG = 0x2c04, ANLZ_TAG2 = 0x2d04, RENDER = 0x3000,
                   MENU_AVAILABLE = 0x4000, MENU_HEADER = 0x4001, ARTWORK_BLOB = 0x4002, UNAVAILABLE = 0x4003,
                   MENU_ITEM = 0x4101, MENU_FOOTER = 0x4201, WAVE_PREVIEW_BLOB = 0x4402, LOAD_INFO_BLOB = 0x4502,
                   BEAT_GRID_BLOB = 0x4602, CUES_BLOB = 0x4702, WAVE_DETAIL_BLOB = 0x4a02, CUES_EXT_BLOB = 0x4e02,
                   ANLZ_TAG_BLOB = 0x4f02;
}

struct Track {
    uint32_t id;
    std::string title, artist, album, path, anlz, key, comment, added;
    uint32_t bpm100, duration_s, bitrate;
    std::string file_name() const { const size_t s = path.rfind('/'); return s == std::string::npos ? path : path.substr(s + 1); }
};
struct Node { uint32_t id, parent; int sort; bool folder; std::string name; };
struct Entry { uint32_t playlist, track; int idx; };
std::vector<Track> tracks;
std::vector<Node> nodes;
std::vector<Entry> entries;

const Track *find(uint32_t id)
{
    for (const Track &t : tracks) if (t.id == id) return &t;
    return nullptr;
}

// ── The wire: fields, and messages made of them ──
// An argument: a number, a string (UTF-8 here, UTF-16BE on the wire) or a blob.
struct Arg {
    enum Type : uint8_t { U32, Str, Blob } type;
    uint32_t v;
    std::string s;
    std::vector<uint8_t> b;
};
Arg u(uint32_t v) { return Arg{Arg::U32, v, {}, {}}; }
Arg s(const std::string &v) { return Arg{Arg::Str, 0, v, {}}; }
Arg blob(std::vector<uint8_t> v) { return Arg{Arg::Blob, 0, {}, std::move(v)}; }
using Args = std::vector<Arg>;

// UTF-8 to UTF-16 code units.
std::vector<uint16_t> utf16(const std::string &in)
{
    std::vector<uint16_t> o;
    for (size_t i = 0; i < in.size();) {
        const uint8_t c = static_cast<uint8_t>(in[i]);
        uint32_t cp; int n;
        if (c < 0x80) { cp = c; n = 1; }
        else if ((c & 0xE0) == 0xC0) { cp = c & 0x1F; n = 2; }
        else if ((c & 0xF0) == 0xE0) { cp = c & 0x0F; n = 3; }
        else { cp = c & 0x07; n = 4; }
        for (int k = 1; k < n && i + k < in.size(); k++) cp = cp << 6 | (static_cast<uint8_t>(in[i + k]) & 0x3F);
        i += static_cast<size_t>(n);
        if (cp >= 0x10000) { cp -= 0x10000; o.push_back(static_cast<uint16_t>(0xD800 + (cp >> 10))); o.push_back(static_cast<uint16_t>(0xDC00 + (cp & 0x3FF))); }
        else o.push_back(static_cast<uint16_t>(cp));
    }
    return o;
}
// A string's length argument: its bytes in UTF-16 with the trailing NUL.
Arg slen(const std::string &v) { return u(static_cast<uint32_t>((utf16(v).size() + 1) * 2)); }

struct Wire {
    std::vector<uint8_t> b;
    void u8f(uint8_t v) { b.push_back(0x0f); b.push_back(v); }
    void u16f(uint16_t v) { b.push_back(0x10); b.push_back(static_cast<uint8_t>(v >> 8)); b.push_back(static_cast<uint8_t>(v)); }
    void be32(uint32_t v) { for (int i = 24; i >= 0; i -= 8) b.push_back(static_cast<uint8_t>(v >> i)); }
    void u32f(uint32_t v) { b.push_back(0x11); be32(v); }
    void blobf(const std::vector<uint8_t> &v) { if (v.empty()) return; b.push_back(0x14); be32(static_cast<uint32_t>(v.size())); b.insert(b.end(), v.begin(), v.end()); }
    void strf(const std::string &v)
    {
        const std::vector<uint16_t> w = utf16(v);
        b.push_back(0x26); be32(static_cast<uint32_t>(w.size() + 1));
        for (uint16_t c : w) { b.push_back(static_cast<uint8_t>(c >> 8)); b.push_back(static_cast<uint8_t>(c)); }
        b.push_back(0); b.push_back(0);
    }
    void msg(uint32_t txid, uint16_t k, const Args &args)
    {
        u32f(kMagic); u32f(txid); u16f(k); u8f(static_cast<uint8_t>(args.size()));
        std::vector<uint8_t> tags(args.size() > 12 ? args.size() : 12, 0);
        for (size_t i = 0; i < args.size(); i++) tags[i] = args[i].type == Arg::Str ? 0x02 : args[i].type == Arg::Blob ? 0x03 : 0x06;
        blobf(tags);
        for (const Arg &a : args) {
            if (a.type == Arg::U32) u32f(a.v);
            else if (a.type == Arg::Str) strf(a.s);
            else blobf(a.b);
        }
    }
};

// Reading: one field from `p` (n bytes there); its size, 0 if it isn't all
// in yet, -1 if it isn't a field.
int field(const uint8_t *p, int n, Arg &out, uint32_t blob_max = 4096)
{
    if (n < 1) return 0;
    auto be32 = [](const uint8_t *q) { return static_cast<uint32_t>(q[0]) << 24 | q[1] << 16 | q[2] << 8 | q[3]; };
    switch (p[0]) {
    case 0x0f: if (n < 2) return 0; out = u(p[1]); return 2;
    case 0x10: if (n < 3) return 0; out = u(static_cast<uint32_t>(p[1] << 8 | p[2])); return 3;
    case 0x11: if (n < 5) return 0; out = u(be32(p + 1)); return 5;
    case 0x14: {
        if (n < 5) return 0;
        const uint32_t len = be32(p + 1);
        if (len > blob_max) return -1;
        if (static_cast<uint32_t>(n) < 5 + len) return 0;
        out = blob(std::vector<uint8_t>(p + 5, p + 5 + len));
        return static_cast<int>(5 + len);
    }
    case 0x26: {
        if (n < 5) return 0;
        const uint32_t units = be32(p + 1);
        if (units > 2048) return -1;
        if (static_cast<uint32_t>(n) < 5 + 2 * units) return 0;
        std::string v;
        for (uint32_t i = 0; i < units; i++) {
            const uint16_t c = static_cast<uint16_t>(p[5 + 2 * i] << 8 | p[6 + 2 * i]);
            if (!c) break;
            if (c < 0x80) v += static_cast<char>(c);
            else if (c < 0x800) { v += static_cast<char>(0xC0 | c >> 6); v += static_cast<char>(0x80 | (c & 0x3F)); }
            else { v += static_cast<char>(0xE0 | c >> 12); v += static_cast<char>(0x80 | (c >> 6 & 0x3F)); v += static_cast<char>(0x80 | (c & 0x3F)); }
        }
        out = s(v);
        return static_cast<int>(5 + 2 * units);
    }
    default: return -1;
    }
}

struct Request { uint32_t txid; uint16_t kind; Args args; };

// A whole request at `p`: its size, 0 if not all in yet, -1 if malformed.
int request(const uint8_t *p, int n, Request &r, uint32_t blob_max = 4096)
{
    int at = 0, k;
    Arg f[5];
    for (int i = 0; i < 5; i++) {
        if ((k = field(p + at, n - at, f[i], blob_max)) <= 0) return k;
        at += k;
    }
    if (f[0].type != Arg::U32 || f[0].v != kMagic || (f[4].type != Arg::Blob && f[4].type != Arg::U32)) return -1;
    r.txid = f[1].v; r.kind = static_cast<uint16_t>(f[2].v);
    const uint32_t argc = f[3].v;
    if (argc > 32) return -1;
    r.args.clear();
    for (uint32_t i = 0; i < argc; i++) {
        // A blob whose length (the argument before it) is 0 isn't in the body.
        if (f[4].type == Arg::Blob && i < f[4].b.size() && f[4].b[i] == 0x03 && !r.args.empty() && r.args.back().type == Arg::U32 && r.args.back().v == 0) {
            r.args.push_back(blob({}));
            continue;
        }
        Arg a;
        if ((k = field(p + at, n - at, a, blob_max)) <= 0) return k;
        at += k;
        r.args.push_back(a);
    }
    return at;
}

// ── Menus: rows as a CDJ-3000 sends them (server.rs) ──
using Row = Args;
Row row(uint32_t parent, uint32_t id, const std::string &label, const std::string &label2, uint32_t type, uint32_t art)
{
    return {u(parent), u(id), slen(label), s(label), slen(label2), s(label2), u(type), u(0), u(art),
            u(0), u(0), u(0), u(0), slen(""), s(""), u(0)};
}
// U+FFFA ... U+FFFB around a category name: a player shows its own for it.
std::string mark(const char *v) { return std::string("\xEF\xBF\xBA") + v + "\xEF\xBF\xBB"; }

// A key's number in a player's list (1-24, Camelot order), from rekordbox's spelling ("Am", "F#m", "Db").
const char *const kKeys[24] = {"Abm", "B", "Ebm", "F#", "Bbm", "Db", "Fm", "Ab", "Cm", "Eb", "Gm", "Bb",
                               "Dm", "F", "Am", "C", "Em", "G", "Bm", "D", "F#m", "A", "Dbm", "E"};
uint32_t key_id(const std::string &k)
{
    for (int i = 0; i < 24; i++) if (k == kKeys[i]) return static_cast<uint32_t>(i + 1);
    return 0;
}

Row track_row(const Track &t, const std::string &label)
{
    const uint32_t k = key_id(t.key);
    Row r = row(0, t.id, label, t.artist, 0x00010004, 0);
    r[7] = u(0x01000000);
    const std::string kn = k ? kKeys[k - 1] : "";
    r[9] = u(1); r[10] = u(0x100); r[11] = u(k); r[12] = u(k); r[13] = slen(kn); r[14] = s(kn); r[15] = u(t.bpm100);
    return r;
}

std::string lower(std::string v) { for (char &c : v) if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a'); return v; }

bool menu_rows(uint16_t k, const Args &a, std::vector<Row> &rows)
{
    auto arg = [&](size_t i) { return i < a.size() && a[i].type == Arg::U32 ? a[i].v : 0u; };
    rows.clear();
    switch (k) {
    case kind::ROOT_MENU:
        rows = {row(0, 4, mark("TRACK"), "", 0x0083, 0), row(0, 5, mark("PLAYLIST"), "", 0x0084, 0),
                row(0, 19, mark("FILENAME"), "", 0x0094, 0)};
        return true;
    case kind::ALL_TRACKS: {
        std::vector<const Track *> ts;
        for (const Track &t : tracks) ts.push_back(&t);
        std::sort(ts.begin(), ts.end(), [](const Track *x, const Track *y) { return lower(x->title) < lower(y->title); });
        for (const Track *t : ts) rows.push_back(track_row(*t, t->title));
        return true;
    }
    case kind::FILENAME_MENU: {
        std::vector<const Track *> ts;
        for (const Track &t : tracks) ts.push_back(&t);
        std::sort(ts.begin(), ts.end(), [](const Track *x, const Track *y) { return lower(x->file_name()) < lower(y->file_name()); });
        for (const Track *t : ts) rows.push_back(track_row(*t, t->file_name()));
        return true;
    }
    case kind::PLAYLIST: {                      // (dmst, sort, id, is folder): a folder's children, or a playlist's tracks
        const uint32_t id = arg(2);
        bool folder = arg(3) != 0 || id == 0;
        if (!folder) for (const Node &n : nodes) if (n.id == id) folder = n.folder;
        if (folder) {
            std::vector<const Node *> ns;
            for (const Node &n : nodes) if (n.parent == id) ns.push_back(&n);
            std::sort(ns.begin(), ns.end(), [](const Node *x, const Node *y) { return x->sort < y->sort; });
            for (const Node *n : ns) rows.push_back(row(id, n->id, n->name, "", n->folder ? 0x0001 : 0x0008, 0));
        } else {
            std::vector<const Entry *> es;
            for (const Entry &e : entries) if (e.playlist == id) es.push_back(&e);
            std::sort(es.begin(), es.end(), [](const Entry *x, const Entry *y) { return x->idx < y->idx; });
            for (const Entry *e : es) if (const Track *t = find(e->track)) rows.push_back(track_row(*t, t->title));
        }
        return true;
    }
    case kind::METADATA: {                      // (dmst, id): the 16 rows rekordbox 7 returns, in its order
        const Track *t = find(arg(1));
        if (!t) return false;
        Row title = row(t->id, t->id, t->title, "", 0x0004, 0);
        title[7] = u(0x01000000);
        auto name_id = [](const std::string &v) {   // FNV-1a, as server.rs, kept off 0 and ~0
            uint32_t h = 0x811c9dc5;
            for (char c : v) { h ^= static_cast<uint8_t>(c); h *= 0x01000193; }
            return h == 0 ? 1 : h == 0xffffffff ? 0xfffffffe : h;
        };
        rows = {title,
                row(0, name_id(t->artist), t->artist, "", 0x0007, 0),
                row(0, name_id(t->album), t->album, "", 0x0002, 0),
                row(0, t->duration_s, "", "", 0x000b, 0),
                row(0, t->bpm100, "", "", 0x000d, 0),
                row(0, key_id(t->key), t->key, "", 0x000f, 0),
                row(0, 0, "", "", 0x000a, 0), row(0, 0, "", "", 0x0013, 0), row(0, 0, "", "", 0x0006, 0),
                row(t->id, t->id, t->added, "", 0x002e, 0),
                row(t->id, t->id, t->comment, "", 0x0023, 0),
                row(0, t->bitrate, "", "", 0x0010, 0),
                row(0, 0, "", "", 0x0011, 0), row(0, 0, "", "", 0x000e, 0), row(0, 0, "", "", 0x0028, 0), row(0, 0, "", "", 0x0029, 0)};
        return true;
    }
    case kind::TRACK_INFO: {                    // (dmst, id): the row of type 0 is the path NFS reads
        const Track *t = find(arg(1));
        if (!t) return false;
        rows = {row(0, 1, "", "", 0x0004, 0), row(0, t->duration_s, "", "", 0x000b, 0), row(0, t->bpm100, "", "", 0x000d, 0),
                row(t->id, t->id, t->comment, "", 0x0023, 0), row(t->id, t->id, t->path, "", 0x0000, 0),
                row(0, 1, "", "", 0x002f, 0), row(0, 0, t->key, "", 0x000f, 0)};
        return true;
    }
    default: return false;
    }
}

// ── Blobs ──
void put32le(std::vector<uint8_t> &b, size_t at, uint32_t v) { for (int i = 0; i < 4; i++) b[at + i] = static_cast<uint8_t>(v >> 8 * i); }

// The beat grid (0x4602): a 20-byte header (the count at 4), then 16 bytes a
// beat: place in the bar, 0, tempo x100 (LE), time in ms (LE), 0xff fill.
bool beat_grid(const Track &t, std::vector<uint8_t> &b)
{
    std::vector<rekordbox::Beat> beats;
    const std::string path = "/usb" + t.anlz;
    if (!rekordbox::readAnlz(path.c_str(), nullptr, &beats) || beats.empty()) return false;
    b.assign(20, 0);
    put32le(b, 4, static_cast<uint32_t>(beats.size()));
    for (const rekordbox::Beat &e : beats) {
        const size_t at = b.size();
        b.resize(at + 16, 0xff);
        b[at] = e.inBar; b[at + 1] = 0;
        b[at + 2] = static_cast<uint8_t>(e.bpm100); b[at + 3] = static_cast<uint8_t>(e.bpm100 >> 8);
        put32le(b, at + 4, e.ms);
    }
    return true;
}

// The overview waveform (0x4402): PWAV's 400 columns as (height, whiteness) pairs.
bool wave_preview(const Track &t, std::vector<uint8_t> &b)
{
    std::vector<uint8_t> cols;
    const std::string path = "/usb" + t.anlz;
    if (!rekordbox::readAnlz(path.c_str(), nullptr, nullptr, &cols) || cols.empty()) return false;
    b.clear();
    for (uint8_t c : cols) { b.push_back(c & 0x1f); b.push_back(c >> 5); }
    return true;
}

inline uint32_t rd32(const uint8_t *p) { return static_cast<uint32_t>(p[0]) << 24 | p[1] << 16 | p[2] << 8 | p[3]; }

// A section of the track's analysis, by fourcc ("PWV5"), from ANLZ0000.<ext>
// ("DAT", "EXT", "2EX"): the whole section as it sits in the file, tag on.
bool anlz_section(const Track &t, const char *ext, const char *fourcc, std::vector<uint8_t> &sec)
{
    if (t.anlz.size() < 4) return false;
    const std::string path = "/usb" + t.anlz.substr(0, t.anlz.size() - 3) + ext;
    FILE *f = fopen(path.c_str(), "rb");
    if (!f) return false;
    uint8_t h[12];
    bool ok = false;
    if (fread(h, 1, 12, f) == 12 && !memcmp(h, "PMAI", 4)) {
        uint32_t off = rd32(h + 4);
        const uint32_t file_len = rd32(h + 8);
        while (off + 12 <= file_len && !fseek(f, static_cast<long>(off), SEEK_SET) && fread(h, 1, 12, f) == 12) {
            const uint32_t hdr = rd32(h + 4), len = rd32(h + 8);
            if (len < 12 || hdr < 12 || hdr > len || len > file_len - off) break;
            if (!memcmp(h, fourcc, 4)) {
                if (len > (4u << 20)) break;                // no section is near this
                sec.resize(len);
                memcpy(sec.data(), h, 12);
                ok = fread(sec.data() + 12, 1, len - 12, f) == len - 12;
                break;
            }
            off += len;
        }
    }
    fclose(f);
    return ok;
}

// An analysis section as a player serves it (0x4f02's blob): its padded
// length (u32 LE), the section, zero padding to 4 bytes (freedj-3000's
// anlz_raw, from a CDJ-3000's answers).
std::vector<uint8_t> anlz_blob(const std::vector<uint8_t> &sec)
{
    const uint32_t padded = static_cast<uint32_t>((sec.size() + 3) & ~size_t{3});
    std::vector<uint8_t> b(4 + padded, 0);
    put32le(b, 0, padded);
    memcpy(b.data() + 4, sec.data(), sec.size());
    return b;
}

// The detail waveform (0x4a02): a 20-byte header (entries, 1, entries, 150
// a second, 0xffffffff, LE: as a CDJ-3000 sends it; zeros there and a
// player draws nothing), then PWV3's byte a half-frame (height 0-4,
// whiteness 5-7) from the .EXT.
bool wave_detail(const Track &t, std::vector<uint8_t> &b)
{
    std::vector<uint8_t> sec;
    if (!anlz_section(t, "EXT", "PWV3", sec) || sec.size() < 20) return false;
    const uint32_t hdr = rd32(sec.data() + 4);
    if (hdr > sec.size()) return false;
    const uint32_t n = static_cast<uint32_t>(sec.size() - hdr);
    b.assign(20, 0);
    put32le(b, 0, n); put32le(b, 4, 1); put32le(b, 8, n); put32le(b, 12, 150); put32le(b, 16, 0xffffffffu);
    b.insert(b.end(), sec.begin() + hdr, sec.end());
    return n != 0;
}

// ── Connections ──
struct Conn {
    int c = -1;
    bool query = false, greeted = false;
    std::vector<uint8_t> in;
    std::vector<Row> pending;           // the last menu's rows, for its render
};
constexpr int kConns = 6;
Conn conns[kConns];
uint32_t served, unknown;

// Queue all of `w` on the connection, yielding while its buffer is full.
bool send(Conn &k, const Wire &w)
{
    for (size_t at = 0; at < w.b.size();) {
        const int n = tcp_send(k.c, w.b.data() + at, static_cast<int>(w.b.size() - at));
        if (n < 0) return false;
        at += static_cast<size_t>(n);
        if (at < w.b.size()) coop_yield();
    }
    return true;
}

// "No data" as a player sends it: the reply type, status 0x32, length 0, the blob left out.
void no_data(Wire &w, uint32_t txid, uint16_t req)
{
    uint16_t want = kind::ANLZ_TAG_BLOB;
    bool trailing = true;
    switch (req) {
    case kind::CUES_EXT: want = kind::CUES_EXT_BLOB; break;
    case kind::BEAT_GRID: want = kind::BEAT_GRID_BLOB; break;
    case kind::LOAD_INFO: want = kind::LOAD_INFO_BLOB; trailing = false; break;
    case kind::WAVE_PREVIEW: want = kind::WAVE_PREVIEW_BLOB; break;
    case kind::WAVE_DETAIL: want = kind::WAVE_DETAIL_BLOB; break;
    default: break;
    }
    Args a = {u(req), u(0x32), u(0), blob({})};
    if (trailing) a.push_back(u(0));
    w.msg(txid, want, a);
}

void blob_reply(Wire &w, uint32_t txid, uint16_t want, uint16_t req, std::vector<uint8_t> b, bool trailing)
{
    const uint32_t n = static_cast<uint32_t>(b.size());
    Args a = {u(req), u(0), u(n), blob(std::move(b))};
    if (trailing) a.push_back(u(0));
    w.msg(txid, want, a);
}

bool handle(Conn &k, const Request &r)
{
    Wire w;
    auto arg = [&](size_t i) { return i < r.args.size() && r.args[i].type == Arg::U32 ? r.args[i].v : 0u; };
    served++;
    switch (r.kind) {
    case kind::SETUP:
        con_printf("dbserver: device %u set up\n", static_cast<unsigned>(arg(0)));
        w.msg(r.txid, kind::MENU_AVAILABLE, {u(0), u(prolink::player())});
        break;
    case 0x3007:                                 // a player's, right after setup: an empty menu, as rekordbox answers
        w.msg(r.txid, kind::MENU_AVAILABLE, {u(0x3007), u(0)});
        break;
    case kind::RENDER: {                         // (dmst, offset, limit, ...)
        const size_t off = arg(1), lim = arg(2) ? arg(2) : 1;
        w.msg(r.txid, kind::MENU_HEADER, {u(1), u(0)});
        for (size_t i = off; i < k.pending.size() && i < off + lim; i++) {
            w.msg(r.txid, kind::MENU_ITEM, k.pending[i]);
            if (w.b.size() > 16384) { if (!send(k, w)) return false; w.b.clear(); }
        }
        w.msg(r.txid, kind::MENU_FOOTER, {});
        break;
    }
    case kind::BEAT_GRID: {
        std::vector<uint8_t> b;
        const Track *t = find(arg(1));
        if (t && beat_grid(*t, b)) blob_reply(w, r.txid, kind::BEAT_GRID_BLOB, r.kind, std::move(b), true);
        else no_data(w, r.txid, r.kind);
        break;
    }
    case kind::WAVE_PREVIEW: {                   // (dmst, 4, id, 0)
        std::vector<uint8_t> b;
        const Track *t = find(arg(2));
        if (t && wave_preview(*t, b)) blob_reply(w, r.txid, kind::WAVE_PREVIEW_BLOB, r.kind, std::move(b), false);
        else no_data(w, r.txid, r.kind);
        break;
    }
    case kind::ARTWORK:                          // no art: length 0, the blob left out
        w.msg(r.txid, kind::ARTWORK_BLOB, {u(r.kind), u(0), u(0), blob({})});
        break;
    case kind::CUES:                             // must be answered (a CDJ-3000 asks again and again): the empty list
        w.msg(r.txid, kind::CUES_BLOB, {u(kind::CUES), u(0), u(0), blob({}), u(0x24), u(0), u(0)});
        break;
    case kind::WAVE_DETAIL: {                    // (dmst, id, 0)
        std::vector<uint8_t> b;
        const Track *t = find(arg(1));
        if (t && wave_detail(*t, b)) blob_reply(w, r.txid, kind::WAVE_DETAIL_BLOB, r.kind, std::move(b), false);
        else no_data(w, r.txid, r.kind);
        break;
    }
    case kind::ANLZ_TAG: case kind::ANLZ_TAG2: { // (dmst, id, fourcc, file): both as LE ASCII ("PWV5", "EXT")
        // The colour (PWV4/PWV5) and 3-band (PWV6/PWV7) waveforms, the
        // phrases (PSSI): whatever section of the stick's analysis is asked for.
        char tag[5] = {}, ext[5] = {};
        for (int i = 0; i < 4; i++) { tag[i] = static_cast<char>(arg(2) >> 8 * i); ext[i] = static_cast<char>(arg(3) >> 8 * i); }
        bool sane = ext[0] != 0;
        for (int i = 0; i < 4 && ext[i]; i++) sane = sane && ((ext[i] >= 'A' && ext[i] <= 'Z') || (ext[i] >= '0' && ext[i] <= '9'));
        std::vector<uint8_t> sec;
        const Track *t = find(arg(1));
        if (t && sane && anlz_section(*t, ext, tag, sec)) {
            std::vector<uint8_t> b = anlz_blob(sec);
            const uint32_t n = static_cast<uint32_t>(b.size());
            w.msg(r.txid, kind::ANLZ_TAG_BLOB, {u(r.kind), u(0), u(n), blob(std::move(b)), u(1)});
        } else {
            no_data(w, r.txid, r.kind);
        }
        break;
    }
    case kind::CUES_EXT: case kind::LOAD_INFO:
        no_data(w, r.txid, r.kind);
        break;
    default:
        if (r.kind >= 0x1000 && r.kind < 0x3000 && menu_rows(r.kind, r.args, k.pending)) {
            w.msg(r.txid, kind::MENU_AVAILABLE, {u(r.kind), u(static_cast<uint32_t>(k.pending.size()))});
        } else {
            if (unknown++ < 20) con_printf("dbserver: 0x%04x not served (%u args)\n", r.kind, static_cast<unsigned>(r.args.size()));
            w.msg(r.txid, kind::UNAVAILABLE, {u(r.kind)});
        }
    }
    return send(k, w);
}

// Take what has come in on one connection, and answer it.
void serve(Conn &k)
{
    uint8_t buf[1024];
    int n;
    while ((n = tcp_recv(k.c, buf, sizeof buf)) > 0) k.in.insert(k.in.end(), buf, buf + n);
    if (n < 0) { tcp_close(k.c); k.c = -1; k.in.clear(); k.pending.clear(); return; }
    if (k.query) {                               // u32 length, "RemoteDBServer\0": answer the port, and done
        if (k.in.size() < 4) return;
        const uint32_t len = static_cast<uint32_t>(k.in[0]) << 24 | k.in[1] << 16 | k.in[2] << 8 | k.in[3];
        if (k.in.size() < 4 + len && len < 64) return;
        const uint8_t port[2] = {kDbPort >> 8, kDbPort & 0xff};
        tcp_send(k.c, port, 2);
        tcp_close(k.c);
        k.c = -1; k.in.clear();
        return;
    }
    if (!k.greeted) {                            // a lone u32 field (1): echo it
        Arg a;
        const int used = field(k.in.data(), static_cast<int>(k.in.size()), a);
        if (used == 0) return;
        if (used < 0) { tcp_close(k.c); k.c = -1; k.in.clear(); return; }
        tcp_send(k.c, k.in.data(), used);
        k.in.erase(k.in.begin(), k.in.begin() + used);
        k.greeted = true;
    }
    for (;;) {
        Request r;
        const int used = request(k.in.data(), static_cast<int>(k.in.size()), r);
        if (used == 0) {                         // not all in yet; a request is never this long
            if (k.in.size() > 16384) { tcp_close(k.c); k.c = -1; k.in.clear(); }
            return;
        }
        if (used < 0) { con_printf("dbserver: a request we can't read; closing\n"); tcp_close(k.c); k.c = -1; k.in.clear(); return; }
        k.in.erase(k.in.begin(), k.in.begin() + used);
        if (!handle(k, r)) { k.c = -1; k.in.clear(); return; }
    }
}

void task(void *)
{
    for (;;) {
        for (const uint16_t port : {kQueryPort, kDbPort}) {
            int c;
            while ((c = tcp_accept(port)) >= 0) {
                Conn *k = nullptr;
                for (Conn &x : conns) if (x.c < 0) { k = &x; break; }
                if (!k) { tcp_close(c); continue; }
                *k = Conn{};
                k->c = c; k->query = port == kQueryPort;
            }
        }
        for (Conn &k : conns) if (k.c >= 0) serve(k);
        coop_yield();
    }
}
} // namespace

void add_track(const pdb::Track &t)
{
    tracks.push_back(Track{t.id, t.title, t.artist, t.album, t.path, t.anlz, t.key, t.comment, t.date_added,
                           t.bpm100, t.duration_s, t.bitrate});
}

void add_playlist_node(uint32_t id, uint32_t parent, int sort, bool folder, const char *name)
{
    nodes.push_back(Node{id, parent, sort, folder, name});
}

void add_playlist_entry(uint32_t playlist, uint32_t track, int idx)
{
    entries.push_back(Entry{playlist, track, idx});
}

void clear()
{
    tracks.clear();
    nodes.clear();
    entries.clear();
}

void begin()
{
    if (tcp_listen(kQueryPort) || tcp_listen(kDbPort)) { con_printf("dbserver: no listening slots\n"); return; }
    coop_spawn(task, nullptr, 16384, "dbserver");
    con_printf("dbserver: %u tracks, %u playlist nodes; port query on %u, database on %u\n",
               static_cast<unsigned>(tracks.size()), static_cast<unsigned>(nodes.size()), kQueryPort, kDbPort);
}
} // namespace dbserver

// ── The client: a linked player's database, as freedj-3000's Client
// (crates/dbserver/src/lib.rs) asks it, for LINK browsing and loading ──
namespace dbclient {
using namespace dbserver;
namespace {
constexpr uint16_t kQuery = 12523;
uint32_t sess_ip;
int sess = -1;
uint32_t txid;
std::vector<uint8_t> in;

bool wait_open(int c)
{
    const uint32_t t0 = tmu_us();
    for (;;) {
        const int st = tcp_state(c);
        if (st == 1) return true;
        if (st < 0 || tmu_us() - t0 > 6000000u) return false;
        coop_yield();
    }
}

int connect(uint32_t ip, uint16_t port)
{
    const uint32_t t0 = tmu_us();
    int c;
    while ((c = tcp_connect(ip, port)) == -1) {          // its MAC not known yet: ARP asked
        if (tmu_us() - t0 > 2000000u) return -1;
        coop_yield();
    }
    if (c < 0) return -1;
    if (!wait_open(c)) { tcp_close(c); return -1; }
    return c;
}

bool send_all(int c, const std::vector<uint8_t> &b)
{
    const uint32_t t0 = tmu_us();
    for (size_t at = 0; at < b.size();) {
        const int n = tcp_send(c, b.data() + at, static_cast<int>(b.size() - at));
        if (n < 0 || tmu_us() - t0 > 5000000u) return false;
        at += static_cast<size_t>(n);
        if (at < b.size()) coop_yield();
    }
    return true;
}

// At least `want` bytes in `in`, or false (closed, or 6 s of nothing).
bool fill(int c, size_t want)
{
    uint32_t t0 = tmu_us();
    uint8_t buf[1024];
    while (in.size() < want) {
        const int n = tcp_recv(c, buf, sizeof buf);
        if (n < 0) return false;
        if (n > 0) { in.insert(in.end(), buf, buf + n); t0 = tmu_us(); continue; }
        if (tmu_us() - t0 > 6000000u) return false;
        coop_yield();
    }
    return true;
}

// The next whole message on the session.
bool next(Request &m)
{
    for (;;) {
        const int used = request(in.data(), static_cast<int>(in.size()), m, 1u << 20);
        if (used > 0) { in.erase(in.begin(), in.begin() + used); return true; }
        if (used < 0 || !fill(sess, in.size() + 1)) return false;
    }
}

void drop() { if (sess >= 0) tcp_close(sess); sess = -1; sess_ip = 0; in.clear(); }

bool session(uint32_t ip)
{
    if (sess >= 0 && sess_ip == ip && tcp_state(sess) == 1) return true;
    drop();
    // The port query: u32 15, "RemoteDBServer\0"; the answer, a u16.
    const int q = connect(ip, kQuery);
    if (q < 0) { con_printf("dbclient: %u.%u.%u.%u: no port query on 12523\n", ip & 255, ip >> 8 & 255, ip >> 16 & 255, ip >> 24); return false; }
    std::vector<uint8_t> ask = {0, 0, 0, 0x0f};
    for (const char *p = "RemoteDBServer"; *p; p++) ask.push_back(static_cast<uint8_t>(*p));
    ask.push_back(0);
    uint16_t port = 0;
    {
        const int was = sess; sess = q; in.clear();
        const bool ok = send_all(q, ask) && fill(q, 2);
        if (ok) port = static_cast<uint16_t>(in[0] << 8 | in[1]);
        sess = was; in.clear();
        tcp_close(q);
        if (!ok || !port) { con_printf("dbclient: port query unanswered\n"); return false; }
    }
    sess = connect(ip, port);
    if (sess < 0) { con_printf("dbclient: no dbserver on %u\n", port); return false; }
    sess_ip = ip;
    // Greeting: a lone u32 field, 1, echoed; then setup (txid 0xfffffffe) as our player number.
    Wire g; g.u32f(1);
    if (!send_all(sess, g.b) || !fill(sess, 5) || in[0] != 0x11) { drop(); return false; }
    in.erase(in.begin(), in.begin() + 5);
    Wire w; w.msg(0xfffffffeu, kind::SETUP, {u(prolink::player())});
    Request r;
    if (!send_all(sess, w.b) || !next(r) || r.kind != kind::MENU_AVAILABLE) { con_printf("dbclient: setup refused\n"); drop(); return false; }
    con_printf("dbclient: session with %u.%u.%u.%u:%u (its player %u)\n", ip & 255, ip >> 8 & 255, ip >> 16 & 255, ip >> 24, port,
               r.args.size() > 1 ? static_cast<unsigned>(r.args[1].v) : 0u);
    return true;
}

// DMST: our player, the menu location, the slot (3: USB), the track type (1: rekordbox).
uint32_t dmst(uint8_t menu) { return static_cast<uint32_t>(prolink::player()) << 24 | static_cast<uint32_t>(menu) << 16 | 3u << 8 | 1u; }

bool ask(uint16_t k, const Args &a, Request &r)
{
    Wire w; w.msg(++txid, k, a);
    if (!send_all(sess, w.b) || !next(r)) { drop(); return false; }
    return r.txid == txid || (drop(), false);
}

// A menu request, then its render: every row.
bool menu(uint16_t k, Args rest, std::vector<Item> &out)
{
    Args a = {u(dmst(1))};
    a.insert(a.end(), rest.begin(), rest.end());
    Request r;
    if (!ask(k, a, r)) return false;
    if (r.kind != kind::MENU_AVAILABLE) return false;
    const uint32_t count = r.args.size() > 1 ? r.args[1].v : 0;
    if (!count) return true;
    Wire w; w.msg(++txid, kind::RENDER, {u(dmst(1)), u(0), u(count), u(0), u(count), u(0)});
    if (!send_all(sess, w.b)) { drop(); return false; }
    for (;;) {
        Request m;
        if (!next(m)) { drop(); return false; }
        if (m.kind == kind::MENU_FOOTER) return true;
        if (m.kind == kind::MENU_HEADER) continue;
        if (m.kind != kind::MENU_ITEM) { drop(); return false; }
        if (m.args.size() < 10) continue;
        Item it;
        it.id = m.args[1].v; it.label = m.args[3].s; it.label2 = m.args[5].s; it.type = m.args[6].v;
        if (m.args.size() > 15) { it.key = m.args[14].s; it.bpm100 = m.args[15].v; }
        for (std::string *t : {&it.label, &it.label2})       // a category's U+FFFA ... U+FFFB marks
            if (t->size() >= 6 && !t->compare(0, 3, "\xEF\xBF\xBA")) *t = t->substr(3, t->size() - 6);
        out.push_back(std::move(it));
    }
}

// One call at a time on the one session (tasks interleave at every yield).
bool busy;
struct Lock {
    Lock() { while (busy) coop_yield(); busy = true; }
    ~Lock() { busy = false; }
};

bool blob_of(uint16_t k, uint16_t want, const Args &a, std::vector<uint8_t> &out)
{
    Request r;
    if (!ask(k, a, r) || r.kind != want) return false;
    for (const Arg &x : r.args) if (x.type == Arg::Blob) { out = x.b; return !out.empty(); }
    return false;
}
} // namespace

bool tracks(uint32_t ip, std::vector<Item> &out)
{
    Lock l;
    out.clear();
    if (!session(ip) || !menu(kind::ALL_TRACKS, {u(0)}, out)) return false;
    std::vector<Item> keep;                                  // track rows only (type 0x..04)
    for (Item &i : out) if ((i.type & 0xff) == 0x04) keep.push_back(std::move(i));
    out.swap(keep);
    return true;
}

bool path(uint32_t ip, uint32_t id, std::string &out)
{
    Lock l;
    std::vector<Item> rows;
    if (!session(ip) || !menu(kind::TRACK_INFO, {u(id)}, rows)) return false;
    for (const Item &r : rows) if ((r.type & 0xffff) == 0 && !r.label.empty()) { out = r.label; return true; }
    return false;
}

bool beat_grid(uint32_t ip, uint32_t id, std::vector<uint8_t> &out)
{
    Lock l;
    return session(ip) && blob_of(kind::BEAT_GRID, kind::BEAT_GRID_BLOB, {u(dmst(8)), u(id)}, out);
}

bool preview(uint32_t ip, uint32_t id, std::vector<uint8_t> &out)
{
    Lock l;
    return session(ip) && blob_of(kind::WAVE_PREVIEW, kind::WAVE_PREVIEW_BLOB, {u(dmst(8)), u(4), u(id), u(0)}, out);
}
} // namespace dbclient
