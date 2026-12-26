/* Test helper: builds exFAT volumes from the exFAT specification, deterministically and without mkfs,
 * independent of the reader (platform/store/volume.c): the boot region with its checksum (and the
 * backup region), one FAT, a contiguous allocation bitmap (at cluster 2, or at a chosen cluster), a
 * compressed up-case table (identity except a-z -> A-Z) with its checksum, the label, and File sets with
 * SetChecksum and NameHash (UTF-8 names stored as UTF-16, surrogate pairs included), benign
 * secondaries, NoFatChain and chained files and folders, sets across sector and cluster boundaries.
 * Uses the sparse struct img of fat32_image.h. Header-only; include it once after fat32_image.h. */
#ifndef UB_TEST_EXFAT_IMAGE_H
#define UB_TEST_EXFAT_IMAGE_H
#include "tests/platform/store/fat32_image.h"

#define XF_EOC 0xFFFFFFFFu
struct xf {
 struct img *m;
 uint64_t lba, vol_len;
 uint32_t spc_shift, fat_off, fat_len, heap_off, clusters, root, next;
 uint32_t bitmap_first, bitmap_n, upcase_first;
 uint64_t bitmap_dl;
};
/* A folder: its first cluster and cluster count; root: grows by FAT links; contig: NoFatChain. */
struct xdir { uint32_t first, n; uint8_t contig, root; };

static void xf_die(const char *why) { fprintf(stderr, "exfat_image: %s\n", why); exit(2); }
static uint64_t xf_clba(const struct xf *x, uint32_t c) { return x->lba + x->heap_off + ((uint64_t)(c - 2u) << x->spc_shift); }
static uint32_t xf_csize(const struct xf *x) { return 512u << x->spc_shift; }
static void xf_set_fat(struct xf *x, uint32_t c, uint32_t v) { put32(img_sec(x->m, x->lba + x->fat_off + (c >> 7)) + ((c & 127u) << 2), v); }
static uint32_t xf_fat(struct xf *x, uint32_t c) {
 const uint8_t *s = img_get(x->m, x->lba + x->fat_off + (c >> 7)), *e;
 if (!s) return 0;
 e = s + ((c & 127u) << 2);
 return (uint32_t)e[0] | ((uint32_t)e[1] << 8) | ((uint32_t)e[2] << 16) | ((uint32_t)e[3] << 24);
}
/* the allocation bit of cluster c */
static void xf_bit(struct xf *x, uint32_t c, int on) {
 uint32_t i = c - 2u;
 uint8_t *s = img_sec(x->m, xf_clba(x, x->bitmap_first) + (i >> 12));
 if (on) s[(i & 4095u) >> 3] |= (uint8_t)(1u << (i & 7u)); else s[(i & 4095u) >> 3] &= (uint8_t)~(1u << (i & 7u));
}
static uint32_t xf_take(struct xf *x) {               /* the next free cluster (skipping the bitmap's range) */
 while (x->next >= x->bitmap_first && x->next < x->bitmap_first + x->bitmap_n) x->next++;
 if (x->next >= x->clusters + 2u) xf_die("volume full");
 return x->next++;
}
static uint32_t xf_alloc(struct xf *x) { uint32_t c = xf_take(x); xf_set_fat(x, c, XF_EOC); xf_bit(x, c, 1); return c; }
static uint32_t xf_sum32(uint32_t s, uint8_t b) { return ((s & 1u) ? 0x80000000u : 0u) + (s >> 1) + b; }
static uint16_t xf_sum16(uint16_t s, uint8_t b) { return (uint16_t)(((s & 1u) ? 0x8000u : 0u) + (s >> 1) + b); }
/* Sector 11 and the backup region from sectors 0-10 (call after any boot-region change). */
static void xf_seal(struct xf *x) {
 uint32_t sum = 0;
 for (unsigned s = 0; s < 11; s++) {
  const uint8_t *p = img_sec(x->m, x->lba + s);
  for (unsigned i = 0; i < 512; i++) if (s || (i != 106 && i != 107 && i != 112)) sum = xf_sum32(sum, p[i]);
 }
 for (unsigned i = 0; i < 512; i += 4) put32(img_sec(x->m, x->lba + 11) + i, sum);
 for (unsigned s = 0; s < 12; s++) memcpy(img_sec(x->m, x->lba + 12 + s), img_sec(x->m, x->lba + s), 512);
}
static unsigned xf_utf16(const char *s, uint16_t *u, unsigned cap) {   /* UTF-8 -> UTF-16 (well-formed input) */
 unsigned n = 0;
 const uint8_t *p = (const uint8_t *)s;
 while (*p) {
  uint32_t c;
  if (*p < 0x80) c = *p++;
  else if ((*p & 0xE0) == 0xC0) { c = ((uint32_t)(p[0] & 0x1F) << 6) | (p[1] & 0x3F); p += 2; }
  else if ((*p & 0xF0) == 0xE0) { c = ((uint32_t)(p[0] & 0x0F) << 12) | ((uint32_t)(p[1] & 0x3F) << 6) | (p[2] & 0x3F); p += 3; }
  else { c = ((uint32_t)(p[0] & 0x07) << 18) | ((uint32_t)(p[1] & 0x3F) << 12) | ((uint32_t)(p[2] & 0x3F) << 6) | (p[3] & 0x3F); p += 4; }
  if (c >= 0x10000u) { if (n + 2 > cap) xf_die("name"); c -= 0x10000u; u[n++] = (uint16_t)(0xD800u + (c >> 10)); u[n++] = (uint16_t)(0xDC00u + (c & 0x3FFu)); }
  else { if (n + 1 > cap) xf_die("name"); u[n++] = (uint16_t)c; }
 }
 return n;
}
/* NameHash over the up-cased units (this builder's up-case table: a-z -> A-Z, everything else itself). */
static uint16_t xf_name_hash(const uint16_t *u, unsigned n) {
 uint16_t h = 0;
 for (unsigned i = 0; i < n; i++) {
  uint16_t c = u[i] >= 'a' && u[i] <= 'z' ? (uint16_t)(u[i] - 32u) : u[i];
  h = xf_sum16(h, (uint8_t)c); h = xf_sum16(h, (uint8_t)(c >> 8));
 }
 return h;
}
/* Slot k of a folder (32-byte entries), growing the root by one cluster when needed. */
static uint8_t *xf_slot(struct xf *x, struct xdir *d, unsigned k) {
 unsigned per = 16u << x->spc_shift;
 uint32_t c = d->first, i = 0;
 while (k >= per) {
  k -= per; i++;
  if (d->contig) { if (i >= d->n) xf_die("folder full"); c = d->first + i; }
  else {
   uint32_t nx = xf_fat(x, c);
   if (nx == XF_EOC) { if (!d->root) xf_die("folder full"); nx = xf_alloc(x); xf_set_fat(x, c, nx); d->n++; }
   c = nx;
  }
 }
 return img_sec(x->m, xf_clba(x, c) + (k >> 4)) + (k & 15u) * 32u;
}
static unsigned xf_free_slot(struct xf *x, struct xdir *d) {
 unsigned k = 0;
 while (xf_slot(x, d, k)[0]) k++;
 return k;
}
/* Recomputes the SetChecksum of the File set whose primary is slot k (after a test changed it). */
static void xf_resum(struct xf *x, struct xdir *d, unsigned k) {
 uint8_t *p = xf_slot(x, d, k);
 unsigned sc = p[1];
 uint16_t s = 0;
 for (unsigned j = 0; j <= sc; j++) {
  const uint8_t *e = xf_slot(x, d, k + j);
  for (unsigned i = 0; i < 32; i++) if (j || (i != 2 && i != 3)) s = xf_sum16(s, e[i]);
 }
 put16(p + 2, s);
}
/* A File set at the folder's first free slot: name (UTF-8), attributes, stream flags (1 AllocationPossible,
 * 2 NoFatChain), first cluster, DataLength, ValidDataLength, `extra` benign 0xE0 secondaries. Returns
 * the primary's slot. */
static unsigned xf_set(struct xf *x, struct xdir *d, const char *name, uint16_t attr, uint8_t flags, uint32_t first,
                       uint64_t dl, uint64_t vdl, unsigned extra) {
 uint16_t u[300];
 unsigned n = xf_utf16(name, u, 300), names = (n + 14) / 15, k0 = xf_free_slot(x, d), k = k0;
 uint8_t *e;
 if (!n || n > 255 || 1 + names + extra > 255) xf_die("set");
 e = xf_slot(x, d, k++); memset(e, 0, 32); e[0] = 0x85; e[1] = (uint8_t)(1 + names + extra); put16(e + 4, attr);
 e = xf_slot(x, d, k++); memset(e, 0, 32); e[0] = 0xC0; e[1] = flags; e[3] = (uint8_t)n; put16(e + 4, xf_name_hash(u, n));
 put64(e + 8, vdl); put32(e + 20, first); put64(e + 24, dl);
 for (unsigned p = 0; p < names; p++) {
  e = xf_slot(x, d, k++); memset(e, 0, 32); e[0] = 0xC1;
  for (unsigned q = 0; q < 15 && p * 15 + q < n; q++) put16(e + 2 + 2 * q, u[p * 15 + q]);
 }
 for (unsigned j = 0; j < extra; j++) { e = xf_slot(x, d, k++); memset(e, 0, 32); e[0] = 0xE0; }
 xf_resum(x, d, k0);
 return k0;
}
enum { XF_CHAIN = 0, XF_CONTIG = 1, XF_FRAG = 2 };
/* n clusters for a file or folder: XF_CHAIN linked in the FAT, XF_CONTIG a NoFatChain range (FAT
 * entries left 0), XF_FRAG linked with a free cluster between each two. Their bits are set. */
static uint32_t xf_clusters(struct xf *x, uint64_t n, int mode) {
 uint32_t first = 0, prev = 0;
 for (uint64_t i = 0; i < n; i++) {
  uint32_t c = xf_take(x);
  if (mode == XF_FRAG && i) { c = xf_take(x); }
  if (mode != XF_CONTIG) { xf_set_fat(x, c, XF_EOC); if (prev) xf_set_fat(x, prev, c); }
  xf_bit(x, c, 1);
  if (!first) first = c;
  prev = c;
 }
 return first;
}
/* A file of len bytes (data NULL: no data sectors written, a sparse file); returns its primary's slot. */
static unsigned xf_file(struct xf *x, struct xdir *d, const char *name, const uint8_t *data, uint64_t len, int mode) {
 uint64_t cs = xf_csize(x), n = (len + cs - 1) / cs;
 uint32_t first = n ? xf_clusters(x, n, mode) : 0, c = first;
 for (uint64_t i = 0; data && i < n; i++) {
  for (uint64_t off = 0; off < cs && i * cs + off < len; off += 512) {
   uint64_t at = i * cs + off, take = len - at < 512 ? len - at : 512;
   memcpy(img_sec(x->m, xf_clba(x, c) + off / 512), data + at, (size_t)take);
  }
  c = mode == XF_CONTIG ? c + 1 : xf_fat(x, c);
 }
 return xf_set(x, d, name, 0x20, (uint8_t)(mode == XF_CONTIG ? 3 : 1), first, len, len, 0);
}
static struct xdir xf_mkdir(struct xf *x, struct xdir *parent, const char *name, uint32_t n, int contig) {
 struct xdir d;
 uint64_t dl = (uint64_t)n * xf_csize(x);
 d.first = xf_clusters(x, n, contig ? XF_CONTIG : XF_CHAIN); d.n = n; d.contig = (uint8_t)contig; d.root = 0;
 xf_set(x, parent, name, 0x10, (uint8_t)(contig ? 3 : 1), d.first, dl, dl, 0);
 return d;
}
/* A volume of `sectors` at lba with 2^spc_shift sectors per cluster; bitmap_at: the bitmap's first cluster
 * (0: cluster 2, before everything else). label NULL: no label entry. Returns the root. */
static struct xdir xf_mkfs_at(struct xf *x, struct img *m, uint64_t lba, uint64_t sectors, unsigned spc_shift,
                              const char *label, uint32_t bitmap_at) {
 static const uint16_t upcase[30] = {0xFFFF, 0x0061, 'A', 'B', 'C', 'D', 'E', 'F', 'G', 'H', 'I', 'J', 'K', 'L', 'M', 'N', 'O',
                                     'P', 'Q', 'R', 'S', 'T', 'U', 'V', 'W', 'X', 'Y', 'Z', 0xFFFF, 0xFF85};
 struct xdir root;
 uint8_t *bs, *e, *u;
 uint32_t usum = 0, spc = 1u << spc_shift;
 unsigned k = 0;
 memset(x, 0, sizeof *x);
 x->m = m; x->lba = lba; x->vol_len = sectors; x->spc_shift = spc_shift; x->fat_off = 32;
 x->fat_len = (uint32_t)((((sectors >> spc_shift) + 2) * 4 + 511) / 512);
 x->heap_off = (x->fat_off + x->fat_len + spc - 1) & ~(spc - 1);
 x->clusters = (uint32_t)((sectors - x->heap_off) >> spc_shift);
 x->bitmap_dl = ((uint64_t)x->clusters + 7) / 8;
 x->bitmap_n = (uint32_t)((x->bitmap_dl + xf_csize(x) - 1) / xf_csize(x));
 x->bitmap_first = bitmap_at ? bitmap_at : 2;
 x->next = 2;
 xf_set_fat(x, 0, 0xFFFFFFF8u); xf_set_fat(x, 1, XF_EOC);
 for (uint32_t i = 0; i < x->bitmap_n; i++) {
  uint32_t c = x->bitmap_first + i;
  xf_set_fat(x, c, i + 1 < x->bitmap_n ? c + 1 : XF_EOC);
  xf_bit(x, c, 1);
 }
 x->upcase_first = xf_alloc(x);
 u = img_sec(m, xf_clba(x, x->upcase_first));
 for (unsigned i = 0; i < 30; i++) put16(u + 2 * i, upcase[i]);
 for (unsigned i = 0; i < 60; i++) usum = xf_sum32(usum, u[i]);
 x->root = xf_alloc(x);
 root.first = x->root; root.n = 1; root.contig = 0; root.root = 1;
 if (label) {
  uint16_t lu[11];
  unsigned ln = xf_utf16(label, lu, 11);
  e = xf_slot(x, &root, k++); e[0] = 0x83; e[1] = (uint8_t)ln;
  for (unsigned i = 0; i < ln; i++) put16(e + 2 + 2 * i, lu[i]);
 }
 e = xf_slot(x, &root, k++); e[0] = 0x81; put32(e + 20, x->bitmap_first); put64(e + 24, x->bitmap_dl);
 e = xf_slot(x, &root, k++); e[0] = 0x82; put32(e + 4, usum); put32(e + 20, x->upcase_first); put64(e + 24, 60);
 bs = img_sec(m, lba);
 bs[0] = 0xEB; bs[1] = 0x76; bs[2] = 0x90; memcpy(bs + 3, "EXFAT   ", 8);
 put64(bs + 64, lba); put64(bs + 72, sectors); put32(bs + 80, x->fat_off); put32(bs + 84, x->fat_len);
 put32(bs + 88, x->heap_off); put32(bs + 92, x->clusters); put32(bs + 96, x->root); put32(bs + 100, 0x1234ABCDu ^ (uint32_t)lba);
 put16(bs + 104, 0x0100); bs[108] = 9; bs[109] = (uint8_t)spc_shift; bs[110] = 1; bs[111] = 0x80; bs[112] = 0xFF;
 bs[510] = 0x55; bs[511] = 0xAA;
 for (unsigned s = 1; s <= 8; s++) { uint8_t *p = img_sec(m, lba + s); p[510] = 0x55; p[511] = 0xAA; }   /* extended boot signatures */
 xf_seal(x);
 return root;
}
static struct xdir xf_mkfs(struct xf *x, struct img *m, uint64_t lba, uint64_t sectors, unsigned spc_shift) {
 return xf_mkfs_at(x, m, lba, sectors, spc_shift, "HELPER", 0);
}
#endif
