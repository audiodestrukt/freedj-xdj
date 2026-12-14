// stdio's file calls and dirent's directory calls (as glibc's headers declare
// them) on the FAT reader, so freedj-esp code that reads files builds
// unchanged.  The stick is mounted at /usb, as on the P4 deck; a linked
// player's media at /link/<player>/... (read only, over NFS: main/nfsc.h),
// so a track, its analysis and the player's export.pdb open the same way.
#include <stdio.h>
#include <dirent.h>
#include <string.h>
#include "fat.h"
#include "con.h"
#include "stems.h"
#include "nfsc.h"
#include "prolink.h"
#include <stdlib.h>

namespace {
constexpr const char kMount[] = "/usb";
// A linked player's file: its handle, size and where we are, and a
// read-ahead (the analysis and database readers ask a few bytes at a time).
struct LinkFile {
    uint32_t ip, size, pos;
    nfsc::Fh fh;
    static constexpr uint32_t kAhead = 65536;      // 8 READs of 8 KB
    uint8_t *buf;
    uint32_t bufAt, bufLen;
};
struct OurFile { fat::File f; bool used; bool link; LinkFile l; };
struct OurDir { fat::Dir d; struct dirent e; bool used; };
OurFile files[8];
OurDir dirs[4];

const char *on_stick(const char *path)
{
    const size_t n = sizeof kMount - 1;
    if (strncmp(path, kMount, n) || (path[n] && path[n] != '/')) return nullptr;
    return path + n;
}
// "/link/<n>/rest": the player's address and the path on its media.
bool on_link(const char *path, uint32_t &ip, const char *&rest)
{
    if (strncmp(path, "/link/", 6)) return false;
    const char *end = path + 6;
    long n = 0;
    while (*end >= '0' && *end <= '9' && n < 1000) n = n * 10 + (*end++ - '0');
    if (end == path + 6 || (*end && *end != '/')) return false;
    prolink::Source src[8];
    const int k = prolink::sources(src, 8);
    for (int i = 0; i < k; i++) if (src[i].player == n) { ip = src[i].ip; rest = *end ? end : "/"; return true; }
    con_printf("files: no player %ld on the link\n", n);
    return false;
}

// A READ, tried again when the player doesn't answer: a failed read reads as
// the file's end to the stream (the track stops there), and a slow player
// (FreeDJ's ESP deck drops much of a burst) can miss a few seconds. Runs on
// the link worker (engine.cpp), so waiting here holds nothing else up.
int link_nfs(const LinkFile &l, uint32_t at, void *dst, uint32_t n)
{
    for (int a = 0; a < 6; a++) {
        const int got = nfsc::read(l.ip, l.fh, at, dst, n);
        if (got >= 0) return got;
        con_printf("files: link read at %u failed, try %d\n", static_cast<unsigned>(at), a + 1);
    }
    return -1;
}

size_t link_read(LinkFile &l, uint8_t *dst, uint32_t want)
{
    if (l.pos >= l.size) return 0;
    if (want > l.size - l.pos) want = l.size - l.pos;
    uint32_t done = 0;
    while (done < want) {
        const uint32_t at = l.pos;
        if (at >= l.bufAt && at < l.bufAt + l.bufLen) {               // from the read-ahead
            uint32_t k = l.bufAt + l.bufLen - at;
            if (k > want - done) k = want - done;
            memcpy(dst + done, l.buf + (at - l.bufAt), k);
            done += k; l.pos += k;
            continue;
        }
        const uint32_t left = want - done;
        if (left >= LinkFile::kAhead || !l.buf) {                      // big: straight in
            uint32_t k = left > (512u << 10) ? (512u << 10) : left;
            const int got = link_nfs(l, at, dst + done, k);
            if (got <= 0) break;
            done += static_cast<uint32_t>(got); l.pos += static_cast<uint32_t>(got);
            if (static_cast<uint32_t>(got) < k) break;
            continue;
        }
        uint32_t k = LinkFile::kAhead;
        if (k > l.size - at) k = l.size - at;
        const int got = link_nfs(l, at, l.buf, k);
        if (got <= 0) break;
        l.bufAt = at; l.bufLen = static_cast<uint32_t>(got);
    }
    return done;
}
} // namespace

extern "C" {
FILE *fopen(const char *path, const char *mode)
{
    uint32_t ip;
    const char *rest;
    if (mode[0] == 'r' && on_link(path, ip, rest)) {
        for (auto &f : files) {
            if (f.used) continue;
            nfsc::Fh fh;
            uint32_t size;
            if (!nfsc::lookup(ip, rest, fh, size)) return nullptr;
            if (!f.l.buf) f.l.buf = static_cast<uint8_t *>(malloc(LinkFile::kAhead));
            f.used = true; f.link = true;
            f.l.ip = ip; f.l.fh = fh; f.l.size = size; f.l.pos = 0; f.l.bufAt = 0; f.l.bufLen = 0;
            return reinterpret_cast<FILE *>(&f);
        }
        return nullptr;
    }
    const char *p = on_stick(path);
    if (!p || mode[0] != 'r') return nullptr;
    for (auto &f : files) {
        if (f.used) continue;
        if (!fat::open(p, f.f)) return nullptr;
        f.used = true; f.link = false;
        return reinterpret_cast<FILE *>(&f);
    }
    con_printf("files: all %u open, can't open %s\n", static_cast<unsigned>(sizeof files / sizeof files[0]), path);
    return nullptr;
}

size_t fread(void *dst, size_t size, size_t n, FILE *fp)
{
    if (!fp || !size) return 0;
    OurFile &o = *reinterpret_cast<OurFile *>(fp);
    if (o.link) return link_read(o.l, static_cast<uint8_t *>(dst), static_cast<uint32_t>(size * n)) / size;
    const int got = fat::read(reinterpret_cast<OurFile *>(fp)->f, dst, static_cast<uint32_t>(size * n));
    return got < 0 ? 0 : static_cast<size_t>(got) / size;
}

int fseek(FILE *fp, long off, int whence)
{
    if (!fp) return -1;
    OurFile &o = *reinterpret_cast<OurFile *>(fp);
    if (o.link) {
        const long base = whence == SEEK_SET ? 0 : whence == SEEK_CUR ? static_cast<long>(o.l.pos) : static_cast<long>(o.l.size);
        if (base + off < 0) return -1;
        o.l.pos = static_cast<uint32_t>(base + off);
        return 0;
    }
    fat::File &f = o.f;
    const long base = whence == SEEK_SET ? 0 : whence == SEEK_CUR ? static_cast<long>(f.pos) : static_cast<long>(f.size);
    if (base + off < 0) return -1;
    f.pos = static_cast<uint32_t>(base + off);
    return 0;
}

// Reads go straight to the FAT reader's sector cache: no stdio buffer to size.
int setvbuf(FILE *, char *, int, size_t) { return 0; }

long ftell(FILE *fp)
{
    if (!fp) return -1;
    const OurFile &o = *reinterpret_cast<OurFile *>(fp);
    return static_cast<long>(o.link ? o.l.pos : o.f.pos);
}

int fclose(FILE *fp)
{
    if (fp) reinterpret_cast<OurFile *>(fp)->used = false;
    return 0;
}

DIR *opendir(const char *path)
{
    const char *p = on_stick(path);
    if (!p) return nullptr;
    for (auto &d : dirs) {
        if (d.used) continue;
        if (!fat::opendir(*p ? p : "/", d.d)) return nullptr;
        d.used = true;
        return reinterpret_cast<DIR *>(&d);
    }
    return nullptr;
}

struct dirent *readdir(DIR *dp)
{
    OurDir &d = *reinterpret_cast<OurDir *>(dp);
    fat::Dirent e;
    do {
        if (!fat::readdir(d.d, e)) return nullptr;
    } while (!strcmp(e.name, ".") || !strcmp(e.name, ".."));
    memset(&d.e, 0, sizeof d.e);
    strncpy(d.e.d_name, e.name, sizeof d.e.d_name - 1);
    d.e.d_type = e.dir ? DT_DIR : DT_REG;
    return &d.e;
}

int closedir(DIR *dp)
{
    if (dp) reinterpret_cast<OurDir *>(dp)->used = false;
    return 0;
}
} // extern "C"

// Stem pages in the background (p4/deck/main/stems.h BgRead): the stick by
// DMA while the main loop goes on.
struct FatBg : stems::BgRead {
    int begin(FILE *fp, uint32_t off, uint32_t n, uint8_t *dst, uint32_t &skip) override
    {
        if (reinterpret_cast<OurFile *>(fp)->link) return -1;   // a linked player's file: no DMA to do
        if (fat::read_busy()) return 0;
        return fat::read_begin(reinterpret_cast<OurFile *>(fp)->f, off, n, dst, skip) ? 1 : -1;
    }
    int poll() override { return fat::read_poll(); }
};
stems::BgRead *files_bg_read() { static FatBg b; return &b; }
