/* P15: a read-only stdio over the disc for the Dreamcast modules that open files by path (cutscene/, ...).
 *
 * A path "/cd/<dir>/<name>" is looked up in a mounted archive (tools/ps1/pack_vfs.py: "SRVF", a TOC of
 * {fnv1a("<dir>/<name>"), sector offset, size} sorted by hash, members sector-aligned), then in FILES.TBL by its
 * upper-cased basename. Reads go straight to the CD: whole aligned sectors by DMA into the caller's buffer, the
 * partial head / tail through one bounce sector. No decoding: the archives hold converted data.
 *
 * C linkage, so the C modules include this instead of FILE from a libc that has none. */
#pragma once
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct SrFile FILE;
#ifndef SEEK_SET
#define SEEK_SET 0
#define SEEK_CUR 1
#define SEEK_END 2
#endif

/* Mount an archive named in FILES.TBL (e.g. "CS.PAK"): its TOC is read into toc (cap bytes). 0 = ok. One archive at
 * a time; sr_vfs_unmount() forgets it (the TOC buffer belongs to the caller). */
int sr_vfs_mount(const char *ftbName, void *toc, uint32_t cap);
void sr_vfs_unmount(void);
/* where path's bytes are: lba of its first sector, size; 0 = found */
int sr_vfs_locate(const char *path, uint32_t *lba, uint32_t *size);

FILE *fopen(const char *path, const char *mode);
size_t fread(void *dst, size_t size, size_t n, FILE *f);
int fseek(FILE *f, long off, int whence);
long ftell(FILE *f);
int fclose(FILE *f);
int sscanf(const char *s, const char *fmt, ...); /* integers only: %d %u separated by spaces */

#ifdef __cplusplus
}
#endif
