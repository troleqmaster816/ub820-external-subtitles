/* Shared read-only USB access for the single-threaded stick tools.
 *
 * Each tool binds the player's libc 2.20 without its headers: the few
 * calls are declared here (host tests use the host's headers). */
#if !defined(UB_HOST_TEST)
typedef long ub_ssize;
extern int open(const char *path, int flags, ...);
extern int close(int fd);
extern ub_ssize pread64(int fd, void *buf, unsigned long n, long long off);
extern int *__errno_location(void);
#define UB_EINTR 4
#define UB_O_RDONLY  0
#define UB_O_CLOEXEC 0x80000      /* ARM */
#define UB_O_DIRECT  0x10000      /* ARM */
#else
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
typedef ssize_t ub_ssize;
#define UB_EINTR EINTR
#define UB_O_RDONLY  O_RDONLY
#define UB_O_CLOEXEC O_CLOEXEC
#define UB_O_DIRECT  0            /* the test's disk images are regular files on tmpfs */
#endif
#include "platform/store/ident.h"
#include "platform/store/raw.h"

/* A request of `count` sectors is served by aligned windows of at most 64 KiB: each window starts at the
 * 4 KiB block holding the next wanted sector and ends at the 4 KiB boundary after the request's end, or 64
 * KiB later, whichever comes first, so O_DIRECT works for 512- and 4096-byte logical blocks alike and no
 * read is ever larger than the buffer, whatever the request's alignment. Sizes beyond 2^54 sectors are
 * refused by the sysfs reader, so every byte offset stays below 2^63.
 * Each window's read must return the whole window, or exactly the bytes up to the disk's end (the kernel's
 * blkdev_read_iter truncates there), which then hold the wanted sectors; any other short read is an
 * error, and there is no second read. EINTR is the only retry. */
#define RAW_WINDOW 65536u

#define RAW_SECTORS_MAX (1ull << 54)                         /* the sysfs reader's bound: byte offsets < 2^63 */
#ifdef UB_HOST_TEST
int ufs3_raw_fail_lba = -1;                                  /* tests: the sector whose read fails once */
long long ufs3_raw_short_at = -1;                            /* tests: the block read at this offset comes back short, once */
int ufs3_raw_eintr = 0;                                      /* tests: this many reads fail EINTR first */
unsigned ufs3_raw_preads;                                    /* tests: reads issued */
long long ufs3_raw_count_from = -1;                          /* tests: count the reads at or above this offset */
unsigned ufs3_raw_preads_from;
#endif
static ub_ssize pread_retry(int fd, void *b, unsigned long n, long long off) {
 ub_ssize got;
 do {
#ifdef UB_HOST_TEST
  ufs3_raw_preads++;
  if (ufs3_raw_count_from >= 0 && off >= ufs3_raw_count_from) ufs3_raw_preads_from++;
  if (ufs3_raw_fail_lba >= 0 && off <= (long long)ufs3_raw_fail_lba * 512 && (long long)ufs3_raw_fail_lba * 512 < off + (long long)n) {
   ufs3_raw_fail_lba = -1;
   return -1;
  }
  if (ufs3_raw_eintr > 0) { ufs3_raw_eintr--; *__errno_location() = UB_EINTR; got = -1; continue; }
  if (ufs3_raw_short_at >= 0 && off == ufs3_raw_short_at) { ufs3_raw_short_at = -1; n = 1024; }
#endif
  got = pread64(fd, b, n, off);
 } while (got < 0 && *__errno_location() == UB_EINTR);
 return got;
}
static int raw_read(void *ctx, uint64_t lba, uint32_t count, uint8_t *buf) {
 struct ufs3_raw *r = ctx;
 uint64_t end = r->sectors << 9, from, at, stop;
 if (lba >= r->sectors || count > r->sectors - lba) return -1;  /* the whole range, by subtraction */
 from = at = lba << 9;
 stop = (lba + count) << 9;
 while (at < stop) {
  uint64_t base = at & ~4095ull, top = (stop + 4095u) & ~4095ull;
  uint64_t len = top - base < RAW_WINDOW ? top - base : RAW_WINDOW, take = base + len - at;
  ub_ssize got = pread_retry(r->fd, r->work->block, (unsigned long)len, (long long)base);
  if (take > stop - at) take = stop - at;
  if (got < 0) return -1;                                    /* an error is an error */
  if ((uint64_t)got != len && base + (uint64_t)got != end) return -1;   /* short, not at the disk's end */
  if ((uint64_t)got < at - base + take) return -1;           /* the wanted sectors were not delivered */
  for (uint64_t i = 0; i < take; i++) buf[at - from + i] = r->work->block[at - base + i];
  at += take;
 }
 return 0;
}
int ub_raw_open(struct ub_raw_work *work, const char *root, unsigned disk, uint64_t sectors, struct ufs3_raw *r) {
 char path[160];
 unsigned n = 0;
 r->fd = -1; r->work = work;
 if (disk > 4 || !sectors || sectors > RAW_SECTORS_MAX) return -1;
 for (const char *c = root; *c; c++) { if (n + 16 >= sizeof path) return -1; path[n++] = *c; }
 for (const char *c = "/dev/sd"; *c; c++) path[n++] = *c;
 path[n++] = (char)('a' + disk);
 path[n] = 0;
 r->fd = open(path, UB_O_RDONLY | UB_O_DIRECT | UB_O_CLOEXEC);
 if (r->fd < 0) return -1;
 r->sectors = sectors;
 r->dev.read = raw_read; r->dev.ctx = r; r->dev.sectors = sectors;
 return 0;
}
void ufs3_raw_close(struct ufs3_raw *r) {
 if (r->fd >= 0) close(r->fd);
 r->fd = -1;
}
int ub_raw_identity(struct ub_raw_work *work, const char *root, struct ub_ufs_media *m, int *raw_ok) {
 int st = ub_ident_sysfs(root, m);
 struct ufs3_raw r;
 struct ub_vol_found f;
 uint32_t block;
 *raw_ok = 0;
 if (st != UB_IDENT_READABLE) return st;
 if (ub_ident_block_size(root, m->disk, &block)) return st;      /* not readable: a pull in progress (MM_RAW) */
 if (block != UB_VOL_SECTOR) { *raw_ok = 1; return st; }        /* no raw view: no ID_VOLUME (unverifiable) */
 if (ub_raw_open(work, root, m->disk, m->disk_sectors, &r)) return st;
 if (!ub_vol_locate(&r.dev, &f, &work->scratch)) {
  *raw_ok = 1;
  if (f.fs != UB_UFS_FS_NONE) {
   m->flags |= UB_UFS_ID_VOLUME;
   m->fs = f.fs; m->vol_lba = f.lba; m->vbr_digest = f.vbr_digest;
  }
 }
 ufs3_raw_close(&r);
 return st;
}
int ub_raw_pinned(struct ub_raw_work *work, const char *root, const struct ub_ufs_media *m, struct ufs3_raw *raw, struct ub_vol *vol) {
 raw->fd = -1;
 if (!(m->flags & UB_UFS_ID_VOLUME)) return UB_VOL_E_STRUCT;
 if (ub_raw_open(work, root, m->disk, m->disk_sectors, raw)) return UB_VOL_E_IO;
 if (ub_vol_open_pinned(vol, &raw->dev, m, &work->scratch)) { ufs3_raw_close(raw); return vol->err ? vol->err : UB_VOL_E_STRUCT; }
 return 0;
}
