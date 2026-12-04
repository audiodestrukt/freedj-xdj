// SPDX-FileCopyrightText: 2026 Dan Newcome
// SPDX-License-Identifier: GPL-3.0-or-later
// OverCue stems on a rekordbox stick (stems.h). Checks follow freedj-3000's
// crates/stems (index.rs, v2.rs, pgz.rs).
#include "stems.h"
#include <string.h>
#include <stdlib.h>
#include <new>
// backspin-dj/lossless-decoders: a C11 header (no extern "C", C11 asserts).
extern "C" {
#define _Static_assert static_assert
#include "lossless_flac.h"
#undef _Static_assert
}

namespace stems {

const char *role_name(int r)
{
    static const char *const n[] = {"drums", "vocal", "harmonics", "full-mix"};
    return r >= 0 && r < 4 ? n[r] : "?";
}
static const char *role_key(int r)            // in index keys: "<key>_sha256"
{
    static const char *const n[] = {"drums", "vocal", "harmonics", "full_mix"};
    return n[r];
}

// --- SHA-256 (FIPS 180-4) ------------------------------------------------------
namespace {
const uint32_t K[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
inline uint32_t ror(uint32_t x, int n) { return x >> n | x << (32 - n); }

struct Sha {
    uint32_t h[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    uint8_t b[64]; uint32_t n = 0; uint64_t len = 0;
    void block(const uint8_t *p)
    {
        uint32_t w[64];
        for (int i = 0; i < 16; i++) w[i] = (uint32_t)p[4 * i] << 24 | p[4 * i + 1] << 16 | p[4 * i + 2] << 8 | p[4 * i + 3];
        for (int i = 16; i < 64; i++) {
            const uint32_t s0 = ror(w[i - 15], 7) ^ ror(w[i - 15], 18) ^ (w[i - 15] >> 3);
            const uint32_t s1 = ror(w[i - 2], 17) ^ ror(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        uint32_t a = h[0], bb = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
        for (int i = 0; i < 64; i++) {
            const uint32_t t1 = hh + (ror(e, 6) ^ ror(e, 11) ^ ror(e, 25)) + ((e & f) ^ (~e & g)) + K[i] + w[i];
            const uint32_t t2 = (ror(a, 2) ^ ror(a, 13) ^ ror(a, 22)) + ((a & bb) ^ (a & c) ^ (bb & c));
            hh = g; g = f; f = e; e = d + t1; d = c; c = bb; bb = a; a = t1 + t2;
        }
        h[0] += a; h[1] += bb; h[2] += c; h[3] += d; h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
    }
    void add(const uint8_t *p, size_t k)
    {
        len += k;
        while (k) {
            if (!n && k >= 64) { block(p); p += 64; k -= 64; continue; }
            const uint32_t m = 64 - n < k ? 64 - n : (uint32_t)k;
            memcpy(b + n, p, m); n += m; p += m; k -= m;
            if (n == 64) { block(b); n = 0; }
        }
    }
    void done(uint8_t out[32])
    {
        const uint64_t bits = len * 8;
        const uint8_t one = 0x80, zero = 0;
        add(&one, 1);
        while (n != 56) add(&zero, 1);
        uint8_t l[8];
        for (int i = 0; i < 8; i++) l[i] = (uint8_t)(bits >> (56 - 8 * i));
        add(l, 8);
        for (int i = 0; i < 8; i++) { out[4 * i] = (uint8_t)(h[i] >> 24); out[4 * i + 1] = (uint8_t)(h[i] >> 16); out[4 * i + 2] = (uint8_t)(h[i] >> 8); out[4 * i + 3] = (uint8_t)h[i]; }
    }
};
} // namespace

void sha256(const uint8_t *data, size_t len, uint8_t out[32]) { Sha s; s.add(data, len); s.done(out); }

// --- small helpers ---------------------------------------------------------------
std::string note;                                  // why the last lookup found nothing (for the console)

namespace {
uint32_t be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
uint64_t be64(const uint8_t *p) { return (uint64_t)be32(p) << 32 | be32(p + 4); }

// A whole file, if it exists and is at most `max` bytes.
bool read_file(const std::string &path, size_t max, std::vector<uint8_t> &out, bool &too_big)
{
    too_big = false;
    FILE *f = fopen(path.c_str(), "rb");
    if (!f) return false;
    fseek(f, 0, SEEK_END);
    const long n = ftell(f);
    if (n < 0 || (size_t)n > max) { fclose(f); too_big = n > 0; return false; }
    fseek(f, 0, SEEK_SET);
    out.resize((size_t)n);
    const size_t got = n ? fread(out.data(), 1, (size_t)n, f) : 0;
    fclose(f);
    return got == (size_t)n;
}

bool unhex(const std::string &s, uint8_t out[32])
{
    if (s.size() != 64) return false;
    for (int i = 0; i < 64; i++) {
        const char c = s[i];
        const int v = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
        if (v < 0) return false;
        if (i & 1) out[i / 2] |= (uint8_t)v; else out[i / 2] = (uint8_t)(v << 4);
    }
    return true;
}

// --- JSON: just enough for index records --------------------------------------
// Parses one value; objects keep their members (in order), arrays are walked
// and dropped. Strings keep their bytes (\" \\ \/ and \uXXXX < 0x80 decoded).
struct Json {
    enum Kind { Null, Bool, Num, Str, Obj, Arr } kind = Null;
    double num = 0;
    bool is_int = false;
    uint64_t u = 0;
    std::string str;
    std::vector<std::pair<std::string, Json>> obj;
    const Json *get(const char *k) const
    {
        const Json *found = nullptr;
        for (auto &m : obj) if (m.first == k) { if (found) return nullptr; found = &m.second; }   // a duplicate key: refused
        return found;
    }
};

struct Parser {
    const char *p, *end;
    int depth = 0;
    void ws() { while (p < end && (*p == ' ' || *p == '\n' || *p == '\r' || *p == '\t')) p++; }
    bool lit(const char *s) { const size_t n = strlen(s); if ((size_t)(end - p) < n || memcmp(p, s, n)) return false; p += n; return true; }
    bool string(std::string &out)
    {
        if (p >= end || *p != '"') return false;
        p++;
        while (p < end && *p != '"') {
            if ((unsigned char)*p < 0x20) return false;
            if (*p == '\\') {
                if (++p >= end) return false;
                const char c = *p++;
                if (c == '"' || c == '\\' || c == '/') out += c;
                else if (c == 'n') out += '\n'; else if (c == 't') out += '\t'; else if (c == 'r') out += '\r';
                else if (c == 'b') out += '\b'; else if (c == 'f') out += '\f';
                else if (c == 'u') {
                    if (end - p < 4) return false;
                    unsigned v = 0;
                    for (int i = 0; i < 4; i++) { const char h = p[i]; v = v * 16 + (h >= '0' && h <= '9' ? h - '0' : (h | 32) >= 'a' && (h | 32) <= 'f' ? (h | 32) - 'a' + 10 : 99); }
                    if (v > 0xFFFF) return false;
                    p += 4;
                    if (v < 0x80) out += (char)v; else out += '?';   // not needed for what we read
                } else return false;
            } else out += *p++;
        }
        if (p >= end) return false;
        p++;
        return true;
    }
    bool value(Json &v)
    {
        ws();
        if (p >= end || ++depth > 32) return false;
        bool ok = true;
        if (*p == '{') {
            v.kind = Json::Obj; p++; ws();
            if (p < end && *p == '}') p++;
            else for (;;) {
                std::string k;
                ws();
                if (!string(k)) { ok = false; break; }
                ws();
                if (p >= end || *p++ != ':') { ok = false; break; }
                v.obj.emplace_back(k, Json());
                if (!value(v.obj.back().second)) { ok = false; break; }
                ws();
                if (p < end && *p == ',') { p++; continue; }
                if (p < end && *p == '}') { p++; break; }
                ok = false; break;
            }
        } else if (*p == '[') {
            v.kind = Json::Arr; p++; ws();
            if (p < end && *p == ']') p++;
            else for (;;) {
                Json x;
                if (!value(x)) { ok = false; break; }
                ws();
                if (p < end && *p == ',') { p++; continue; }
                if (p < end && *p == ']') { p++; break; }
                ok = false; break;
            }
        } else if (*p == '"') {
            v.kind = Json::Str; ok = string(v.str);
        } else if (lit("true") || lit("false")) {
            v.kind = Json::Bool;
        } else if (lit("null")) {
            v.kind = Json::Null;
        } else {
            v.kind = Json::Num;
            const char *s = p;
            if (p < end && *p == '-') p++;
            bool digits = false, plain = *s != '-';
            uint64_t u = 0;
            while (p < end && *p >= '0' && *p <= '9') { if (u > 1844674407370955160ull) plain = false; u = u * 10 + (uint64_t)(*p - '0'); p++; digits = true; }
            if (p < end && (*p == '.' || *p == 'e' || *p == 'E' || *p == '+' || *p == '-')) {
                plain = false;
                while (p < end && (strchr("0123456789.eE+-", *p))) p++;
            }
            if (!digits) ok = false;
            v.is_int = plain; v.u = u;
            v.num = (double)u;
        }
        depth--;
        return ok;
    }
};

bool parse(const uint8_t *data, size_t len, Json &out)
{
    Parser ps{(const char *)data, (const char *)data + len};
    if (!ps.value(out)) return false;
    ps.ws();
    return ps.p == ps.end;
}

bool uint_of(const Json *v, uint64_t &out) { if (!v || v->kind != Json::Num || !v->is_int) return false; out = v->u; return true; }

// index.rs's Entry::from_json.
bool entry_of(const Json &v, Entry &e, std::string &err)
{
    if (v.kind != Json::Obj) { err = "entry is not an object"; return false; }
    const Json *b = v.get("bundle");
    if (!b || b->kind != Json::Str || b->str.size() != 16 || b->str.find_first_not_of("0123456789abcdef") != std::string::npos) { err = "invalid bundle"; return false; }
    e.bundle = b->str;
    uint64_t n;
    if (!uint_of(v.get("frames"), n) || !n || n > (uint64_t)kMaxPages * kPageBytes / 4) { err = "invalid frames"; return false; }
    e.frames = n;
    if (!uint_of(v.get("three_part"), n) || (n != 1 && n != 2)) { err = "unsupported three_part"; return false; }
    if (!uint_of(v.get("page_bytes"), n) || n != kPageBytes) { err = "page_bytes must be 131072"; return false; }
    const Json *sr = v.get("sample_rate");
    if (!sr) e.sample_rate = 96000;
    else if (uint_of(sr, n) && (n == 96000 || n == 44100)) e.sample_rate = (uint32_t)n;
    else { err = "unsupported sample_rate"; return false; }
    const Json *codec = v.get("page_codec");
    if (codec && codec->kind == Json::Str && codec->str == "wav-44k1") { err = "WAV banks are not supported here"; return false; }
    for (int r = 0; r < 4; r++) {
        std::string k = std::string(role_key(r)) + "_sha256", t = std::string(role_key(r)) + "_page_table_sha256";
        const Json *a = v.get(k.c_str()), *c = v.get(t.c_str());
        if (!a || a->kind != Json::Str || !unhex(a->str, e.pcm_sha[r]) || !c || c->kind != Json::Str || !unhex(c->str, e.table_sha[r])) {
            err = "missing or invalid " + k; return false;
        }
    }
    return true;
}

// v2.rs: index-v2's current marker and one bucket.
bool lookup_v2(const std::string &root, uint32_t id, Entry &e, std::string &err, bool &present)
{
    present = false;
    std::vector<uint8_t> c;
    bool big;
    if (!read_file(root + "/CDJMODS/index-v2/current", 64, c, big)) { note = "no index-v2"; return false; }
    present = true;
    uint8_t h[32];
    if (c.size() == 64) sha256(c.data(), 32, h);
    bool gen_set = false;
    for (int i = 8; i < 24 && c.size() == 64; i++) gen_set |= c[i] != 0;
    const uint32_t bits = c.size() == 64 ? be32(&c[28]) : 99;
    if (c.size() != 64 || memcmp(c.data(), "OCSIDX02", 8) || !gen_set || be32(&c[24]) != 1 || bits > 24 || memcmp(h, &c[32], 32)) {
        err = "index-v2: invalid current marker"; return false;
    }
    const uint32_t bucket = bits ? (id * 2654435761u) >> (32 - bits) : 0;
    char path[160], gen[33];
    for (int i = 0; i < 16; i++) snprintf(gen + 2 * i, 3, "%02x", c[8 + i]);
    snprintf(path, sizeof path, "%s/CDJMODS/index-v2/%s/1/%02X/%02X/%02X.IDX", root.c_str(), gen,
             (unsigned)(bucket >> 16), (unsigned)(bucket >> 8 & 0xff), (unsigned)(bucket & 0xff));
    std::vector<uint8_t> d;
    if (!read_file(path, 96 + 256 * (48 + 8192), d, big)) { if (big) err = "index-v2: bucket too large"; note = std::string("no bucket ") + path; return false; }
    bool zero = true;
    for (size_t i = 72; i < 96 && i < d.size(); i++) zero &= d[i] == 0;
    if (d.size() < 96 || memcmp(d.data(), "OCSIBK02", 8) || memcmp(&d[8], &c[8], 16) || !zero) { err = "index-v2: invalid bucket header"; return false; }
    const uint32_t ns = be32(&d[24]), got_bucket = be32(&d[28]), count = be32(&d[32]), size = be32(&d[36]);
    if (ns != 1 || got_bucket != bucket || count < 1 || count > 256 || size != d.size() || d.size() < 96 + 48ull * count) {
        err = "index-v2: invalid bucket table"; return false;
    }
    {
        Sha s; s.add(d.data(), 40); s.add(&d[96], 48 * count); s.done(h);
        if (memcmp(h, &d[40], 32)) { err = "index-v2: bucket checksum mismatch"; return false; }
    }
    size_t end = 96 + 48 * count;
    uint32_t prev = 0;
    const uint8_t *rec = nullptr;
    uint32_t rec_len = 0;
    for (uint32_t i = 0; i < count; i++) {
        const uint8_t *row = &d[96 + 48 * i];
        const uint32_t key = be32(row), off = be32(row + 4), len = be32(row + 8), flags = be32(row + 12);
        if (!(prev < key || i == 0) || off != end || len < 1 || len > 8192 || flags != 1 || off + (size_t)len > d.size()) { err = "index-v2: invalid record"; return false; }
        sha256(&d[off], len, h);
        if (memcmp(h, row + 16, 32)) { err = "index-v2: record checksum mismatch"; return false; }
        if (key == id) { rec = &d[off]; rec_len = len; }
        end += len;
        prev = key;
    }
    if (end != d.size()) { err = "index-v2: unreferenced bucket bytes"; return false; }
    if (!rec) { note = "not in its bucket"; return false; }   // no stems for this track
    Json v;
    if (!parse(rec, rec_len, v) || v.kind != Json::Obj) { err = "index-v2 record: not JSON"; return false; }
    const Json *schema = v.get("schema"), *keyed = v.get("keyed_by"), *tracks = v.get("tracks");
    if (!schema || schema->str != "overcue-index/1" || !keyed || keyed->str != "export.pdb") { err = "index-v2 record: wrong schema or library"; return false; }
    if (!tracks || tracks->kind != Json::Obj || tracks->obj.size() != 1) { err = "index-v2 record must hold one track"; return false; }
    char ids[12]; snprintf(ids, sizeof ids, "%u", (unsigned)id);
    const Json *t = tracks->get(ids);
    if (!t) { err = "index-v2 record is for another track"; return false; }
    return entry_of(*t, e, err);
}
} // namespace

bool lookup(const char *root, uint32_t id, Entry &e, std::string &err)
{
    err.clear();
    note = "no track ID";
    if (!id) return false;
    bool present;
    if (lookup_v2(root, id, e, err, present) || present) return err.empty() && !e.bundle.empty();
    // An older stick: the whole index.json (kept to what fits in memory).
    std::vector<uint8_t> d;
    bool big;
    if (!read_file(std::string(root) + "/CDJMODS/index.json", 8u << 20, d, big)) { if (big) err = "index.json too large to read here"; return false; }
    Json v;
    if (!parse(d.data(), d.size(), v) || v.kind != Json::Obj) { err = "index.json: not JSON"; return false; }
    const Json *schema = v.get("schema"), *keyed = v.get("keyed_by"), *tracks = v.get("tracks");
    if (!schema || schema->str != "overcue-index/1" || !keyed || keyed->str != "export.pdb" || !tracks || tracks->kind != Json::Obj) {
        err = "index.json: wrong schema"; return false;
    }
    char ids[12]; snprintf(ids, sizeof ids, "%u", (unsigned)id);
    const Json *t = tracks->get(ids);
    if (!t) return false;
    return entry_of(*t, e, err);
}

// --- a role's pages (pgz.rs) ------------------------------------------------------
RoleReader::~RoleReader() { close(); }

void RoleReader::close()
{
    if (f_) fclose(f_);
    f_ = nullptr;
    pages_.clear();
}

bool RoleReader::open(const char *root, const Entry &e, int role, std::string &err)
{
    close();
    path_ = std::string(root) + "/CDJMODS/stems/" + e.bundle + "/stems-sidecar-" + role_name(role) + ".s16le.pgz";
    f_ = fopen(path_.c_str(), "rb");
    if (!f_) { err = path_ + ": missing"; return false; }
    fseek(f_, 0, SEEK_END);
    const uint64_t size = (uint64_t)ftell(f_);
    fseek(f_, 0, SEEK_SET);
    uint8_t h[24];
    if (fread(h, 1, 24, f_) != 24) { err = path_ + ": short header"; return false; }
    if (!memcmp(h, "OVPGZ003", 8)) rate_ = 96000;
    else if (!memcmp(h, "OVPGZ004", 8)) rate_ = 44100;
    else { err = path_ + ": unsupported page container"; return false; }   // OVPGZ001 (zlib) is legacy
    const uint64_t total = e.frames * 4;
    const uint32_t page_bytes = be32(h + 8), count = be32(h + 12);
    if (rate_ != e.sample_rate || page_bytes != kPageBytes || be64(h + 16) != total || !count || count > kMaxPages
        || count != (total + kPageBytes - 1) / kPageBytes) { err = path_ + ": invalid size or page count"; return false; }
    const uint64_t table_end = 24 + 48ull * count;
    if (size < table_end) { err = path_ + ": truncated table"; return false; }
    std::vector<uint8_t> table(48 * count);
    if (fread(table.data(), 1, table.size(), f_) != table.size()) { err = path_ + ": short table"; return false; }
    uint8_t sha[32];
    { Sha s; s.add(h, 24); s.add(table.data(), table.size()); s.done(sha); }
    if (memcmp(sha, e.table_sha[role], 32)) { err = path_ + ": table checksum mismatch"; return false; }
    pages_.resize(count);
    uint64_t next = table_end;
    uint32_t biggest = 0;
    for (uint32_t i = 0; i < count; i++) {
        const uint8_t *row = &table[48 * i];
        Page &p = pages_[i];
        p.offset = be64(row); p.compressed = be32(row + 8); p.expanded = be32(row + 12);
        memcpy(p.sha, row + 16, 32);
        const uint64_t want = total - (uint64_t)i * kPageBytes < kPageBytes ? total - (uint64_t)i * kPageBytes : kPageBytes;
        if (p.offset != next || !p.compressed || p.compressed > want + 65536 || p.expanded != want || p.compressed > size - p.offset) {
            err = path_ + ": invalid page bounds"; pages_.clear(); return false;
        }
        next += p.compressed;
        if (p.compressed > biggest) biggest = p.compressed;
    }
    if (next != size) { err = path_ + ": trailing data"; pages_.clear(); return false; }
    frames_ = e.frames;
    buf_.resize(biggest + 1024);                // (+ a background read's whole sectors)
    return true;
}

bool RoleReader::start(uint32_t i, std::string &err)
{
    static_assert(sizeof(Sha) <= sizeof sha_, "room for the hash state");
    static_assert(sizeof(lossless_flac_stream_info) <= sizeof si_, "room for STREAMINFO");
    got_ = want_ = 0;
    if (!f_ || i >= pages_.size()) { err = "page out of range"; return false; }
    const Page &p = pages_[i];
    if (fseek(f_, (long)p.offset, SEEK_SET) || fread(buf_.data(), 1, p.compressed, f_) != p.compressed) { err = path_ + ": read failed"; return false; }
    return parse(i, err);
}

static BgRead *g_bg;
void set_bg_read(BgRead *r) { g_bg = r; }

int RoleReader::startStep(uint32_t i, std::string &err)
{
    if (!f_ || i >= pages_.size()) { err = "page out of range"; return -1; }
    const Page &p = pages_[i];
    // In the background where the platform can: begun here, polled on the
    // calls that follow.
    if (drain_) {                               // the last one, abandoned: let it land first
        if (g_bg->poll() > 0) return 1;
        bg_ = drain_ = false;
    }
    if (g_bg && rd_ == 0) {
        if (!bg_) {
            const int b = g_bg->begin(f_, (uint32_t)p.offset, p.compressed, buf_.data(), bgSkip_);
            if (b == 0) return 1;               // another reader's in flight: next time
            if (b > 0) { bg_ = true; return 1; }
            // b < 0: by fread, below
        } else {
            const int r = g_bg->poll();
            if (r > 0) return 1;
            bg_ = false;
            if (r < 0) { err = path_ + ": read failed"; return -1; }
            if (bgSkip_) memmove(buf_.data(), buf_.data() + bgSkip_, p.compressed);
            return parse(i, err) ? 0 : -1;
        }
    }
    if (rd_ == 0 && fseek(f_, (long)p.offset, SEEK_SET)) { err = path_ + ": read failed"; return -1; }
    const uint32_t k = p.compressed - rd_ < 16384 ? p.compressed - rd_ : 16384;
    if (fread(buf_.data() + rd_, 1, k, f_) != k) { rd_ = 0; err = path_ + ": read failed"; return -1; }
    rd_ += k;
    if (rd_ < p.compressed) return 1;
    rd_ = 0;
    return parse(i, err) ? 0 : -1;
}

bool RoleReader::parse(uint32_t i, std::string &err)
{
    got_ = want_ = 0;
    const Page &p = pages_[i];
    const uint8_t *d = buf_.data();
    const uint32_t n = p.compressed, want = p.expanded / 4;
    // fLaC, then STREAMINFO (pgz.rs: rate, stereo, 16-bit, the exact frame count), then any other blocks.
    if (n < 42 || memcmp(d, "fLaC", 4) || (d[4] & 0x7f) || be32(d + 4) << 8 >> 8 != 34) { err = path_ + ": invalid FLAC STREAMINFO"; return false; }
    const uint64_t info = be64(d + 18);
    if (info >> 44 != rate_ || (info >> 41 & 7) != 1 || (info >> 36 & 31) != 15 || (info & ((1ull << 36) - 1)) != want) {
        err = path_ + ": FLAC page is not this page's stereo 16-bit audio"; return false;
    }
    lossless_flac_stream_info *si = reinterpret_cast<lossless_flac_stream_info *>(si_);
    if (lossless_flac_parse_stream_info(d + 8, 34, si) != LOSSLESS_FLAC_OK) { err = path_ + ": STREAMINFO rejected"; return false; }
    uint32_t at = 4;
    for (;;) {                                          // the metadata blocks
        if (at + 4 > n) { err = path_ + ": truncated metadata"; return false; }
        const bool last = d[at] & 0x80;
        const uint32_t len = be32(d + at) & 0xFFFFFF;
        at += 4 + len;
        if (last) break;
    }
    cur_ = i; at_ = at; want_ = want;
    new (sha_) Sha();
    return true;
}

int RoleReader::step(int16_t *lr, std::string &err)
{
    static int32_t L[LOSSLESS_FLAC_MAX_BLOCK_SIZE], R[LOSSLESS_FLAC_MAX_BLOCK_SIZE];
    if (!want_) { err = "no page started"; return -1; }
    const Page &p = pages_[cur_];
    const uint8_t *d = buf_.data();
    const uint32_t n = p.compressed;
    Sha &s = *reinterpret_cast<Sha *>(sha_);
    if (at_ < n && got_ < want_) {
        lossless_flac_frame_info fi;
        const lossless_flac_stream_info *si = reinterpret_cast<const lossless_flac_stream_info *>(si_);
        const uint32_t st = lossless_flac_decode_frame(si, d + at_, n - at_, L, R, LOSSLESS_FLAC_MAX_BLOCK_SIZE, &fi);
        if (st != LOSSLESS_FLAC_OK || fi.channels != 2 || got_ + fi.block_size > want_) { err = path_ + ": FLAC frame error"; want_ = 0; return -1; }
        int16_t *o = lr + 2 * got_;
        for (uint32_t k = 0; k < fi.block_size; k++) { o[2 * k] = (int16_t)L[k]; o[2 * k + 1] = (int16_t)R[k]; }
        // The checksum is over the little-endian PCM.
        uint8_t le[1024];
        if (check_) for (uint32_t k = 0; k < 2 * fi.block_size; k += 512) {
            const uint32_t m = 2 * fi.block_size - k < 512 ? 2 * fi.block_size - k : 512;
            for (uint32_t j = 0; j < m; j++) { const uint16_t v = (uint16_t)o[k + j]; le[2 * j] = (uint8_t)v; le[2 * j + 1] = (uint8_t)(v >> 8); }
            s.add(le, 2 * m);
        }
        got_ += fi.block_size;
        at_ += fi.bytes_consumed;
        if (at_ < n && got_ < want_) return 1;
    }
    uint8_t sha[32];
    s.done(sha);
    const bool whole = got_ == want_ && at_ == n;
    want_ = 0;
    if (!whole) { err = path_ + ": FLAC page length"; return -1; }
    if (check_ && memcmp(sha, p.sha, 32)) { err = path_ + ": page checksum mismatch"; return -1; }
    return 0;
}

int RoleReader::page(uint32_t i, int16_t *lr, std::string &err)
{
    if (!start(i, err)) return -1;
    int k;
    while ((k = step(lr, err)) == 1) {}
    return k < 0 ? -1 : (int)got_;
}

} // namespace stems
