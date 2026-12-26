/* The reader's side of the stock oracle (exfat_stock_oracle.py): platform/store/volume.c over a disk image
 * that the player's stock libufs wrote.
 *
 *   exfat_oracle_reader <image> <lba> [<path> <size> <seed>]... [-- <folder> <name>...]
 *
 * Locates the one volume (it must be exFAT at <lba>, the only candidate, the answer complete), opens it
 * pinned with its own identity, and for each file: the fold lookup and the exact UTF-8 lookup find the
 * same entry, its size is <size> and its bytes are (k * 7 + seed) & 0xff, read in one call; a size of -1
 * means the name must be absent under both lookups. After "--", the walk of <folder> must report exactly
 * the names given, in any order, each once. Prints "volume fs=.. lba=.. digest=.. b106=.. b107=.. b112=.."
 * (the boot sector's masked bytes, for the caller's comparison across a mount) and one line per check;
 * exit 0 only if every check held. */
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "platform/store/volume.h"

static int fd = -1;
static int dev_read(void *ctx, uint64_t lba, uint32_t count, uint8_t *buf) {
 size_t n = (size_t)count * 512u;
 (void)ctx;
 return pread(fd, buf, n, (off_t)(lba * 512u)) == (ssize_t)n ? 0 : -1;
}
static struct ub_vol_scratch S;
struct names { int n; char *want[16]; int seen[16]; int extra; };
static int on_name(void *ctx, const char *lfn, size_t lfn_len, const char *sfn, size_t sfn_len, const struct ub_vol_entry *e) {
 struct names *w = ctx;
 int hit = 0;
 (void)sfn; (void)sfn_len; (void)e;
 for (int i = 0; i < w->n; i++)
  if (strlen(w->want[i]) == lfn_len && !memcmp(w->want[i], lfn, lfn_len)) { w->seen[i]++; hit = 1; }
 if (!hit) { printf("walk: unexpected name %.*s\n", (int)lfn_len, lfn); w->extra++; }
 return 0;
}
int main(int argc, char **argv) {
 struct ub_vol_dev d;
 struct ub_vol_found f;
 struct ub_ufs_media p;
 struct ub_vol v;
 struct stat st;
 uint8_t bs[512];
 uint32_t lba;
 int bad = 0, i;
 if (argc < 3) { fprintf(stderr, "usage: %s image lba [path size seed]... [-- folder name...]\n", argv[0]); return 2; }
 fd = open(argv[1], O_RDONLY);
 if (fd < 0 || fstat(fd, &st) || pread(fd, bs, 512, (off_t)strtoull(argv[2], 0, 0) * 512) != 512) { perror(argv[1]); return 2; }
 lba = (uint32_t)strtoul(argv[2], 0, 0);
 d.read = dev_read; d.ctx = 0; d.sectors = (uint64_t)st.st_size / 512u;
 if (ub_vol_locate(&d, &f, &S) || f.fs != UB_UFS_FS_EXFAT || f.lba != lba || f.candidates != 1 || f.incomplete || f.io_error) {
  printf("locate: fs=%u lba=%u candidates=%u incomplete=%u io=%u\n", f.fs, f.lba, f.candidates, f.incomplete, f.io_error);
  return 1;
 }
 memset(&p, 0, sizeof p);
 p.version = 3; p.flags = UB_UFS_ID_VOLUME; p.fs = f.fs; p.vol_lba = f.lba; p.vbr_digest = f.vbr_digest;
 if (ub_vol_open_pinned(&v, &d, &p, &S)) { printf("open: err %u\n", v.err); return 1; }
 printf("volume fs=%u lba=%u digest=%08x b106=%02x b107=%02x b112=%02x\n", f.fs, f.lba, f.vbr_digest, bs[106], bs[107], bs[112]);
 for (i = 3; i + 2 < argc && strcmp(argv[i], "--"); i += 3) {
  const char *path = argv[i];
  long long size = strtoll(argv[i + 1], 0, 0);
  unsigned seed = (unsigned)strtoul(argv[i + 2], 0, 0);
  struct ub_vol_entry e, x;
  int rf = ub_vol_lookup_path(&v, path, &e), rx = ub_vol_lookup_path_utf8(&v, path, strlen(path), &x);
  if (size < 0) {
   int ok = rf == 1 && rx == 1;
   printf("file %s absent %s (fold %d, exact %d)\n", path, ok ? "ok" : "BAD", rf, rx);
   bad |= !ok;
   continue;
  }
  if (rf || rx || e.dir || e.first != x.first || e.size != x.size || e.size != (uint64_t)size) {
   printf("file %s BAD lookup (fold %d, exact %d, size %llu, err %u)\n", path, rf, rx, (unsigned long long)e.size, v.err);
   bad = 1;
   continue;
  }
  {
   uint8_t *buf = malloc((size_t)size + 1);
   uint32_t got = 0, wrong = 0;
   int rr = buf ? v.fs->read(&v, &e, buf, (uint32_t)size + 1u, &got) : -1;
   for (uint32_t k = 0; !rr && k < got; k++) wrong += buf[k] != (uint8_t)(k * 7u + seed);
   printf("file %s size=%lld read=%d got=%u wrong=%u %s\n", path, size, rr, got, wrong, !rr && got == size && !wrong ? "ok" : "BAD");
   bad |= rr || got != size || wrong;
   free(buf);
  }
 }
 if (i < argc && !strcmp(argv[i], "--") && i + 1 < argc) {
  struct names w;
  int rw;
  memset(&w, 0, sizeof w);
  for (int k = i + 2; k < argc && w.n < 16; k++) w.want[w.n++] = argv[k];
  rw = ub_vol_walk_path(&v, argv[i + 1], on_name, &w);
  for (int k = 0; k < w.n; k++) if (w.seen[k] != 1) { printf("walk: %s seen %d times\n", w.want[k], w.seen[k]); bad = 1; }
  printf("walk %s rc=%d names=%d extra=%d %s\n", argv[i + 1], rw, w.n, w.extra, !rw && !w.extra ? "ok" : "BAD");
  bad |= rw || w.extra;
 }
 close(fd);
 return bad;
}
