/* Raw volume locator and the file-system implementations; see volume.h. No mutable static: every
 * buffer and cache is the caller's struct ub_vol_scratch. */
#include "platform/store/volume.h"

static uint32_t get16(const uint8_t *p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8); }
static uint32_t get32(const uint8_t *p) { return get16(p) | (get16(p + 2) << 16); }
static uint64_t get64(const uint8_t *p) { return (uint64_t)get32(p) | ((uint64_t)get32(p + 4) << 32); }
static char fold(char c) { return c >= 'a' && c <= 'z' ? (char)(c - 32) : c; }

uint32_t ub_vol_crc32(const uint8_t *p, size_t n, uint32_t crc) {
 crc = ~crc;
 for (size_t i = 0; i < n; i++) {
  crc ^= p[i];
  for (int k = 0; k < 8; k++) crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
 }
 return ~crc;
}

/* ---- shared: failures, sectors, the per-operation caches and visited set ------------------------- */
/* Records why an operation failed (the first reason counts) and fails. */
static int fail(struct ub_vol *v, uint8_t why) { if (!v->err) v->err = why; return -1; }
static int is_exfat(const struct ub_vol *v) { return v->fs->id == UB_UFS_FS_EXFAT; }
/* One sector of the volume (rel to its start) into the scratch's sector. */
static int rd(struct ub_vol *v, uint64_t rel) {
 return v->dev->read(v->dev->ctx, v->lba + rel, 1, v->s->sector) ? fail(v, UB_VOL_E_IO) : 0;
}
static int cluster_ok(const struct ub_vol *v, uint32_t c) { return c >= 2 && c < v->clusters + 2u; }
static uint64_t cluster_lba(const struct ub_vol *v, uint32_t c) {
 return (uint64_t)v->data_lba + ((uint64_t)(c - 2u) << v->spc_shift);
}
/* A chain walk: every cluster in range and none twice among those the walk consumed, decided before
 * the cluster is read (an exact visited set, so a loop is refused at its first repeat, never after
 * bytes or entries came from it). The walks are bounded: a read (<= 1 MiB) and a directory scan
 * (<= 65536 entries) consume at most WALK_MAX clusters; one more is an error. */
#define WALK_MAX 4096u
#define WALK_SLOTS 8192u                                  /* open addressing, load <= 1/2 */
/* Every lookup, read, walk and open starts here: an empty visited set, empty FAT and bitmap caches, no
 * failure. */
static void op_begin(struct ub_vol *v) {
 struct ub_vol_scratch *s = v->s;
 s->u.scan.n = 0;
 for (unsigned i = 0; i < WALK_SLOTS; i++) s->u.scan.slot[i] = 0;    /* 0 is never a valid cluster */
 s->fat_cached[0] = s->fat_cached[1] = s->bitmap_cached = ~0ull;
 v->err = UB_VOL_E_NONE;
}
static int walk_step(struct ub_vol *v, uint32_t c) {
 uint32_t i, *slot = v->s->u.scan.slot;
 if (!cluster_ok(v, c)) return fail(v, UB_VOL_E_STRUCT);
 if (++v->s->u.scan.n > WALK_MAX) return fail(v, UB_VOL_E_CAP);
 for (i = (c * 2654435761u) & (WALK_SLOTS - 1u); slot[i]; i = (i + 1u) & (WALK_SLOTS - 1u))
  if (slot[i] == c) return fail(v, UB_VOL_E_STRUCT);      /* consumed before: a loop */
 slot[i] = c;
 return 0;
}
/* One FAT sector of copy k (0 FAT1, 1 FAT2) through the per-operation cache. */
static int fat_rd(struct ub_vol *v, unsigned k, uint64_t rel) {
 struct ub_vol_scratch *s = v->s;
 if (s->fat_cached[k] == rel) return 0;
 s->fat_cached[k] = ~0ull;
 if (v->dev->read(v->dev->ctx, v->lba + rel, 1, s->fat_sector[k])) return fail(v, UB_VOL_E_IO);
 s->fat_cached[k] = rel;
 return 0;
}
/* The FAT entry of c: 0 next cluster in *next (0 = end of chain), -1 error (out of range, a free or
 * bad link, the copies differ, a read error). FAT32: 28-bit entries from FAT1 and (two FATs) FAT2,
 * which must agree, end of chain >= 0x0FFFFFF8. exFAT: one FAT of 32-bit entries, end of chain exactly
 * 0xFFFFFFFF (0xFFFFFFF7 bad, 0xFFFFFFF8..0xFFFFFFFE undefined: refused). */
/* What a FAT entry says (mirror: FAT2's copy of a FAT32 entry, or 0). 0 *next (0 = end of chain), -1. */
static int link_value(struct ub_vol *v, uint32_t e, const uint8_t *mirror, uint32_t *next) {
 if (is_exfat(v)) {
  if (e == 0xFFFFFFFFu) { *next = 0; return 0; }
 } else {
  e &= 0x0FFFFFFFu;
  if (mirror && (get32(mirror) & 0x0FFFFFFFu) != e) return fail(v, UB_VOL_E_MIRROR);
  if (e >= 0x0FFFFFF8u) { *next = 0; return 0; }
 }
 if (!cluster_ok(v, e)) return fail(v, UB_VOL_E_STRUCT);
 *next = e;
 return 0;
}
static int fat_next(struct ub_vol *v, uint32_t c, uint32_t *next) {
 if (!cluster_ok(v, c)) return fail(v, UB_VOL_E_STRUCT);
 if (fat_rd(v, 0, (uint64_t)v->fat_lba + (c >> 7))) return -1;
 if (v->nfat == 2 && !is_exfat(v) && fat_rd(v, 1, (uint64_t)v->fat_lba + v->fat_sz + (c >> 7))) return -1;
 return link_value(v, get32(v->s->fat_sector[0] + ((c & 127u) << 2)),
                   v->nfat == 2 && !is_exfat(v) ? v->s->fat_sector[1] + ((c & 127u) << 2) : 0, next);
}
/* exFAT: the cluster's allocation bit must be set before anything of it is used (stock addresses the
 * bitmap contiguously from its first cluster: 0x2837b8c8, 0x2837b9d0, 1.82 = 1.85, confirmed);
 * bit c-2 is in sector bitmap_lba + ((c-2) >> 12). FAT32: the FAT is the allocation (no bitmap). */
static int bit_ok(struct ub_vol *v, uint32_t c) {
 struct ub_vol_scratch *s = v->s;
 uint32_t i = c - 2u;
 uint64_t at;
 if (!v->bitmap_sectors) return 0;
 if (!cluster_ok(v, c)) return fail(v, UB_VOL_E_STRUCT);
 at = v->bitmap_lba + (i >> 12);
 if (s->bitmap_cached != at) {
  s->bitmap_cached = ~0ull;
  if (v->dev->read(v->dev->ctx, v->lba + at, 1, s->bitmap_sector)) return fail(v, UB_VOL_E_IO);
  s->bitmap_cached = at;
 }
 return (s->bitmap_sector[(i & 4095u) >> 3] >> (i & 7u)) & 1u ? 0 : fail(v, UB_VOL_E_STRUCT);
}
/* Reads a file from its start (both file systems): N = the clusters its size needs; the i-th consumed
 * cluster has a valid link for i < N and end-of-chain for i == N (FAT chains; exFAT NoFatChain files
 * are the range first .. first+N-1 inside the heap, checked before any data sector), also when only a
 * prefix is wanted (a prefix ending inside the last cluster still checks its end-of-chain); every
 * consumed cluster's allocation bit (exFAT). Data are read in runs of adjacent clusters, at most 128
 * sectors per device read, after the run's links and bits were checked. Size 0: no cluster, or (FAT32)
 * one whose entry is end-of-chain. A content read needs ValidDataLength = DataLength (exFAT: stock
 * returns the stale on-disk bytes beyond it). */
enum prefix_mode { READ_BYTES, CHECK_HEAD };
static int file_prefix(struct ub_vol *v, const struct ub_vol_entry *f, uint8_t *buf, uint32_t cap, uint32_t *got, enum prefix_mode mode) {
 uint32_t shift = 9u + v->spc_shift, c = f->first, next = 0;
 uint64_t want = f->size < cap ? f->size : cap, need, i = 0, done = 0;
 op_begin(v);
 *got = 0;
 if (f->dir) return fail(v, UB_VOL_E_STRUCT);
 if (f->size > ((uint64_t)v->clusters << shift)) return fail(v, UB_VOL_E_STRUCT);   /* larger than the heap: no wrap below */
 need = (f->size + (1ull << shift) - 1u) >> shift;
 if (!f->size) {
  if (!c) return 0;
  if (is_exfat(v)) return fail(v, UB_VOL_E_STRUCT);           /* exFAT: DataLength 0 has no cluster */
  if (fat_next(v, c, &next)) return -1;
  return next ? fail(v, UB_VOL_E_STRUCT) : 0;                  /* an empty file owns one cluster at most */
 }
 if (!f->vdl_ok) return fail(v, UB_VOL_E_STRUCT);
 if (f->contig && (!cluster_ok(v, c) || need > (uint64_t)v->clusters + 2u - c)) return fail(v, UB_VOL_E_STRUCT);
 while (mode == CHECK_HEAD || done < want) {
  uint32_t start = c;
  uint64_t run = 0, lba, bytes;
  for (;;) {                                                   /* one run: links and bits before its data */
   if (f->contig) next = i + 1u < need ? c + 1u : 0;
   else if (walk_step(v, c) || fat_next(v, c, &next)) return -1;   /* out of range (0 included), a loop */
   if (bit_ok(v, c)) return -1;
   i++; run++;
   if (i < need ? !next : next != 0) return fail(v, UB_VOL_E_STRUCT);   /* shorter, or longer, than the size */
   if (mode == CHECK_HEAD) return next == c ? fail(v, UB_VOL_E_STRUCT) : 0;
   if (done + (run << shift) >= want || next != c + 1u) break;
   c = next;
  }
  lba = cluster_lba(v, start);
  bytes = run << shift;
  if (bytes > want - done) bytes = want - done;
  while (bytes) {
   uint64_t secs = bytes >> 9 > 128u ? 128u : bytes >> 9;
   if (secs) {
    if (v->dev->read(v->dev->ctx, v->lba + lba, (uint32_t)secs, buf + done)) return fail(v, UB_VOL_E_IO);
    lba += secs; done += secs << 9; bytes -= secs << 9;
   } else {                                                    /* the last partial sector */
    if (rd(v, lba)) return -1;
    for (uint64_t k = 0; k < bytes; k++) buf[done + k] = v->s->sector[k];
    done += bytes; bytes = 0;
   }
  }
  *got = (uint32_t)done;
  c = next;
 }
 return 0;
}
static int vol_read(struct ub_vol *v, const struct ub_vol_entry *f, uint8_t *buf, uint32_t cap, uint32_t *got) {
 return file_prefix(v, f, buf, cap, got, READ_BYTES);
}
/* Check the allocation start only. Preserve an earlier failure in this decision. */
int ub_vol_check_head(struct ub_vol *v, const struct ub_vol_entry *f) {
 uint32_t ignored;
 if (!v->fs || v->err) return fail(v, UB_VOL_E_STRUCT);
 return file_prefix(v, f, 0, 0, &ignored, CHECK_HEAD);
}

/* 1 when the UTF-16 units encode exactly the bytes k[0..nk) as UTF-8 (surrogate pairs combined; an unpaired
 * surrogate never matches; bytes that are not valid UTF-8 never match, as every encoding here is canonical). */
static int utf16_is_utf8(const uint16_t *u, unsigned nu, const char *k, size_t nk) {
 size_t at = 0;
 for (unsigned i = 0; i < nu; i++) {
  uint32_t c = u[i];
  uint8_t b[4];
  unsigned len;
  if (c >= 0xD800u && c <= 0xDBFFu) {
   if (i + 1u >= nu || u[i + 1] < 0xDC00u || u[i + 1] > 0xDFFFu) return 0;
   c = 0x10000u + ((c - 0xD800u) << 10) + (u[++i] - 0xDC00u);
  } else if (c >= 0xDC00u && c <= 0xDFFFu) return 0;
  if (c < 0x80u) { b[0] = (uint8_t)c; len = 1; }
  else if (c < 0x800u) { b[0] = (uint8_t)(0xC0u | (c >> 6)); b[1] = (uint8_t)(0x80u | (c & 0x3Fu)); len = 2; }
  else if (c < 0x10000u) { b[0] = (uint8_t)(0xE0u | (c >> 12)); b[1] = (uint8_t)(0x80u | ((c >> 6) & 0x3Fu)); b[2] = (uint8_t)(0x80u | (c & 0x3Fu)); len = 3; }
  else { b[0] = (uint8_t)(0xF0u | (c >> 18)); b[1] = (uint8_t)(0x80u | ((c >> 12) & 0x3Fu)); b[2] = (uint8_t)(0x80u | ((c >> 6) & 0x3Fu)); b[3] = (uint8_t)(0x80u | (c & 0x3Fu)); len = 4; }
  if (nk - at < len) return 0;
  for (unsigned j = 0; j < len; j++) if ((uint8_t)k[at + j] != b[j]) return 0;
  at += len;
 }
 return at == nk;
}
static int ascii_only(const char *k, size_t n) { for (size_t i = 0; i < n; i++) if ((uint8_t)k[i] >= 0x80u) return 0; return 1; }

/* ---- the extent map (both file systems) ---------------------------------------------------------- */
/* One window of a region (the FAT, a FAT copy, the bitmap) at rel base: the `per` sectors (64 or 128)
 * holding `sector`, clipped to the region, into the scratch's window at off; *cached is the window's first
 * sector (~0: none). The map's FAT phase and bitmap phase never use the buffer together. */
static int win_rd(struct ub_vol *v, uint64_t base, uint64_t region, uint64_t sector, uint32_t per, uint32_t off, uint64_t *cached) {
 uint64_t first = sector & ~(uint64_t)(per - 1u);
 uint64_t count = region - first < per ? region - first : per;
 if (*cached == first) return 0;
 *cached = ~0ull;
 if (v->dev->read(v->dev->ctx, v->lba + base + first, (uint32_t)count, v->s->u.map.win + off)) return fail(v, UB_VOL_E_IO);
 *cached = first;
 return 0;
}
/* fat_next through 64 KiB windows: exFAT one window of 128 FAT sectors; FAT32 64 sectors of each copy. */
static int map_link(struct ub_vol *v, uint32_t c, uint32_t *next) {
 struct ub_vol_scratch *s = v->s;
 uint64_t sec = c >> 7;
 uint32_t at = (uint32_t)((c & 127u) << 2);
 int two = v->nfat == 2 && !is_exfat(v);
 uint32_t per = is_exfat(v) ? 128u : 64u;
 if (!cluster_ok(v, c)) return fail(v, UB_VOL_E_STRUCT);
 if (win_rd(v, v->fat_lba, v->fat_sz, sec, per, 0, &s->fat_cached[0])) return -1;
 if (two && win_rd(v, (uint64_t)v->fat_lba + v->fat_sz, v->fat_sz, sec, 64u, 32768u, &s->fat_cached[1])) return -1;
 return link_value(v, get32(s->u.map.win + ((sec - s->fat_cached[0]) << 9) + at),
                   two ? s->u.map.win + 32768u + ((sec - s->fat_cached[1]) << 9) + at : 0, next);
}
/* exFAT: the allocation bit of c through a window of 128 bitmap sectors (524,288 clusters). */
static int map_bit(struct ub_vol *v, uint32_t c) {
 struct ub_vol_scratch *s = v->s;
 uint32_t i = c - 2u;
 uint64_t sec = i >> 12;
 if (win_rd(v, v->bitmap_lba, v->bitmap_sectors, sec, 128u, 0, &s->bitmap_cached)) return -1;
 return (s->u.map.win[((sec - s->bitmap_cached) << 9) + ((i & 4095u) >> 3)] >> (i & 7u)) & 1u ? 0 : fail(v, UB_VOL_E_STRUCT);
}
static void sift(const struct ub_vol_extent *x, uint16_t *o, uint32_t i, uint32_t n) {
 for (;;) {
  uint32_t l = 2u * i + 1u, m = i;
  uint16_t t;
  if (l < n && x[o[l]].lba > x[o[m]].lba) m = l;
  if (l + 1u < n && x[o[l + 1u]].lba > x[o[m]].lba) m = l + 1u;
  if (m == i) return;
  t = o[i]; o[i] = o[m]; o[m] = t; i = m;
 }
}
/* The runs of a file: NoFatChain one run first .. first+N-1 inside the heap (no FAT read); a FAT chain by the
 * per-cluster rule (valid link for i < N, end of chain at N; FAT32 both copies equal), adjacent clusters
 * merged; no visited set (WALK_MAX would cap a file at 2 MiB on 512-byte clusters): the walk is bounded by
 * N, and a repeated cluster (only reachable when the FAT changes between window reads) shows as two runs
 * that overlap, found after the walk by a heap sort of an index of the runs by LBA. Then (exFAT) the
 * allocation bit of every mapped cluster, NoFatChain runs included. No division, no allocation. */
static int vol_map(struct ub_vol *v, const struct ub_vol_entry *f, struct ub_vol_extent *ext, uint32_t cap, uint32_t *n) {
 struct ub_vol_scratch *s = v->s;
 uint32_t shift = 9u + v->spc_shift, limit = cap < UB_VOL_MAP_MAX ? cap : UB_VOL_MAP_MAX, c = f->first, next = 0, r = 0;
 uint64_t need;
 uint16_t *o = s->u.map.order;
 s->fat_cached[0] = s->fat_cached[1] = s->bitmap_cached = ~0ull;
 v->err = UB_VOL_E_NONE;
 *n = 0;
 if (f->dir || f->size > ((uint64_t)v->clusters << shift)) return fail(v, UB_VOL_E_STRUCT);
 need = (f->size + (1ull << shift) - 1u) >> shift;
 if (!f->size) {
  if (!c) return 0;
  if (is_exfat(v)) return fail(v, UB_VOL_E_STRUCT);
  if (map_link(v, c, &next)) return -1;
  return next ? fail(v, UB_VOL_E_STRUCT) : 0;                  /* FAT32: one end-of-chain cluster at most */
 }
 if (!f->vdl_ok) return fail(v, UB_VOL_E_STRUCT);
 if (f->contig) {
  if (!cluster_ok(v, c) || need > (uint64_t)v->clusters + 2u - c) return fail(v, UB_VOL_E_STRUCT);
  if (!limit) return fail(v, UB_VOL_E_CAP);
  ext[0].lba = v->lba + cluster_lba(v, c); ext[0].sectors = need << v->spc_shift;
  r = 1;
 } else {
  for (uint64_t i = 0; i < need; i++, c = next) {
   uint64_t at;
   if (map_link(v, c, &next)) return -1;
   if (i + 1u < need ? !next : next != 0) return fail(v, UB_VOL_E_STRUCT);
   at = v->lba + cluster_lba(v, c);
   if (r && ext[r - 1u].lba + ext[r - 1u].sectors == at) { ext[r - 1u].sectors += 1ull << v->spc_shift; continue; }
   if (r == limit) return fail(v, UB_VOL_E_CAP);
   ext[r].lba = at; ext[r].sectors = 1ull << v->spc_shift; o[r] = (uint16_t)r;
   r++;
  }
  for (uint32_t i = r >> 1; i-- > 0;) sift(ext, o, i, r);
  for (uint32_t e = r; e-- > 1;) { uint16_t t = o[0]; o[0] = o[e]; o[e] = t; sift(ext, o, 0, e); }
  for (uint32_t i = 1; i < r; i++)
   if (ext[o[i - 1u]].lba + ext[o[i - 1u]].sectors > ext[o[i]].lba) return fail(v, UB_VOL_E_STRUCT);   /* a cluster twice */
 }
 if (v->bitmap_sectors) {
  s->fat_cached[0] = s->fat_cached[1] = ~0ull;                 /* the window now holds the bitmap */
  for (uint32_t k = 0; k < r; k++) {
   uint32_t c0 = (uint32_t)((ext[k].lba - v->lba - v->data_lba) >> v->spc_shift) + 2u;
   uint64_t cn = ext[k].sectors >> v->spc_shift;
   for (uint64_t j = 0; j < cn; j++) if (map_bit(v, c0 + (uint32_t)j)) return -1;
  }
 }
 *n = r;
 return 0;
}

/* ---- FAT32 ------------------------------------------------------------------------------------- */
static int log2_exact(uint32_t v, uint32_t *shift) {
 uint32_t s = 0;
 if (!v || (v & (v - 1u))) return -1;
 while ((1u << s) != v) s++;
 *shift = s;
 return 0;
}
/* A FAT32 boot sector by the BPB rules of the FAT specification (512-byte sectors only); anything else
 * is "not FAT32 here". *refused: the BPB is FAT32 but unverifiable by our rules: two FATs not mirrored
 * (BPB_ExtFlags bit 7 set: only the active one is written, the two cannot be compared) or one FAT that is
 * not the active one (ExtFlags bits 0-3 nonzero). */
static int fat32_geometry(const uint8_t *bs, uint32_t *spc_shift, uint32_t *fat_lba, uint32_t *data_lba,
                          uint32_t *root, uint32_t *clusters, uint32_t *total, uint8_t *nfat_out, uint32_t *fat_sz,
                          int *refused) {
 uint32_t bps = get16(bs + 11), spc = bs[13], rsv = get16(bs + 14), nfat = bs[16], rootent = get16(bs + 17);
 uint32_t tot16 = get16(bs + 19), fat16 = get16(bs + 22), tot32 = get32(bs + 32), fat32 = get32(bs + 36);
 uint32_t ext = get16(bs + 40), rootc = get32(bs + 44), shift, count;
 uint64_t data;
 if (bs[510] != 0x55 || bs[511] != 0xAA || (bs[0] != 0xEB && bs[0] != 0xE9)) return -1;
 if (bps != 512 || log2_exact(spc, &shift) || shift > 7 || !rsv || !nfat || nfat > 2) return -1;
 if (rootent || tot16 || fat16 || !fat32 || !tot32 || rootc < 2) return -1;
 data = (uint64_t)rsv + (uint64_t)nfat * fat32;                            /* wide: no wrap */
 if (data >= tot32) return -1;
 count = (uint32_t)((tot32 - data) >> shift);
 if (count < 65525u || count > 0x0FFFFFF5u || rootc >= count + 2u) return -1;
 if ((uint64_t)(count + 2u) * 4u > (uint64_t)fat32 * 512u) return -1;   /* the FAT must hold every cluster */
 *refused = nfat == 2 ? (ext & 0x80u) != 0 : (ext & 0x0Fu) != 0;
 *spc_shift = shift; *fat_lba = rsv; *data_lba = (uint32_t)data; *root = rootc; *clusters = count; *total = tot32;
 *nfat_out = (uint8_t)nfat; *fat_sz = fat32;
 return 0;
}
static int fat32_probe(const uint8_t bs[UB_VOL_SECTOR], uint64_t *sectors) {
 uint32_t a, b, c, d, e, total, f;
 uint8_t n;
 int refused;
 if (fat32_geometry(bs, &a, &b, &c, &d, &e, &total, &n, &f, &refused)) return 0;
 *sectors = total;
 return refused ? 2 : 1;
}
static uint32_t fat32_digest(const uint8_t bs[UB_VOL_SECTOR]) { return ub_ufs_fnv1a(bs, UB_VOL_SECTOR); }
static int fat32_open(struct ub_vol *v, const uint8_t bs[UB_VOL_SECTOR]) {
 uint32_t total;
 int refused;
 if (fat32_geometry(bs, &v->spc_shift, &v->fat_lba, &v->data_lba, &v->root, &v->clusters, &total, &v->nfat, &v->fat_sz, &refused) ||
     refused)
  return fail(v, UB_VOL_E_STRUCT);
 return 0;
}
static int fat32_root(struct ub_vol *v, struct ub_vol_entry *out) {
 out->first = v->root; out->size = 0; out->dir = 1; out->contig = 0; out->vdl_ok = 1; out->reserved = 0;
 return 0;
}
/* The 8.3 name "NAME.EXT" of a directory entry, folded to upper case. */
static size_t short_name(const uint8_t *e, char out[13]) {
 size_t n = 0, i, k;
 for (k = 8; k && e[k - 1] == ' '; k--) {}
 for (i = 0; i < k; i++) out[n++] = fold((char)(i == 0 && e[0] == 0x05 ? 0xE5 : e[i]));
 for (k = 11; k > 8 && e[k - 1] == ' '; k--) {}
 if (k > 8) { out[n++] = '.'; for (i = 8; i < k; i++) out[n++] = fold((char)e[i]); }
 out[n] = 0;
 return n;
}
static uint8_t lfn_sum(const uint8_t *e) {
 uint8_t s = 0;
 for (int i = 0; i < 11; i++) s = (uint8_t)(((s & 1u) << 7) + (s >> 1) + e[i]);
 return s;
}
static int same_folded(const char *a, size_t na, const char *b, size_t nb) {
 if (na != nb) return 0;
 for (size_t i = 0; i < na; i++) if (fold(a[i]) != fold(b[i])) return 0;
 return 1;
}
/* One directory entry as a scan reports it: the raw 32 bytes, the valid long name (lfn_len 0 if none)
 * and the 8.3 name. Returns 0 to go on, 1 to stop (found), -1 an error. */
typedef int (*dir_visit)(struct ub_vol *v, void *ctx, const uint8_t *e, const char *lfn, size_t lfn_len,
                         const char *sfn, size_t sfn_len);
/* The one FAT32 directory scan (lookup and walk): every cluster's FAT entry is read (both copies)
 * before its sectors are scanned; entries up to the 0x00 mark; after the mark, or at a match, the
 * scan stops reading entries, and after the mark the rest of the chain is still followed and checked
 * (a match returns at once, as DFAT stops there too). 1 stopped by visit, 0 complete, -1 error. */
static int fat32_scan(struct ub_vol *v, const struct ub_vol_entry *dir, dir_visit visit, void *ctx) {
 static const uint8_t lfn_at[13] = {1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30};
 char lfn[256], sn[13];
 uint32_t c = dir->first, next = 0, entries = 0;
 int lfn_ok = 0, rc;
 uint8_t lfn_ck = 0;
 unsigned lfn_next = 0;                                       /* the ordinal the next long-name part must carry */
 size_t lfn_len = 0;
 op_begin(v);
 if (!dir->dir) return fail(v, UB_VOL_E_STRUCT);
 while (c) {
  if (walk_step(v, c)) return -1;                            /* out of range, or a loop in the chain */
  if (fat_next(v, c, &next)) return -1;                      /* the link, mirrored, before the sectors */
  for (uint32_t s = 0; s < (1u << v->spc_shift); s++) {
   if (rd(v, cluster_lba(v, c) + s)) return -1;
   for (uint32_t i = 0; i < UB_VOL_SECTOR; i += 32) {
    const uint8_t *e = v->s->sector + i;
    if (++entries > 65536u) return fail(v, UB_VOL_E_CAP);
    if (e[0] == 0x00) goto end;                               /* end of directory */
    if (e[0] == 0xE5) { lfn_ok = 0; continue; }
    if ((e[11] & 0x3F) == 0x0F) {                              /* a long-name part */
     unsigned ord = e[0] & 0x1Fu;
     if (!ord || ord > 20 || (e[0] & 0x20)) { lfn_ok = 0; continue; }
     if (e[0] & 0x40) {
      lfn_ok = 1; lfn_ck = e[13]; lfn_len = 0; lfn_next = ord;
      for (size_t z = 0; z < sizeof lfn; z++) lfn[z] = 0;
      for (size_t z = 0; z < 255; z++) v->s->u.scan.name[z] = 0;
     }
     if (!lfn_ok || e[13] != lfn_ck || ord != lfn_next) { lfn_ok = 0; continue; }   /* N, N-1, ..., 1 in order */
     lfn_next--;
     for (unsigned k = 0; k < 13; k++) {
      uint32_t ch = get16(e + lfn_at[k]), at = (ord - 1u) * 13u + k;
      if (ch == 0x0000 || ch == 0xFFFF) continue;
      if (at >= 255) { lfn_ok = 0; break; }
      lfn[at] = ch < 0x80 ? (char)ch : (char)0x01;           /* non-ASCII never matches an ASCII name */
      v->s->u.scan.name[at] = (uint16_t)ch;                   /* the units, for exact keys */
      if (at + 1u > lfn_len) lfn_len = at + 1u;
     }
     continue;
    }
    if (e[11] & 0x08) { lfn_ok = 0; continue; }               /* volume label */
    {
     size_t n = short_name(e, sn);
     int valid = lfn_ok && !lfn_next && lfn_ck == lfn_sum(e);
     lfn_ok = 0;
     rc = visit(v, ctx, e, lfn, valid ? lfn_len : 0, sn, n);
     if (rc) return rc;
    }
   }
  }
  c = next;
 }
 return 0;
end:
 while (next) {                                               /* the rest of the chain, still checked */
  if (walk_step(v, next)) return -1;
  c = next;
  if (fat_next(v, c, &next)) return -1;
 }
 return 0;
}
/* An entry's cluster, size and kind; a folder with cluster 0 is the root only as "..". 0 / -1. */
static int entry_of(struct ub_vol *v, const uint8_t *e, struct ub_vol_entry *out) {
 out->first = (get16(e + 20) << 16) | get16(e + 26);
 out->size = get32(e + 28);
 out->dir = (e[11] & 0x10) ? 1 : 0;
 out->contig = 0; out->vdl_ok = 1; out->reserved = 0;
 if (out->dir && out->first < 2) {                            /* only ".." of a top folder names the root so */
  if (e[0] != '.' || e[1] != '.' || e[2] != ' ') return fail(v, UB_VOL_E_STRUCT);
  out->first = v->root;
 }
 return 0;
}
struct lookup_ctx { const struct ub_vol_key *k; struct ub_vol_entry *out; int ascii, seen, found; uint32_t ordinal; };
static int lookup_visit(struct ub_vol *v, void *ctx, const uint8_t *e, const char *lfn, size_t lfn_len,
                        const char *sfn, size_t sfn_len) {
 struct lookup_ctx *l = ctx;
 if (!same_folded(sfn, sfn_len, l->k->name, l->k->len) && !(lfn_len && same_folded(lfn, lfn_len, l->k->name, l->k->len))) return 0;
 if (entry_of(v, e, l->out)) return -1;
 if ((l->out->dir || l->out->size) && !cluster_ok(v, l->out->first)) return fail(v, UB_VOL_E_STRUCT);   /* before any read */
 return 1;
}
/* An exact key: the valid long name's UTF-8, else the 8.3 name ASCII-folded (never with a byte >= 0x80, an
 * OEM code page not modelled). The whole folder: a second entry equal to the key, or for an ASCII key folding
 * equal to it by its long or 8.3 name, is malformed. */
static int exact_visit(struct ub_vol *v, void *ctx, const uint8_t *e, const char *lfn, size_t lfn_len,
                       const char *sfn, size_t sfn_len) {
 struct lookup_ctx *l = ctx;
 const char *k = l->k->name;
 size_t kn = l->k->len;
 int sfn_eq = l->ascii && ascii_only(sfn, sfn_len) && same_folded(sfn, sfn_len, k, kn);
 l->ordinal++;
 int hit = lfn_len ? utf16_is_utf8(v->s->u.scan.name, (unsigned)lfn_len, k, kn) : sfn_eq;
 if (!hit && !sfn_eq && !(l->ascii && lfn_len && same_folded(lfn, lfn_len, k, kn))) return 0;
 if (sfn_len <= 2 && sfn[0] == '.' && (sfn_len == 1 || sfn[1] == '.')) return 0;      /* "." and ".." */
 if (++l->seen > 1) return fail(v, UB_VOL_E_STRUCT);
 if (!hit && l->k->exact != 2) return 0;
 v->matched = l->ordinal;
 if (entry_of(v, e, l->out)) return -1;
 if ((l->out->dir || l->out->size) && !cluster_ok(v, l->out->first)) return fail(v, UB_VOL_E_STRUCT);
 l->found = 1;
 return 0;
}
/* A derived companion key can be longer in UTF-8 than its on-disk name. */
static int key_length(const struct ub_vol_key *k) {
 if (k->len <= 255) return k->len != 0;
 size_t units;
 return k->exact && k->len <= 260 && ub_ufs_utf8((const uint8_t *)k->name,k->len,&units) && units <= 255;
}
/* FAT32 fold lookups keep DFAT's first match; exact lookups scan the whole folder. */
static int fat32_lookup(struct ub_vol *v, const struct ub_vol_entry *dir, const struct ub_vol_key *k, struct ub_vol_entry *out) {
 struct lookup_ctx l = {k, out, ascii_only(k->name, k->len), 0, 0, 0};
 int rc;
 v->err = UB_VOL_E_NONE;
 if (!dir->dir || !key_length(k)) return fail(v, UB_VOL_E_STRUCT);
 if (k->exact) return fat32_scan(v, dir, exact_visit, &l) ? -1 : l.found ? 0 : 1;
 rc = fat32_scan(v, dir, lookup_visit, &l);
 return rc < 0 ? -1 : rc == 1 ? 0 : 1;
}
struct walk_ctx { ub_vol_walk_cb cb; void *ctx; };
static int walk_visit(struct ub_vol *v, void *ctx, const uint8_t *e, const char *lfn, size_t lfn_len,
                      const char *sfn, size_t sfn_len) {
 struct walk_ctx *w = ctx;
 struct ub_vol_entry en;
 size_t k;
 if (sfn_len <= 2 && sfn[0] == '.' && (sfn_len == 1 || sfn[1] == '.')) return 0;   /* "." and ".." */
 for (k = 0; k < lfn_len && lfn[k]; k++) {}                   /* as a listing shows it: up to a NUL */
 en.first = (get16(e + 20) << 16) | get16(e + 26);
 en.size = get32(e + 28);
 en.dir = (e[11] & 0x10) ? 1 : 0;
 en.contig = 0; en.vdl_ok = 1; en.reserved = 0;
 return w->cb(w->ctx, k ? lfn : "", k, sfn, sfn_len, &en) ? fail(v, UB_VOL_E_STRUCT) : 0;
}
static int fat32_walk(struct ub_vol *v, const struct ub_vol_entry *dir, ub_vol_walk_cb cb, void *ctx) {
 struct walk_ctx w = {cb, ctx};
 v->err = UB_VOL_E_NONE;
 return fat32_scan(v, dir, walk_visit, &w) ? -1 : 0;
}
static const struct ub_vol_fs fat32 = {UB_UFS_FS_FAT32, fat32_probe, 0, fat32_digest, fat32_open, fat32_root,
                                       fat32_lookup, vol_read, fat32_walk, vol_map};

/* ---- exFAT (the exFAT specification; stock facts: 1.82 = 1.85, libufs code identical) ------------- */
/* Boot sector: recognised by the OEM name alone ("EXFAT   ", DFAT's own key, 0x28349940, confirmed);
 * verifiable (1) only with JumpBoot EB 76 90, bytes 11-63 zero, 55 AA, BytesPerSectorShift 9
 * (0x283751f8: stock mounts no other on a 512-byte device), SectorsPerClusterShift <= 16 (cluster
 * <= 32 MiB, 0x28349d4c), one FAT (two: TexFAT, 0x2834a8c4), ActiveFat and MediaFailure clear
 * (VolumeDirty allowed: Windows leaves it after an unsafe removal; 0x28378c68 checks neither),
 * revision 1.x, and a geometry inside VolumeLength; anything else with the OEM name is 2 (recognised
 * but refused). Every bound is wide or by subtraction. */
static int exfat_probe(const uint8_t bs[UB_VOL_SECTOR], uint64_t *sectors) {
 static const char oem[8] = {'E', 'X', 'F', 'A', 'T', ' ', ' ', ' '};
 uint64_t len = get64(bs + 72);
 uint32_t fo = get32(bs + 80), fl = get32(bs + 84), cho = get32(bs + 88), cc = get32(bs + 92), rootc = get32(bs + 96);
 for (int i = 0; i < 8; i++) if (bs[3 + i] != (uint8_t)oem[i]) return 0;
 if (bs[0] != 0xEB || bs[1] != 0x76 || bs[2] != 0x90 || bs[510] != 0x55 || bs[511] != 0xAA) return 2;
 for (int i = 11; i < 64; i++) if (bs[i]) return 2;
 if (bs[108] != 9 || bs[109] > 16 || bs[110] != 1 || (get16(bs + 106) & 0x5u) || bs[105] != 1) return 2;
 if (fo < 24 || (uint64_t)fl * 512u < ((uint64_t)cc + 2u) * 4u || (uint64_t)cho < (uint64_t)fo + fl) return 2;
 if (!cc || cc > 0xFFFFFFF5u || (uint64_t)cho + ((uint64_t)cc << bs[109]) > len) return 2;
 if (rootc < 2 || rootc - 2u >= cc) return 2;                     /* root in [2, ClusterCount + 1] */
 *sectors = len;
 return 1;
}
/* The main boot checksum over sector 0 (bytes 106, 107, 112 skipped) and sectors 1-10; every one of
 * sector 11's 128 words must hold it (stock 0x2837cf18 compares 32: ours is stricter). */
static int exfat_confirm(const struct ub_vol_dev *d, uint64_t lba, const uint8_t bs[UB_VOL_SECTOR], uint8_t sector[UB_VOL_SECTOR]) {
 uint32_t sum = 0;
 for (unsigned i = 0; i < UB_VOL_SECTOR; i++)
  if (i != 106 && i != 107 && i != 112) sum = ((sum & 1u) ? 0x80000000u : 0u) + (sum >> 1) + bs[i];
 for (unsigned s = 1; s <= 11; s++) {
  if (d->read(d->ctx, lba + s, 1, sector)) return -1;
  if (s < 11) { for (unsigned i = 0; i < UB_VOL_SECTOR; i++) sum = ((sum & 1u) ? 0x80000000u : 0u) + (sum >> 1) + sector[i]; }
  else for (unsigned i = 0; i < UB_VOL_SECTOR; i += 4) if (get32(sector + i) != sum) return 0;
 }
 return 1;
}
/* VolumeFlags (106, 107) and PercentInUse (112) as zero: the specification's own checksum exclusions;
 * stock rewrites 112 at every mount (0x28349d4c, 0x2834a2d8 -> 0x2834e5a4, confirmed). */
static uint32_t exfat_digest(const uint8_t bs[UB_VOL_SECTOR]) {
 uint32_t h = 2166136261u;
 for (unsigned i = 0; i < UB_VOL_SECTOR; i++) h = (h ^ (i == 106 || i == 107 || i == 112 ? 0u : bs[i])) * 16777619u;
 return h;
}
/* Geometry, then the allocation bitmap: the root's chain is walked (each link before its sectors, the
 * rest of the chain after the end mark too, 65,536 entries at most) and must hold exactly one in-use
 * 0x81 with BitmapFlags bit 0 clear; its first cluster in the heap, its length at least one bit per
 * cluster, its clusters a contiguous valid chain (stock reads and writes the bitmap from its first
 * cluster's LBA without the FAT: 0x2834ac14 +0x6c, 0x2837ae94, confirmed; a fragmented one is
 * corrupted by stock's own writes) and their own bits set. */
static int exfat_open(struct ub_vol *v, const uint8_t bs[UB_VOL_SECTOR]) {
 uint32_t c, next = 0, entries = 0, first = 0, count = 0, shift;
 uint64_t dl = 0, n;
 uint8_t bflags = 0;
 int ended = 0;
 if (exfat_probe(bs, &n) != 1) return fail(v, UB_VOL_E_STRUCT);
 v->spc_shift = bs[109]; v->fat_lba = get32(bs + 80); v->fat_sz = get32(bs + 84); v->data_lba = get32(bs + 88);
 v->clusters = get32(bs + 92); v->root = get32(bs + 96); v->nfat = 1; v->bitmap_lba = 0; v->bitmap_sectors = 0;
 shift = 9u + v->spc_shift;
 op_begin(v);
 for (c = v->root; c; c = next) {
  if (walk_step(v, c) || fat_next(v, c, &next)) return -1;
  for (uint32_t s = 0; !ended && s < (1u << v->spc_shift); s++) {
   if (rd(v, cluster_lba(v, c) + s)) return -1;
   for (uint32_t i = 0; i < UB_VOL_SECTOR; i += 32) {
    const uint8_t *e = v->s->sector + i;
    if (++entries > 65536u) return fail(v, UB_VOL_E_CAP);
    if (!e[0]) { ended = 1; break; }
    if (e[0] == 0x81) { count++; bflags = e[1]; first = get32(e + 20); dl = get64(e + 24); }
   }
  }
 }
 if (count != 1 || (bflags & 1u) || !cluster_ok(v, first)) return fail(v, UB_VOL_E_STRUCT);
 if (dl < (((uint64_t)v->clusters + 7u) >> 3) || dl > ((uint64_t)v->clusters << shift)) return fail(v, UB_VOL_E_STRUCT);
 n = (dl + (1ull << shift) - 1u) >> shift;
 if (n > (uint64_t)v->clusters + 2u - first) return fail(v, UB_VOL_E_STRUCT);
 for (uint64_t i = 0; i < n; i++) {
  if (fat_next(v, first + (uint32_t)i, &next)) return -1;
  if (next != (i + 1u < n ? first + (uint32_t)i + 1u : 0u)) return fail(v, UB_VOL_E_STRUCT);
 }
 v->bitmap_lba = cluster_lba(v, first);
 v->bitmap_sectors = (uint32_t)(((uint64_t)v->clusters + 4095u) >> 12);
 for (uint64_t i = 0; i < n; i++) if (bit_ok(v, first + (uint32_t)i)) return -1;
 return 0;
}
static int exfat_root(struct ub_vol *v, struct ub_vol_entry *out) {
 out->first = v->root; out->size = 0; out->dir = 1; out->contig = 0; out->vdl_ok = 1; out->reserved = 0;
 return 0;
}
/* An entry set read one entry at a time, so a set may cross any number of sector and cluster
 * boundaries; only the name's units are kept (the scratch's u.scan.name). */
enum { XS_OUT, XS_STREAM, XS_NAME, XS_TAIL, XS_BENIGN };
struct xset {
 uint8_t stage, flags, name_len, names;     /* names: name entries still expected */
 uint16_t sum, stored, attr, hash;
 uint32_t remain, units, first;             /* remain: secondaries still to come */
 uint64_t vdl, dl;
};
/* A complete File set: the delivered entry and its name units (name_len of them in u.scan.name). */
typedef int (*xvisit)(struct ub_vol *v, void *ctx, const struct ub_vol_entry *e, const uint16_t *name, unsigned len, uint16_t hash);
static uint16_t set_sum(uint16_t s, const uint8_t *e, int primary) {
 for (unsigned i = 0; i < 32; i++) {
  if (primary && (i == 2 || i == 3)) continue;
  s = (uint16_t)(((s & 1u) ? 0x8000u : 0u) + (s >> 1) + e[i]);
 }
 return s;
}
/* The structural rules of every complete File set, before any match is considered: VDL <= DL;
 * AllocationPossible clear only with nothing allocated; DL 0 <=> FirstCluster 0 (an empty file, also with
 * NoFatChain set, as Windows, macOS and Linux write it); otherwise the first cluster in the heap, DL
 * within the heap, a NoFatChain range inside it (by subtraction); a folder has a positive,
 * cluster-multiple length with VDL = DL. */
static int xset_entry(struct ub_vol *v, const struct xset *x, struct ub_vol_entry *out) {
 uint32_t shift = 9u + v->spc_shift;
 int folder = (x->attr & 0x10u) != 0;
 if (x->vdl > x->dl || (!(x->flags & 1u) && (x->dl || x->first))) return fail(v, UB_VOL_E_STRUCT);
 if (!x->dl) { if (x->first) return fail(v, UB_VOL_E_STRUCT); }
 else {
  if (!cluster_ok(v, x->first) || x->dl > ((uint64_t)v->clusters << shift)) return fail(v, UB_VOL_E_STRUCT);
  if ((x->flags & 2u) && ((x->dl + (1ull << shift) - 1u) >> shift) > (uint64_t)v->clusters + 2u - x->first)
   return fail(v, UB_VOL_E_STRUCT);
 }
 if (folder && (!x->dl || (x->dl & ((1ull << shift) - 1u)) || x->vdl != x->dl)) return fail(v, UB_VOL_E_STRUCT);
 out->size = x->dl; out->first = x->first; out->dir = (uint8_t)folder; out->contig = (x->flags >> 1) & 1u;
 out->vdl_ok = x->vdl == x->dl; out->reserved = 0;
 return 0;
}
/* One directory entry. 0 go on, 2 the end mark, 1 stopped by the visitor, -1 error. Outside a set:
 * 0x00 ends the directory; deleted entries (0x01-0x7F) and 0x81-0x83 (bitmap, up-case, label) are one
 * entry; 0x85 starts a File set (SecondaryCount 2..255: stock writes 0xE0/0xE1 secondaries,
 * 0x28381db8); 0xA0-0xBF is one entry or starts a benign set; anything else (an unknown critical
 * primary, an orphan secondary) is malformed. Inside a set every entry is in use; a File set is one
 * stream 0xC0, exactly ceil(NameLength/15) 0xC1 (units within NameLength nonzero; the padding after
 * it is not checked), then only benign secondaries 0xE0-0xFF, and its SetChecksum must hold; a benign
 * set holds only benign secondaries (its checksum is not read: nothing of it is used). */
static int xset_step(struct ub_vol *v, struct xset *x, const uint8_t *e, xvisit visit, void *ctx) {
 uint32_t t = e[0];
 struct ub_vol_entry en;
 if (x->stage == XS_OUT) {
  if (!t) return 2;
  if (t < 0x80u || t == 0x81u || t == 0x82u || t == 0x83u) return 0;
  if (t == 0x85u) {
   if (e[1] < 2u) return fail(v, UB_VOL_E_STRUCT);
   x->stage = XS_STREAM; x->remain = e[1]; x->stored = (uint16_t)get16(e + 2); x->attr = (uint16_t)get16(e + 4);
   x->sum = set_sum(0, e, 1);
   return 0;
  }
  if (t >= 0xA0u && t <= 0xBFu) { if (e[1]) { x->stage = XS_BENIGN; x->remain = e[1]; } return 0; }
  return fail(v, UB_VOL_E_STRUCT);
 }
 if (!(t & 0x80u)) return fail(v, UB_VOL_E_STRUCT);              /* an end mark or a deleted entry inside a set */
 if (x->stage == XS_BENIGN) { if (t < 0xE0u) return fail(v, UB_VOL_E_STRUCT); }
 else {
  x->sum = set_sum(x->sum, e, 0);
  if (x->stage == XS_STREAM) {
   if (t != 0xC0u || !e[3]) return fail(v, UB_VOL_E_STRUCT);
   x->flags = e[1]; x->name_len = e[3]; x->hash = (uint16_t)get16(e + 4); x->vdl = get64(e + 8);
   x->first = get32(e + 20); x->dl = get64(e + 24);
   x->names = 0; x->units = 0;
   for (uint32_t u = 0; u < x->name_len; u += 15u) x->names++;
   x->stage = XS_NAME;
  } else if (x->stage == XS_NAME) {
   if (t != 0xC1u) return fail(v, UB_VOL_E_STRUCT);
   for (unsigned k = 0; k < 15u && x->units < x->name_len; k++, x->units++) {
    uint16_t u = (uint16_t)get16(e + 2 + 2 * k);
    if (!u) return fail(v, UB_VOL_E_STRUCT);
    v->s->u.scan.name[x->units] = u;
   }
   if (!--x->names) x->stage = XS_TAIL;
  } else if (t < 0xE0u) return fail(v, UB_VOL_E_STRUCT);         /* the tail: benign secondaries only */
 }
 if (--x->remain) return 0;
 if (x->stage == XS_BENIGN) { x->stage = XS_OUT; return 0; }
 if (x->stage != XS_TAIL || x->sum != x->stored) return fail(v, UB_VOL_E_STRUCT);
 x->stage = XS_OUT;
 if (xset_entry(v, x, &en)) return -1;
 return visit(v, ctx, &en, v->s->u.scan.name, x->name_len, x->hash);
}
/* The one exFAT directory scan (lookup and walk). The root by its FAT chain to the end of chain; a
 * subfolder (a positive size) by its length: NoFatChain the range first .. first+n-1, else the FAT
 * chain, which must end exactly there. Per cluster: range, visited set and bound, the FAT link
 * (chained), the allocation bit, then its sectors; after the end mark no entries are read but the rest
 * of the folder's clusters are still checked. A directory that ends inside a set is malformed.
 * 1 stopped by visit, 0 complete, -1 error. The folder is copied first: a lookup's visitor may write
 * its result over the entry it was given (ub_vol_lookup_path walks with one entry). */
static int exfat_scan(struct ub_vol *v, const struct ub_vol_entry *dir_in, xvisit visit, void *ctx) {
 const struct ub_vol_entry dir = *dir_in;
 struct xset x = {0};
 uint32_t c = dir.first, next = 0, entries = 0;
 uint64_t n = dir.size >> (9u + v->spc_shift), i = 0;
 int root = !dir.size, ended = 0, rc;
 op_begin(v);
 x.stage = XS_OUT;
 if (!dir.dir) return fail(v, UB_VOL_E_STRUCT);
 if (!root && dir.contig && (!cluster_ok(v, c) || n > (uint64_t)v->clusters + 2u - c)) return fail(v, UB_VOL_E_STRUCT);
 while (c) {
  if (walk_step(v, c)) return -1;
  if (root || !dir.contig) {
   if (fat_next(v, c, &next)) return -1;
   if (!root && (i + 1u < n ? !next : next != 0)) return fail(v, UB_VOL_E_STRUCT);   /* the chain ends at the length */
  } else next = i + 1u < n ? c + 1u : 0;
  if (bit_ok(v, c)) return -1;
  i++;
  for (uint32_t s = 0; !ended && s < (1u << v->spc_shift); s++) {
   if (rd(v, cluster_lba(v, c) + s)) return -1;
   for (uint32_t k = 0; k < UB_VOL_SECTOR; k += 32) {
    if (++entries > 65536u) return fail(v, UB_VOL_E_CAP);
    rc = xset_step(v, &x, v->s->sector + k, visit, ctx);
    if (rc == 2) { ended = 1; break; }
    if (rc) return rc;
   }
  }
  c = next;
 }
 return x.stage == XS_OUT ? 0 : fail(v, UB_VOL_E_STRUCT);
}
/* NameHash of a name's up-cased units (only ASCII names are checked: their up-case is DFAT's on every
 * volume it mounts, 0x28378c68 refuses a table that folds ASCII otherwise). */
static uint16_t name_hash(const uint16_t *u, unsigned n) {
 uint16_t h = 0;
 for (unsigned i = 0; i < n; i++) {
  uint16_t c = u[i] >= 'a' && u[i] <= 'z' ? (uint16_t)(u[i] - 32u) : u[i];
  h = (uint16_t)(((h & 1u) ? 0x8000u : 0u) + (h >> 1) + (c & 0xFFu));
  h = (uint16_t)(((h & 1u) ? 0x8000u : 0u) + (h >> 1) + (c >> 8));
 }
 return h;
}
struct xlook { const struct ub_vol_key *k; struct ub_vol_entry *out; int ascii, seen, found; uint32_t ordinal; };
/* One object per name: the whole folder is scanned. A fold key matches a name folding equal to it; an exact
 * key the name whose UTF-8 is its bytes. A second entry that matches, or (an ASCII key) folds equal to the
 * key, is malformed. An ASCII name's NameHash must be its ASCII up-case's (DFAT finds names by hash first,
 * 0x2837eb28: a set with another hash is one stock never opens); a non-ASCII name's hash is not checked
 * (no up-case table is read). */
static int xlook_visit(struct ub_vol *v, void *ctx, const struct ub_vol_entry *e, const uint16_t *name, unsigned len, uint16_t hash) {
 struct xlook *l = ctx;
 int fold_eq = len == l->k->len, hit;
 l->ordinal++;
 for (unsigned i = 0; fold_eq && i < len; i++) if (name[i] >= 0x80u || fold((char)name[i]) != fold(l->k->name[i])) fold_eq = 0;
 hit = l->k->exact ? utf16_is_utf8(name, len, l->k->name, l->k->len) : fold_eq;
 if (!hit && !(fold_eq && l->ascii)) return 0;
 if (++l->seen > 1 || (fold_eq && name_hash(name, len) != hash)) return fail(v, UB_VOL_E_STRUCT);
 if (!hit && l->k->exact != 2) return 0;
 v->matched = l->ordinal;
 l->found = 1;
 *l->out = *e;
 return 0;
}
static int exfat_lookup(struct ub_vol *v, const struct ub_vol_entry *dir, const struct ub_vol_key *k, struct ub_vol_entry *out) {
 struct xlook l = {k, out, ascii_only(k->name, k->len), 0, 0, 0};
 v->err = UB_VOL_E_NONE;
 if (!dir->dir || !key_length(k)) return fail(v, UB_VOL_E_STRUCT);
 if (exfat_scan(v, dir, xlook_visit, &l)) return -1;
 return l.found ? 0 : 1;
}
struct xwalk { ub_vol_walk_cb cb; void *ctx; };
/* The walk's names as FAT32's: units below 0x80 as ASCII, others as 0x01; no 8.3 name. */
static int xwalk_visit(struct ub_vol *v, void *ctx, const struct ub_vol_entry *e, const uint16_t *name, unsigned len, uint16_t hash) {
 struct xwalk *w = ctx;
 char lfn[256];
 (void)hash;
 for (unsigned i = 0; i < len; i++) lfn[i] = name[i] < 0x80u ? (char)name[i] : (char)0x01;
 lfn[len] = 0;
 return w->cb(w->ctx, lfn, len, "", 0, e) ? fail(v, UB_VOL_E_STRUCT) : 0;
}
static int exfat_walk(struct ub_vol *v, const struct ub_vol_entry *dir, ub_vol_walk_cb cb, void *ctx) {
 struct xwalk w = {cb, ctx};
 v->err = UB_VOL_E_NONE;
 return exfat_scan(v, dir, xwalk_visit, &w) ? -1 : 0;
}
static const struct ub_vol_fs exfat = {UB_UFS_FS_EXFAT, exfat_probe, exfat_confirm, exfat_digest, exfat_open,
                                       exfat_root, exfat_lookup, vol_read, exfat_walk, vol_map};

/* The file systems, in DFAT's order (FAT first, then exFAT: 0x28349a18). No boot sector is accepted by
 * both (exFAT's probe 1 needs bytes 11..63 zero, FAT32's a BytesPerSec of 512 at 11); a pinned open asks
 * only the pinned file system's probe. */
const struct ub_vol_fs *const ub_vol_fs_table[] = {&fat32, &exfat};
const unsigned ub_vol_fs_count = sizeof ub_vol_fs_table / sizeof ub_vol_fs_table[0];

/* ---- the one acceptance path (locate and open) --------------------------------------------------- */
enum { ACC_OK, ACC_NONE, ACC_REFUSED, ACC_IO, ACC_IDENTITY };
/* The volume at lba inside `extent` sectors: its sector 0 read once into s->bs (every later step uses
 * that copy); the file system is the first table entry whose probe is not 0 (pin: the pinned one's,
 * whose probe must not be 0); the pinned digest is compared before anything is refused, so another
 * volume there is IDENTITY and the same volume refused is REFUSED; then probe 1, the size within the
 * extent, confirm, open. */
static int accept(struct ub_vol *v, const struct ub_vol_dev *d, struct ub_vol_scratch *s, uint64_t lba,
                  uint64_t extent, const struct ub_ufs_media *pin) {
 const struct ub_vol_fs *fs = 0;
 uint64_t size = 0;
 uint32_t dg;
 int p = 0, c;
 v->dev = d; v->s = s; v->lba = lba; v->fs = 0; v->err = UB_VOL_E_NONE; v->digest = 0;
 v->bitmap_lba = 0; v->bitmap_sectors = 0;
 if (d->read(d->ctx, lba, 1, s->bs)) return ACC_IO;
 for (unsigned i = 0; i < ub_vol_fs_count && !fs; i++) {
  if (pin && ub_vol_fs_table[i]->id != pin->fs) continue;
  p = ub_vol_fs_table[i]->probe(s->bs, &size);
  if (p || pin) fs = ub_vol_fs_table[i];
 }
 if (!fs) return pin ? ACC_REFUSED : ACC_NONE;                /* pinned on a file system not verified here */
 if (!p) return ACC_IDENTITY;                                 /* pinned: no such volume there any more */
 dg = fs->digest(s->bs);
 if (!dg) dg = 1;
 if (pin && dg != pin->vbr_digest) return ACC_IDENTITY;
 if (p != 1 || size > extent) return ACC_REFUSED;             /* recognised but refused; larger than its extent */
 c = fs->confirm ? fs->confirm(d, lba, s->bs, s->sector) : 1;
 if (c <= 0) return c < 0 ? ACC_IO : ACC_REFUSED;
 v->fs = fs; v->digest = dg;
 if (fs->open(v, s->bs)) return v->err == UB_VOL_E_IO ? ACC_IO : ACC_REFUSED;
 return ACC_OK;
}
int ub_vol_open_pinned(struct ub_vol *v, const struct ub_vol_dev *d, const struct ub_ufs_media *m, struct ub_vol_scratch *s) {
 uint8_t why;
 int rc;
 v->dev = d; v->s = s; v->fs = 0; v->lba = m->vol_lba; v->err = UB_VOL_E_NONE;
 if (!(m->flags & UB_UFS_ID_VOLUME) || m->fs == UB_UFS_FS_NONE || m->vol_lba >= d->sectors) return fail(v, UB_VOL_E_STRUCT);
 rc = accept(v, d, s, m->vol_lba, d->sectors - m->vol_lba, m);
 if (rc == ACC_OK) return 0;
 why = rc == ACC_IO ? UB_VOL_E_IO : rc == ACC_IDENTITY ? UB_VOL_E_IDENTITY : v->err == UB_VOL_E_CAP ? UB_VOL_E_CAP : UB_VOL_E_STRUCT;
 v->err = UB_VOL_E_NONE;
 return fail(v, why);
}
int ub_vol_check_digest(const struct ub_vol *v, uint8_t sector[UB_VOL_SECTOR]) {
 uint32_t dg;
 if (!v->fs) return -1;                                       /* not opened (a failed ub_vol_open_pinned) */
 if (v->dev->read(v->dev->ctx, v->lba, 1, sector)) return -1;
 dg = v->fs->digest(sector);
 if (!dg) dg = 1;
 return dg != v->digest;
}

/* ---- the locator ------------------------------------------------------------------------------- */
/* A candidate volume at lba inside a partition of `extent` sectors (an empty partition holds none;
 * one starting at or above 2^32 is "not a volume here"; one reaching past the disk's end is malformed
 * evidence). Accepted: a candidate; refused: incomplete (sticky); a read error: io_error. */
static void consider(const struct ub_vol_dev *d, uint64_t lba, uint64_t extent, struct ub_vol_found *f, struct ub_vol_scratch *s) {
 struct ub_vol v;
 if (!extent || lba >= 0x100000000ull) return;
 if (lba >= d->sectors || extent > d->sectors - lba) { f->incomplete = 1; return; }   /* subtraction: no wrap */
 switch (accept(&v, d, s, lba, extent, 0)) {
 case ACC_NONE: return;
 case ACC_IO: f->io_error = 1; return;                                  /* unknown, not absent */
 case ACC_OK:
  if (f->candidates < 255) f->candidates++;
  f->fs = v.fs->id; f->lba = (uint32_t)lba; f->vbr_digest = v.digest;
  return;
 default: f->incomplete = 1;                                            /* recognised but refused */
 }
}
static int extended(unsigned t) { return t == 0x05 || t == 0x0F || t == 0x85; }
/* The GPT behind a protective MBR: a defect (signature, size, CRC) leaves the structure unread
 * (incomplete), a read error is io_error; neither is ever cleared by a later success. The entry array
 * is read once, sector by sector: its CRC is computed over exactly count * 128 bytes and only the used
 * entries' (start, last) are kept, then considered after the CRC held. */
static void gpt(const struct ub_vol_dev *d, struct ub_vol_found *f, struct ub_vol_scratch *s) {
 uint32_t hsize, hcrc, count, esize, ecrc, secs, crc = 0, used = 0;
 uint64_t elba;
 uint8_t h[92];
 uint8_t *buf = s->sector;
 if (d->sectors < 2) { f->incomplete = 1; return; }
 if (d->read(d->ctx, 1, 1, buf)) { f->io_error = 1; return; }
 hsize = get32(buf + 12);
 if (buf[0] != 'E' || buf[1] != 'F' || buf[2] != 'I' || buf[3] != ' ' || buf[4] != 'P' || buf[5] != 'A' ||
     buf[6] != 'R' || buf[7] != 'T' || hsize < 92 || hsize > UB_VOL_SECTOR) { f->incomplete = 1; return; }
 hcrc = get32(buf + 16);
 buf[16] = buf[17] = buf[18] = buf[19] = 0;
 if (ub_vol_crc32(buf, hsize, 0) != hcrc) { f->incomplete = 1; return; }
 for (int i = 0; i < 92; i++) h[i] = buf[i];
 elba = get64(h + 72); count = get32(h + 80); esize = get32(h + 84); ecrc = get32(h + 88);
 if (esize != 128 || !count || count > 128) { f->incomplete = 1; return; }
 secs = (count * 128u + 511u) >> 9;
 if (elba < 2 || elba > d->sectors || secs > d->sectors - elba) { f->incomplete = 1; return; }  /* subtraction: no wrap */
 for (uint32_t sx = 0; sx < secs; sx++) {
  uint32_t bytes = count * 128u - sx * 512u;
  if (bytes > 512u) bytes = 512u;
  if (d->read(d->ctx, elba + sx, 1, buf)) { f->io_error = 1; return; }
  crc = ub_vol_crc32(buf, bytes, crc);
  for (uint32_t k = 0; k < bytes; k += 128u) {
   const uint8_t *e = buf + k;
   int any = 0;
   for (int z = 0; z < 16; z++) any |= e[z];
   if (!any) continue;
   s->gpt_span[used][0] = get64(e + 32); s->gpt_span[used][1] = get64(e + 40);
   used++;
  }
 }
 if (crc != ecrc) { f->incomplete = 1; return; }
 for (uint32_t k = 0; k < used; k++) {
  uint64_t start = s->gpt_span[k][0], last = s->gpt_span[k][1];
  if (last >= start) consider(d, start, last - start + 1u, f, s);      /* a reversed entry holds nothing */
 }
}
int ub_vol_locate(const struct ub_vol_dev *d, struct ub_vol_found *f, struct ub_vol_scratch *s) {
 uint8_t mbr[64];
 uint8_t *buf = s->sector;
 f->fs = UB_UFS_FS_NONE; f->candidates = 0; f->incomplete = 0; f->io_error = 0; f->lba = 0; f->vbr_digest = 0;
 if (!d->sectors || d->read(d->ctx, 0, 1, buf)) { f->io_error = 1; return -1; }
 for (unsigned i = 0; i < ub_vol_fs_count; i++) {
  uint64_t size;
  if (ub_vol_fs_table[i]->probe(buf, &size)) { consider(d, 0, d->sectors, f, s); goto done; }   /* partitionless */
 }
 if (buf[510] != 0x55 || buf[511] != 0xAA) goto done;
 for (int i = 0; i < 64; i++) mbr[i] = buf[446 + i];
 for (int p = 0; p < 4; p++) {
  const uint8_t *e = mbr + p * 16;
  unsigned type = e[4];
  uint32_t start = get32(e + 8), count = get32(e + 12);
  if (!type || !start) continue;
  if (type == 0xEE) { gpt(d, f, s); continue; }
  if (extended(type)) {
   /* the EBR chain, every EBR and logical volume inside the extended partition [start, end) */
   uint64_t at = start, end = (uint64_t)start + count;
   int hop;
   if (!count || start >= d->sectors || count > d->sectors - start) { f->incomplete = 1; continue; }   /* within the disk */
   for (hop = 0; hop < 16; hop++) {
    uint8_t ebr[32];
    uint64_t lstart, lcount;
    if (at >= end || at >= d->sectors) { f->incomplete = 1; break; }
    if (d->read(d->ctx, at, 1, buf)) { f->io_error = 1; break; }
    if (buf[510] != 0x55 || buf[511] != 0xAA) { f->incomplete = 1; break; }
    for (int i = 0; i < 32; i++) ebr[i] = buf[446 + i];
    lstart = at + get32(ebr + 8); lcount = get32(ebr + 12);
    if (ebr[4] && !extended(ebr[4]) && get32(ebr + 8)) {
     if (lstart >= end || lcount > end - lstart) { f->incomplete = 1; break; }   /* escapes its container */
     consider(d, lstart, lcount, f, s);
    }
    if (!extended(ebr[16 + 4]) || !get32(ebr + 16 + 8)) break;          /* the chain's end */
    at = (uint64_t)start + get32(ebr + 16 + 8);
   }
   if (hop == 16) f->incomplete = 1;                                     /* more links than followed */
   continue;
  }
  consider(d, start, count, f, s);
 }
done:
 if (f->candidates != 1 || f->incomplete || f->io_error) { f->fs = UB_UFS_FS_NONE; f->lba = 0; f->vbr_digest = 0; }
 return f->io_error ? -1 : 0;
}

int ub_vol_lookup_path(struct ub_vol *v, const char *path, struct ub_vol_entry *out) {
 struct ub_vol_entry at;
 v->err = UB_VOL_E_NONE;
 if (!v->fs) return fail(v, UB_VOL_E_STRUCT);                 /* not opened: refused, never absent */
 if (v->fs->root(v, &at)) return fail(v, UB_VOL_E_STRUCT);
 while (*path) {
  struct ub_vol_key k;
  size_t n = 0;
  int rc;
  while (path[n] && path[n] != '/') n++;
  if (!at.dir) return 1;
  k.name = path; k.len = (uint16_t)(n > 0xFFFFu ? 0xFFFFu : n); k.exact = 0; k.reserved = 0;
  rc = v->fs->lookup(v, &at, &k, &at);
  if (rc) return rc;
  path += n;
  if (*path == '/') path++;
 }
 *out = at;
 return 0;
}
static int lookup_exact(struct ub_vol *v, const char *path, size_t len, struct ub_vol_entry *out, int sync) {
 struct ub_vol_entry at;
 char leaf[260];
 size_t i = 0;
 v->err = UB_VOL_E_NONE;
 if (!v->fs) return fail(v, UB_VOL_E_STRUCT);                 /* not opened: refused, never absent */
 if (!len || path[0] == '/' || path[len - 1] == '/') return 1;
 for (size_t k = 0; k < len; k++) if (!path[k]) return 1;
 if (v->fs->root(v, &at)) return fail(v, UB_VOL_E_STRUCT);
 while (i < len) {
  struct ub_vol_key k;
  size_t n = 0;
  int rc;
  while (i + n < len && path[i + n] != '/') n++;
  if (sync && !at.dir) return fail(v,UB_VOL_E_STRUCT);
  if (!n || n > 255 || !at.dir) return 1;                    /* "//", a longer component, a file as a folder */
  k.name = path + i; k.len = (uint16_t)n; k.exact = 1; k.reserved = 0;
  if (sync && i+n == len) {
   size_t units;
   if (!ub_ufs_utf8((const uint8_t *)k.name,n,&units)) return fail(v, UB_VOL_E_STRUCT);
   if (units > 250) return 1;
   for (size_t j = 0; j < n; j++) leaf[j] = k.name[j];
   for (unsigned j = 0; j < 5; j++) leaf[n+j] = ".sync"[j];
   k.name = leaf;
   k.len = (uint16_t)(n+5);
  }
  rc = v->fs->lookup(v, &at, &k, &at);
  if (sync && rc == 1 && i+n < len) return fail(v,UB_VOL_E_STRUCT);
  if (rc) return rc;
  i += n + 1u;
 }
 *out = at;
 return 0;
}
int ub_vol_lookup_path_utf8(struct ub_vol *v, const char *path, size_t len, struct ub_vol_entry *out) {
 return lookup_exact(v,path,len,out,0);
}
int ub_vol_lookup_sync(struct ub_vol *v, const char *path, size_t len, struct ub_vol_entry *out) {
 if (!ub_ufs_exact_path((const uint8_t *)path,len)) return fail(v,UB_VOL_E_STRUCT);
 return lookup_exact(v,path,len,out,1);
}
int ub_vol_walk_path(struct ub_vol *v, const char *dir_rel, ub_vol_walk_cb cb, void *ctx) {
 struct ub_vol_entry d;
 int rc = ub_vol_lookup_path(v, dir_rel, &d);                 /* not opened: -1 there (STRUCT) */
 if (rc < 0) return -1;
 if (rc == 1) return 0;                                       /* no such folder: no names, complete */
 if (!d.dir) return -2;
 return v->fs->walk(v, &d, cb, ctx) ? -1 : 0;
}

/* The walk is complete even after a second hit. A later error vetoes the whole observation. */
struct starts { uint32_t first, hits, entries; };
static int count_start(void *ctx, const char *lfn, size_t ln, const char *sfn, size_t sn, const struct ub_vol_entry *e) {
 struct starts *t = ctx;
 (void)lfn; (void)ln; (void)sfn; (void)sn;
 t->entries++;
 if (t->first == e->first) t->hits++;
 return 0;
}
int ub_vol_dir_empty(struct ub_vol *v, const struct ub_vol_entry *dir) {
 struct starts t = {0};
 return v->fs && !v->err && !v->fs->walk(v, dir, count_start, &t) && !t.entries;
}
int ub_vol_inspect(struct ub_vol *v, const char *path, int stat_rc, uint32_t mode, uint64_t size,
                   uint32_t avoid, struct ub_vol_name *out) {
 struct ub_vol_entry dir, e;
 struct starts t = {0};
 if (!v->fs || v->err || (stat_rc && stat_rc != UB_UFS_ENOENT) || v->fs->root(v, &dir)) return UB_VOL_UNKNOWN;
 for (;;) {
  size_t n = 0;
  while (path[n] && path[n] != '/') n++;
  if (!n || n > 255 || dir.first == avoid || !ub_ufs_utf8((const uint8_t *)path, n, 0)) return UB_VOL_UNKNOWN;
  struct ub_vol_key key = {path, (uint16_t)n, 2, 0};
  int rc = v->fs->lookup(v, &dir, &key, &e);
  out->parent = dir.first;
  if (rc) return rc == 1 && !path[n] && stat_rc == UB_UFS_ENOENT ? UB_VOL_ABSENT : UB_VOL_UNKNOWN;
  if (!path[n]) break;
  if (!e.dir) return UB_VOL_UNKNOWN;
  dir = e; path += n + 1;
 }
 if (stat_rc || (mode & UB_UFS_S_IFMT) != (e.dir ? UB_UFS_S_IFDIR : UB_UFS_S_IFREG) ||
     (!e.dir && e.size != size)) return UB_VOL_UNKNOWN;
 out->entry = e; out->match = v->matched;
 if (!e.first) return e.dir || e.size ? UB_VOL_UNKNOWN : UB_VOL_EMPTY;
 if (!e.dir && ub_vol_check_head(v, &e)) return UB_VOL_UNKNOWN;
 t.first = e.first;
 if (v->fs->walk(v, &dir, count_start, &t) || !t.hits) return UB_VOL_UNKNOWN;
 if (t.hits > 1) return e.dir ? UB_VOL_UNKNOWN : UB_VOL_SHARED;
 return e.dir ? UB_VOL_DIR : UB_VOL_LOCAL;
}
