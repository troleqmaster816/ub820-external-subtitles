/* Test helper: the raw side of a fake stick, built from the fake libufs mount (a directory tree), so
 * the tool's two views agree unless a test says otherwise (presence = raw walk | Stat,
 * W1b's raw read-back). The image is one volume at sector 2048 in an MBR, the same boot sector every
 * time (the identity does not change), files in name order:
 *   FAT32 (default; fat32_image.h): a long name for every name that is not an upper-case 8.3 name, and
 *     an 8.3 alias NAME~N.EXT unique per folder;
 *   exFAT (UB_FAKE_STICK_EXFAT; exfat_image.h): 4 KiB clusters, folders as NoFatChain ranges sized for
 *     their entries (as a PC makes them), files as FAT chains (as stock libufs writes them), a file over
 *     FS_DATA_MAX a NoFatChain range without data; a name byte that is not well-formed UTF-8 is stored as
 *     its Latin-1 character. After the first image of a world (mounted set) every image carries what a
 *     mount writes into the boot sector: VolumeDirty and PercentInUse (the identity's digest skips both).
 *
 * Overrides make the raw view differ from the mount on purpose (relative paths below the mount):
 *   FS_HIDE      the name is not on the raw volume
 *   FS_EXTRA     a raw-only file of that name (2 bytes "x\n"); with len a long name data[] (NUL-terminated)
 *                that is not the name; FAT32: with n11 its 8.3 name (exFAT has none: n11 is ignored)
 *   FS_CONTENT   the raw file holds data[0..len) instead
 *   FS_FLIP      the raw file's first byte differs
 *   FS_FAT2_LAST the file's last cluster: FAT32 FAT1 end-of-chain 0x0FFFFFFF, FAT2 0x0FFFFFF8 (not
 *                mirrored); exFAT 0xFFFFFFF8 (not an end of chain)
 *   FS_DIR       the raw entry is an empty folder
 *   FS_ALIAS83   FAT32: the raw entry has no long name: its 8.3 name is n11 (11 characters, space padded);
 *                exFAT: ignored
 * and refused_part adds, after the volume, an MBR partition holding an exFAT volume whose boot checksum
 * is broken (a volume stock mounts and the locator refuses).
 * Header-only; include it once after fat32_image.h. */
#ifndef UB_TEST_FAKE_STICK_H
#define UB_TEST_FAKE_STICK_H
#include <dirent.h>
#include <sys/stat.h>
#include "tests/platform/store/fat32_image.h"
#include "tests/platform/store/exfat_image.h"
#ifdef UB_FAKE_STICK_EXFAT
#define FS_EXFAT 1
#define FS_FS_ID UB_UFS_FS_EXFAT
#else
#define FS_EXFAT 0
#define FS_FS_ID UB_UFS_FS_FAT32
#endif

enum { FS_HIDE = 1, FS_EXTRA, FS_CONTENT, FS_FLIP, FS_FAT2_LAST, FS_DIR, FS_ALIAS83 };
struct fs_ov { uint8_t kind; char rel[96]; char n11[12]; uint32_t len; uint8_t data[64]; };
struct fs_ovs { int n; struct fs_ov o[8]; uint8_t mounted, refused_part; };
#define FS_VOL_SECTORS 70000u
#define FS_DATA_MAX (2u * 1024u * 1024u)   /* bigger files get their cluster chain but no data sectors */
#define FS_DISK_SECTORS (FS_VOL_SECTORS + 4096u)

static void fs_ov_add(struct fs_ovs *v, uint8_t kind, const char *rel, const char *n11) {
 struct fs_ov *o = &v->o[v->n++];
 memset(o, 0, sizeof *o);
 o->kind = kind;
 snprintf(o->rel, sizeof o->rel, "%s", rel);
 if (n11) memcpy(o->n11, n11, 11);
}
static const struct fs_ov *fs_ov_find(const struct fs_ovs *v, const char *rel, uint8_t kind) {
 for (int i = 0; v && i < v->n; i++) if (v->o[i].kind == kind && !strcmp(v->o[i].rel, rel)) return &v->o[i];
 return 0;
}
/* The 8.3 name of `name` in folder state (used aliases); *lfn 1 when a long name is needed. */
static char fs_up(char c) { return c >= 'a' && c <= 'z' ? (char)(c - 32) : c; }
static int fs_taken(char used[][12], int nused, const char *n11) {
 for (int u = 0; u < nused; u++) if (!memcmp(used[u], n11, 11)) return 1;
 return 0;
}
static void fs_short(const char *name, char n11[12], char used[][12], int *nused, int *lfn) {
 const char *dot = strrchr(name, '.');
 size_t stem = dot && dot != name ? (size_t)(dot - name) : strlen(name), ext = dot && dot != name ? strlen(dot + 1) : 0;
 int fits = stem >= 1 && stem <= 8 && ext <= 3 && (!dot || strchr(name, '.') == dot), lower = 0, nb = 0, nx = 0;
 for (const char *c = name; *c; c++) {
  if (*c >= 'a' && *c <= 'z') lower = 1;
  else if (!((*c >= 'A' && *c <= 'Z') || (*c >= '0' && *c <= '9') || *c == '_' || *c == '-' || *c == '.')) fits = 0;
 }
 memset(n11, ' ', 11); n11[11] = 0;
 for (size_t i = 0; dot && dot != name && i < ext && nx < 3; i++) n11[8 + nx++] = fs_up(dot[1 + i]);
 if (fits) {                                                  /* the name itself, upper-cased */
  for (size_t i = 0; i < stem; i++) n11[i] = fs_up(name[i]);
  *lfn = lower;
  if (!fs_taken(used, *nused, n11)) { memcpy(used[(*nused)++], n11, 12); return; }
  memset(n11, ' ', 8);
 }
 for (size_t i = 0; i < stem && nb < 6; i++) if (name[i] != '.' && name[i] != ' ') n11[nb++] = fs_up(name[i]);
 *lfn = 1;
 for (int k = 1; k < 10; k++) {                               /* NAME~N.EXT, the first one free */
  n11[nb] = '~'; n11[nb + 1] = (char)('0' + k);
  if (!fs_taken(used, *nused, n11)) break;
 }
 memcpy(used[(*nused)++], n11, 12);
}
static int fs_namecmp(const struct dirent **a, const struct dirent **b) { /* Allocate by inode so a rename keeps its clusters. */
 return ((*a)->d_ino > (*b)->d_ino) - ((*a)->d_ino < (*b)->d_ino); }
/* One synthetic pair of hard links represents two names for a common start. */
struct fs_pair { uint64_t ino; uint32_t first; };
static void fs_dir(struct fs_pair *pair, struct fat *f, uint32_t dcl, const char *path, const char *rel, const struct fs_ovs *ov, int depth) {
 /* rel: at most 200 bytes (the tool's paths are shorter) */
 struct dirent **names = 0;
 char used[64][12];
 int nused = 0, n = scandir(path, &names, 0, fs_namecmp);
 for (int i = 0; i < n; i++) {
  const char *nm = names[i]->d_name;
  char p[600], r[300], n11[12];
  struct stat st;
  int lfn;
  const struct fs_ov *o;
  if (!strcmp(nm, ".") || !strcmp(nm, "..")) { free(names[i]); continue; }
  snprintf(p, sizeof p, "%s/%s", path, nm);
  snprintf(r, sizeof r, "%s%s", rel, nm);
  if (fs_ov_find(ov, r, FS_HIDE) || nused >= 60 || lstat(p, &st)) { free(names[i]); continue; }
  fs_short(nm, n11, used, &nused, &lfn);
  if ((o = fs_ov_find(ov, r, FS_ALIAS83))) { memcpy(n11, o->n11, 11); lfn = 0; }
  if (S_ISDIR(st.st_mode) || fs_ov_find(ov, r, FS_DIR)) {
   uint32_t c = fat_mkdir(f, dcl, n11, lfn ? nm : 0);
   if (S_ISDIR(st.st_mode) && depth < 3) { char rr[320]; snprintf(rr, sizeof rr, "%s/", r); fs_dir(pair, f, c, p, rr, ov, depth + 1); }
  } else if (S_ISREG(st.st_mode)) {
   uint8_t *data = malloc((size_t)st.st_size + sizeof ((struct fs_ov *)0)->data + 1);
   uint32_t len = (uint32_t)st.st_size;
   if (st.st_nlink>1 && len) {
    if (pair->ino==st.st_ino) {
     fat_entry(f,dcl,n11,lfn?nm:0,0x20,pair->first,len);
     free(data); free(names[i]); continue;
    }
    pair->ino=st.st_ino; pair->first=f->next;
   }
   int fd = open(p, O_RDONLY);
   if (fd < 0 || read(fd, data, len) != (ssize_t)len) len = 0;
   if (fd >= 0) close(fd);
   if ((o = fs_ov_find(ov, r, FS_CONTENT))) { len = o->len; memcpy(data, o->data, len); }
   if (fs_ov_find(ov, r, FS_FLIP) && len) data[0] ^= 0x20;
   if (len > FS_DATA_MAX) {                                     /* a big file: its chain, no data (never read raw) */
    uint32_t csize = f->spc * 512u, prev = 0, head = 0;
    for (uint32_t off = 0; off < len; off += csize) { uint32_t cl = fat_alloc(f); if (prev) fat_set(f, prev, cl); else head = cl; prev = cl; }
    fat_entry(f, dcl, n11, lfn ? nm : 0, 0x20, head, len);
   } else fat_file(f, dcl, n11, lfn ? nm : 0, data, len, 0);
   if (fs_ov_find(ov, r, FS_FAT2_LAST) && len) fat_set2(f, f->next - 1, 0x0FFFFFF8u);
   free(data);
  }
  free(names[i]);
 }
 free(names);
 for (int i = 0; ov && i < ov->n; i++) {                       /* raw-only names of this folder */
  const struct fs_ov *o = &ov->o[i];
  size_t k = strlen(rel);
  char n11[12];
  int lfn;
  if (o->kind != FS_EXTRA || strncmp(o->rel, rel, k) || strchr(o->rel + k, '/')) continue;
  fs_short(o->rel + k, n11, used, &nused, &lfn);
  if (o->n11[0]) { memcpy(n11, o->n11, 11); lfn = 0; }
  fat_file(f, dcl, n11, o->len ? (const char *)o->data : lfn ? o->rel + k : 0, (const uint8_t *)"x\n", 2, 0);
 }
}
/* ---- the exFAT world ---------------------------------------------------------------------------- */
/* name as well-formed UTF-8 (a byte outside a well-formed sequence becomes its Latin-1 character) */
static void fs_xname(const char *in, char *out, size_t cap) {
 const uint8_t *p = (const uint8_t *)in;
 size_t n = 0;
 while (*p && n + 5 < cap) {
  unsigned k = *p < 0x80 ? 1 : *p >= 0xC2 && *p <= 0xDF ? 2 : *p >= 0xE0 && *p <= 0xEF ? 3 : *p >= 0xF0 && *p <= 0xF4 ? 4 : 0, ok = k > 0;
  for (unsigned i = 1; ok && i < k; i++) ok = (p[i] & 0xC0) == 0x80;
  if (ok) { memcpy(out + n, p, k); n += k; p += k; }
  else { out[n++] = (char)(0xC0 | (*p >> 6)); out[n++] = (char)(0x80 | (*p & 0x3F)); p++; }
 }
 out[n] = 0;
}
static unsigned fs_xslots(const char *u8) {               /* a File set's entries for this (well-formed) name */
 unsigned u = 0;
 for (const uint8_t *p = (const uint8_t *)u8; *p; p++) if ((*p & 0xC0) != 0x80) u += *p >= 0xF0 ? 2u : 1u;
 return 2u + (u + 14u) / 15u;
}
static uint32_t fs_xget32(const uint8_t *p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }
static int fs_skip(const char *nm) { return !strcmp(nm, ".") || !strcmp(nm, ".."); }
/* the clusters a folder needs for the entries of the tree at path (and the raw-only names of rel) */
static uint32_t fs_xneed(const struct xf *x, const char *path, const char *rel, const struct fs_ovs *ov) {
 struct dirent **names = 0;
 unsigned slots = 1;                                          /* the end mark */
 int n = scandir(path, &names, 0, fs_namecmp);
 char nm[600];
 for (int i = 0; i < n; i++) {
  if (!fs_skip(names[i]->d_name)) { fs_xname(names[i]->d_name, nm, sizeof nm); slots += fs_xslots(nm); }
  free(names[i]);
 }
 free(names);
 for (int i = 0; ov && i < ov->n; i++) {
  size_t k = strlen(rel);
  if (ov->o[i].kind == FS_EXTRA && !strncmp(ov->o[i].rel, rel, k) && !strchr(ov->o[i].rel + k, '/')) slots += 2u + 17u;
 }
 return (uint32_t)(((uint64_t)slots * 32u + xf_csize(x) - 1u) / xf_csize(x));
}
static void fs_xdir(struct xf *x, struct xdir *d, const char *path, const char *rel, const struct fs_ovs *ov, int depth) {
 struct dirent **names = 0;
 int n = scandir(path, &names, 0, fs_namecmp);
 for (int i = 0; i < n; i++) {
  char p[600], r[300], nm[600];
  struct stat st;
  const struct fs_ov *o;
  if (fs_skip(names[i]->d_name)) { free(names[i]); continue; }
  snprintf(p, sizeof p, "%s/%s", path, names[i]->d_name);
  snprintf(r, sizeof r, "%s%s", rel, names[i]->d_name);
  fs_xname(names[i]->d_name, nm, sizeof nm);
  if (fs_ov_find(ov, r, FS_HIDE) || lstat(p, &st)) { free(names[i]); continue; }
  if (S_ISDIR(st.st_mode) && depth < 3) {
   char rr[320];
   struct xdir c;
   snprintf(rr, sizeof rr, "%s/", r);
   c = xf_mkdir(x, d, nm, fs_xneed(x, p, rr, ov), 1);
   fs_xdir(x, &c, p, rr, ov, depth + 1);
  } else if (S_ISDIR(st.st_mode) || fs_ov_find(ov, r, FS_DIR)) {
   xf_mkdir(x, d, nm, 1, 1);
  } else if (S_ISREG(st.st_mode)) {
   uint64_t len = (uint64_t)st.st_size;
   uint8_t *data = malloc((len > FS_DATA_MAX ? 0 : (size_t)len) + sizeof ((struct fs_ov *)0)->data + 1);
   int fd = len > FS_DATA_MAX ? -1 : open(p, O_RDONLY);
   unsigned k;
   if (len <= FS_DATA_MAX && (fd < 0 || read(fd, data, (size_t)len) != (ssize_t)len)) len = 0;
   if (fd >= 0) close(fd);
   if ((o = fs_ov_find(ov, r, FS_CONTENT))) { len = o->len; memcpy(data, o->data, o->len); }
   if (fs_ov_find(ov, r, FS_FLIP) && len) data[0] ^= 0x20;
   if (len > FS_DATA_MAX) k = xf_file(x, d, nm, 0, len, XF_CONTIG);       /* its range, no data (never read raw) */
   else k = xf_file(x, d, nm, data, len, XF_CHAIN);
   if (fs_ov_find(ov, r, FS_FAT2_LAST) && len && len <= FS_DATA_MAX) {   /* the chain's last link: not an end */
    uint32_t c = fs_xget32(xf_slot(x, d, k + 1u) + 20);
    while (xf_fat(x, c) != XF_EOC) c = xf_fat(x, c);
    xf_set_fat(x, c, 0xFFFFFFF8u);
   }
   free(data);
  }
  free(names[i]);
 }
 free(names);
 for (int i = 0; ov && i < ov->n; i++) {                       /* raw-only names of this folder */
  const struct fs_ov *o = &ov->o[i];
  size_t k = strlen(rel);
  char nm[600];
  if (o->kind != FS_EXTRA || strncmp(o->rel, rel, k) || strchr(o->rel + k, '/')) continue;
  fs_xname(o->len ? (const char *)o->data : o->rel + k, nm, sizeof nm);
  xf_file(x, d, nm, (const uint8_t *)"x\n", 2, XF_CHAIN);
 }
}
/* The image of the tree at mnt, in memory (m) and, with path, saved there. */
static void fs_build(struct img *m, const char *mnt, const struct fs_ovs *ov) {
 img_init(m, FS_DISK_SECTORS);
 if (FS_EXFAT) {
  struct xf x;
  struct xdir root;
  img_mbr(m, 0, 0x07, 2048, FS_VOL_SECTORS);
  root = xf_mkfs(&x, m, 2048, FS_VOL_SECTORS, 3);
  fs_xdir(&x, &root, mnt, "", ov, 1);
  if (ov && ov->mounted) {                                     /* a mount's marks: VolumeDirty, PercentInUse */
   uint8_t *bs = img_sec(m, 2048);
   bs[106] |= 2u;
   bs[112] = (uint8_t)((uint64_t)(x.next - 2u) * 100u / x.clusters);
  }
 } else {
  struct fat f;
  img_mbr(m, 0, 0x0C, 2048, FS_VOL_SECTORS);
  fat_mkfs(&f, m, 2048, FS_VOL_SECTORS, 1, "HELPER     ");
  struct fs_pair pair={0};
  fs_dir(&pair, &f, f.root, mnt, "", ov, 1);
 }
 if (ov && ov->refused_part) {                                 /* exFAT, boot checksum word 40 wrong */
  struct xf y;
  img_mbr(m, 1, 0x07, 2048 + FS_VOL_SECTORS, 2048);
  xf_mkfs(&y, m, 2048 + FS_VOL_SECTORS, 2048, 0);
  img_sec(m, 2048 + FS_VOL_SECTORS + 11)[160] ^= 1;
 }
}
static int fs_sync(const char *mnt, const char *img_path, const struct fs_ovs *ov) {
 struct img m;
 int rc;
 fs_build(&m, mnt, ov);
 rc = img_save(&m, img_path);
 img_free(&m);
 return rc;
}
#endif
