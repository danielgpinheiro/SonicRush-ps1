/* P15: read-only stdio over the disc (see vfs.h). */
#include "platform/vfs.h"

#include <stdarg.h>
#include <string.h>

#include "platform/cdread.hh"

struct SrFile {
    uint32_t lba, size, pos;
    bool used;
};

namespace {

constexpr unsigned kFiles = 6;
SrFile s_files[kFiles];

const uint8_t *s_toc = nullptr; /* "SRVF", u32 count, u32 dataLba (sector index in the archive), entries */
uint32_t s_tocCount = 0, s_baseLba = 0;

inline uint32_t le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

uint32_t fnv1a(const char *s) {
    uint32_t h = 2166136261u;
    for (; *s; s++) h = (h ^ (uint8_t)*s) * 16777619u;
    return h;
}

/* "/cd/cutscene/bg/x.csi" -> "cutscene/bg/x.csi" (the archive key) */
const char *relPath(const char *p) {
    if (p[0] == '/' && p[1] == 'c' && p[2] == 'd' && p[3] == '/') return p + 4;
    if (p[0] == '/') return p + 1;
    if (p[0] == '.' && p[1] == '/') return p + 2;
    return p;
}

}  // namespace

extern "C" int sr_vfs_mount(const char *ftbName, void *toc, uint32_t cap) {
    uint32_t lba = 0, size = 0;
    s_toc = nullptr;
    s_tocCount = 0;
    if (!sr_ftbFind(ftbName, &lba, &size) || !toc || cap < 2048) return -1;
    uint8_t *t = static_cast<uint8_t *>(toc);
    if (!sr_cdReadBlocking(lba, 1, t) || memcmp(t, "SRVF", 4) != 0) return -1;
    const uint32_t count = le32(t + 4), tocBytes = 12u + count * 12u;
    const uint32_t tocSectors = (tocBytes + 2047u) >> 11;
    if ((tocSectors << 11) > cap) return -1;
    if (tocSectors > 1 && !sr_cdReadBlocking(lba, tocSectors, t)) return -1;
    s_toc = t;
    s_tocCount = count;
    s_baseLba = lba;
    return 0;
}

extern "C" void sr_vfs_unmount(void) {
    s_toc = nullptr;
    s_tocCount = 0;
}

extern "C" int sr_vfs_locate(const char *path, uint32_t *lba, uint32_t *size) {
    if (!path) return -1;
    if (s_toc) {
        const uint32_t h = fnv1a(relPath(path));
        uint32_t lo = 0, hi = s_tocCount;
        while (lo < hi) { /* the TOC is sorted by hash */
            const uint32_t mid = (lo + hi) >> 1;
            const uint8_t *e = s_toc + 12u + mid * 12u;
            const uint32_t eh = le32(e);
            if (eh == h) {
                *lba = s_baseLba + le32(e + 4);
                *size = le32(e + 8);
                return 0;
            }
            if (eh < h) lo = mid + 1;
            else hi = mid;
        }
    }
    /* FILES.TBL: the upper-cased basename */
    const char *b = path;
    for (const char *c = path; *c; c++)
        if (*c == '/') b = c + 1;
    char name[24];
    unsigned n = 0;
    for (; b[n] && n < sizeof(name) - 1; n++) name[n] = (b[n] >= 'a' && b[n] <= 'z') ? (char)(b[n] - 32) : b[n];
    name[n] = 0;
    return sr_ftbFind(name, lba, size) ? 0 : -1;
}

extern "C" FILE *fopen(const char *path, const char *mode) {
    if (!mode || mode[0] != 'r') return nullptr;
    uint32_t lba = 0, size = 0;
    if (sr_vfs_locate(path, &lba, &size) != 0) return nullptr;
    for (auto &f : s_files)
        if (!f.used) {
            f.used = true;
            f.lba = lba;
            f.size = size;
            f.pos = 0;
            return &f;
        }
    return nullptr;
}

extern "C" size_t fread(void *dst, size_t size, size_t n, FILE *f) {
    if (!f || !f->used || !size) return 0;
    uint32_t want = (uint32_t)(size * n);
    if (f->pos >= f->size) return 0;
    if (want > f->size - f->pos) want = f->size - f->pos;
    uint8_t *d = static_cast<uint8_t *>(dst);
    uint32_t done = 0;
    while (done < want) {
        const uint32_t pos = f->pos + done, sec = pos >> 11, in = pos & 2047u, left = want - done;
        if (in == 0 && left >= 2048u && (((uintptr_t)(d + done)) & 3u) == 0) {
            /* whole sectors straight into the caller's buffer */
            const uint32_t count = left >> 11;
            if (!sr_cdReadBlocking(f->lba + sec, count, d + done)) break;
            done += count << 11;
            continue;
        }
        if (!sr_cdReadBlocking(f->lba + sec, 1, g_srSector2k)) break;
        uint32_t take = 2048u - in;
        if (take > left) take = left;
        memcpy(d + done, g_srSector2k + in, take);
        done += take;
    }
    f->pos += done;
    return done / size;
}

extern "C" int fseek(FILE *f, long off, int whence) {
    if (!f || !f->used) return -1;
    long base = whence == SEEK_CUR ? (long)f->pos : whence == SEEK_END ? (long)f->size : 0;
    const long p = base + off;
    if (p < 0 || p > (long)f->size) return -1;
    f->pos = (uint32_t)p;
    return 0;
}

extern "C" long ftell(FILE *f) { return f && f->used ? (long)f->pos : -1; }

extern "C" int fclose(FILE *f) {
    if (!f || !f->used) return -1;
    f->used = false;
    return 0;
}

extern "C" int sscanf(const char *s, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int got = 0;
    for (const char *f = fmt; *f; f++) {
        if (*f == ' ') {
            while (*s == ' ' || *s == '\t') s++;
            continue;
        }
        if (*f != '%' || (f[1] != 'd' && f[1] != 'u')) break;
        f++;
        while (*s == ' ' || *s == '\t') s++;
        bool neg = false;
        if (*s == '-') {
            neg = true;
            s++;
        }
        if (*s < '0' || *s > '9') break;
        long v = 0;
        while (*s >= '0' && *s <= '9') v = v * 10 + (*s++ - '0');
        if (*f == 'd') *va_arg(ap, int *) = (int)(neg ? -v : v);
        else *va_arg(ap, unsigned *) = (unsigned)(neg ? -v : v);
        got++;
    }
    va_end(ap);
    return got;
}
