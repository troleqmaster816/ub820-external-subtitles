/* platform/store/volume.c, the exFAT implementation and the one acceptance path, against images from
 * exfat_image.h. The cases cover XV1 the locator (B0, M9,
 * R15, R16, a 5-entry GPT), XV2 probe (F1-F4, F7, M8, every geometry rule alone), XV3 confirm (F5, F6, the
 * sector-0 copy kept, non-zero extended boot sectors), XV4 digest, XV5 the bitmap at open (B1-B5, M1,
 * a bitmap above 2 TiB), XV6 entry sets (E1-E4, E8, E9, R1-R6, unlabelled volumes, a GUID entry), XV7
 * structure and reads (E5, E10, R7-R11, R13, empty files), XV8 allocation in reads and scans (R12), XV9
 * one object per name (E6, E7, U1, U2), XV10 walks (R14), XV12 locate <=> open on every single-volume
 * image, XE2 ub_vol_open_pinned, XE3 two scratches, XE6 ub_vol_check_digest, XE7 every entry point on a
 * volume whose pinned open failed.
 * XV12's one documented difference: a volume larger than its partition but inside the disk is refused by
 * the locator (its partition is the extent) and opens pinned (the rest of the disk is the extent).
 * --save DIR writes the images fsck.exfat must call clean (job exfat_image_fsck). */
#include "tests/platform/store/exfat_image.h"
#include <assert.h>

static uint32_t get32(const uint8_t *p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }
static int failures, xv12_runs;
#define CHECK(c) do { if (!(c)) { printf("FAIL store_exfat_test:%d: %s\n", __LINE__, #c); failures++; } } while (0)
#define XSEC 131072u                 /* 64 MiB volumes */
static const char *save_dir;
static uint8_t pat[1u << 20], out[1u << 20];
static struct ub_vol_scratch S, S2;
static const struct ub_vol_fs *EX;   /* the exFAT implementation (the test table's second entry) */

static struct ub_vol_found locate(struct img *m) {
 struct ub_vol_dev d = img_dev(m);
 struct ub_vol_found f;
 CHECK(ub_vol_locate(&d, &f, &S) == 0);
 return f;
}
static struct ub_ufs_media pin_of(uint8_t fs, uint32_t lba, uint32_t digest) {
 struct ub_ufs_media p;
 memset(&p, 0, sizeof p);
 p.version = 3; p.flags = UB_UFS_ID_VOLUME; p.fs = fs; p.vol_lba = lba; p.vbr_digest = digest;
 return p;
}
/* The digest as the ABI defines it, computed here independently: FAT32 all 512 bytes, exFAT 106, 107,
 * 112 as zero; 0 stored as 1. */
static uint32_t digest_of(const uint8_t *bs, int exfat) {
 uint32_t h = 2166136261u;
 for (unsigned i = 0; i < 512; i++) h = (h ^ (exfat && (i == 106 || i == 107 || i == 112) ? 0u : bs[i])) * 16777619u;
 return h ? h : 1;
}
static int is_exfat_bs(const uint8_t *bs) { return !memcmp(bs + 3, "EXFAT   ", 8); }
/* XV12: on a single-volume image, the locator accepts the volume at lba iff ub_vol_open_pinned with that
 * volume's own identity opens it (one acceptance path). */
static void both(struct img *m, uint64_t lba) {
 struct ub_vol_found r = locate(m);
 struct ub_vol_dev d = img_dev(m);
 struct ub_vol v;
 const uint8_t *bs = img_get(m, lba);
 struct ub_ufs_media p;
 int open_ok;
 if (!bs) { CHECK(bs); return; }
 p = pin_of(is_exfat_bs(bs) ? UB_UFS_FS_EXFAT : UB_UFS_FS_FAT32, (uint32_t)lba, digest_of(bs, is_exfat_bs(bs)));
 open_ok = ub_vol_open_pinned(&v, &d, &p, &S) == 0;
 if (open_ok != (r.fs != UB_UFS_FS_NONE && r.lba == lba)) {
  printf("FAIL store_exfat_test: XV12 locate %d (fs %u incomplete %u) vs open %d (err %u) at lba %llu\n", r.fs != UB_UFS_FS_NONE,
         r.fs, r.incomplete, open_ok, v.err, (unsigned long long)lba);
  failures++;
 }
 if (!open_ok) CHECK(v.err == UB_VOL_E_STRUCT || v.err == UB_VOL_E_CAP);
 xv12_runs++;
}
static int vopen(struct ub_vol *v, struct img *m, struct ub_vol_dev *d, uint64_t lba) {
 const uint8_t *bs = img_get(m, lba);
 struct ub_ufs_media p = pin_of(UB_UFS_FS_EXFAT, (uint32_t)lba, bs ? digest_of(bs, 1) : 0);
 *d = img_dev(m);
 return ub_vol_open_pinned(v, d, &p, &S);
}
/* --save: the volume at lba (its VolumeLength) as a file of its own, for fsck.exfat */
static void save(struct img *m, uint64_t lba, const char *name) {
 char p[512];
 const uint8_t *bs = img_get(m, lba);
 uint64_t n = bs ? (uint64_t)get32(bs + 72) | ((uint64_t)get32(bs + 76) << 32) : 0;
 int fd, bad = 0;
 if (!save_dir) return;
 snprintf(p, sizeof p, "%s/%s.img", save_dir, name);
 fd = open(p, O_WRONLY | O_CREAT | O_TRUNC, 0600);
 if (fd < 0 || !n || ftruncate(fd, (off_t)(n * 512u))) bad = 1;
 for (unsigned i = 0; !bad && i < m->n; i++)
  if (m->s[i].lba >= lba && m->s[i].lba - lba < n && pwrite(fd, m->s[i].d, 512, (off_t)((m->s[i].lba - lba) * 512u)) != 512) bad = 1;
 if (fd >= 0 && close(fd)) bad = 1;
 if (bad) { printf("FAIL store_exfat_test: cannot save %s\n", p); failures++; }
}
/* B0: an MBR partition at 2048 (type 0x07), 4 KiB clusters, plain.cfg (300 B) in the root. */
static struct xdir b0(struct img *m, struct xf *x) {
 struct xdir root;
 img_init(m, XSEC + 4096);
 img_mbr(m, 0, 0x07, 2048, XSEC);
 root = xf_mkfs(x, m, 2048, XSEC, 3);
 xf_file(x, &root, "plain.cfg", pat, 300, XF_CHAIN);
 return root;
}
static int read_exact(struct ub_vol *v, const char *path, const uint8_t *want, uint64_t n) {
 struct ub_vol_entry e;
 uint32_t got = 0;
 if (ub_vol_lookup_path(v, path, &e) || e.dir || e.size != n) return 0;
 if (v->fs->read(v, &e, out, sizeof out, &got) || got != n) return 0;
 return !memcmp(out, want, (size_t)n);
}

/* ---- XV1: the locator ------------------------------------------------------------------------------- */
static void gpt5(struct img *m, uint64_t start) {         /* a GPT of 5 entries (640 bytes), entry 0 used */
 uint8_t ents[1024], *h;
 memset(ents, 0, sizeof ents);
 img_mbr(m, 0, 0xEE, 1, 0xFFFFFFFFu);
 for (int k = 0; k < 16; k++) ents[k] = (uint8_t)(0xA0 + k);
 put64(ents + 32, start); put64(ents + 40, start + XSEC - 1);
 for (int k = 0; k < 16; k++) ents[4 * 128 + k] = 0;      /* entry 4 unused; bytes past 640 are not entries */
 memset(ents + 640, 0x5A, 1024 - 640);                    /* junk after the array: outside the CRC */
 memcpy(img_sec(m, 2), ents, 512); memcpy(img_sec(m, 3), ents + 512, 512);
 h = img_sec(m, 1);
 memcpy(h, "EFI PART", 8); put32(h + 8, 0x00010000); put32(h + 12, 92);
 put64(h + 72, 2); put32(h + 80, 5); put32(h + 84, 128); put32(h + 88, ub_vol_crc32(ents, 640, 0));
 put32(h + 16, 0); put32(h + 16, ub_vol_crc32(h, 92, 0));
}
static void xv1_locator(void) {
 struct img m;
 struct xf x;
 struct fat f;
 struct ub_vol_found r;
 b0(&m, &x);                                                                      /* B0, M9: MBR, LBA 2048 */
 r = locate(&m); CHECK(r.fs == UB_UFS_FS_EXFAT && r.lba == 2048 && r.candidates == 1 && !r.incomplete && !r.io_error);
 CHECK(r.vbr_digest == digest_of(img_get(&m, 2048), 1));
 both(&m, 2048); save(&m, 2048, "b0"); img_free(&m);
 img_init(&m, XSEC); xf_mkfs(&x, &m, 0, XSEC, 3);                                 /* partitionless */
 r = locate(&m); CHECK(r.fs == UB_UFS_FS_EXFAT && r.lba == 0); both(&m, 0); img_free(&m);
 for (int slot = 0; slot < 4; slot++) {                                           /* every MBR slot */
  img_init(&m, XSEC + 4096); img_mbr(&m, slot, 0x07, 2048, XSEC); xf_mkfs(&x, &m, 2048, XSEC, 3);
  r = locate(&m); CHECK(r.fs == UB_UFS_FS_EXFAT && r.lba == 2048); img_free(&m);
 }
 img_init(&m, XSEC + 8192); img_mbr(&m, 1, 0x0F, 1000, XSEC + 4000);              /* EBR: a logical drive */
 img_ebr(&m, 1000, 0x07, 63, XSEC, 0); xf_mkfs(&x, &m, 1063, XSEC, 3);
 r = locate(&m); CHECK(r.fs == UB_UFS_FS_EXFAT && r.lba == 1063); both(&m, 1063); img_free(&m);
 img_init(&m, XSEC + 8192); gpt5(&m, 4096); xf_mkfs(&x, &m, 4096, XSEC, 3);       /* GPT, 5 entries */
 r = locate(&m); CHECK(r.fs == UB_UFS_FS_EXFAT && r.lba == 4096 && !r.incomplete); both(&m, 4096); img_free(&m);
 /* exFAT and FAT32 side by side: two candidates, none */
 img_init(&m, XSEC + 80000); img_mbr(&m, 0, 0x07, 2048, XSEC); img_mbr(&m, 1, 0x0C, 2048 + XSEC, 70000);
 xf_mkfs(&x, &m, 2048, XSEC, 3); fat_mkfs(&f, &m, 2048 + XSEC, 70000, 1, "B          ");
 r = locate(&m); CHECK(r.fs == UB_UFS_FS_NONE && r.candidates == 2 && !r.incomplete); img_free(&m);
 /* an exFAT stock mounts but we refuse (F5: checksum word 40) beside a good FAT32, both orders: incomplete */
 for (int order = 0; order < 2; order++) {
  uint32_t xl = order ? 2048 + 70000 : 2048, fl = order ? 2048 : 2048 + XSEC;
  img_init(&m, XSEC + 80000); img_mbr(&m, 0, order ? 0x0C : 0x07, 2048, order ? 70000 : XSEC);
  img_mbr(&m, 1, order ? 0x07 : 0x0C, order ? 2048 + 70000 : 2048 + XSEC, order ? XSEC : 70000);
  xf_mkfs(&x, &m, xl, XSEC, 3); fat_mkfs(&f, &m, fl, 70000, 1, "B          ");
  img_sec(&m, xl + 11)[160] ^= 1;
  r = locate(&m); CHECK(r.fs == UB_UFS_FS_NONE && r.incomplete && r.candidates == 1); img_free(&m);
 }
 /* R16: a volume larger than its partition, or partitionless larger than the disk: incomplete */
 img_init(&m, XSEC + 4096); img_mbr(&m, 0, 0x07, 2048, XSEC - 100); xf_mkfs(&x, &m, 2048, XSEC, 3);
 r = locate(&m); CHECK(r.fs == UB_UFS_FS_NONE && r.incomplete && !r.candidates);
 {                                                                                /* XV12's documented difference */
  struct ub_vol_dev d = img_dev(&m);
  struct ub_vol v;
  struct ub_ufs_media p = pin_of(UB_UFS_FS_EXFAT, 2048, digest_of(img_get(&m, 2048), 1));
  CHECK(ub_vol_open_pinned(&v, &d, &p, &S) == 0);
  xv12_runs++;
 }
 img_free(&m);
 img_init(&m, XSEC - 100); xf_mkfs(&x, &m, 0, XSEC, 3);
 r = locate(&m); CHECK(r.fs == UB_UFS_FS_NONE && r.incomplete && !r.candidates); both(&m, 0); img_free(&m);
 /* a read error inside confirm: the device failed, not the structure */
 b0(&m, &x); m.fail_lba_set = 1; m.fail_lba = 2048 + 5;
 { struct ub_vol_dev d = img_dev(&m); struct ub_vol_found q; CHECK(ub_vol_locate(&d, &q, &S) == -1 && q.io_error && q.fs == UB_UFS_FS_NONE); }
 img_free(&m);
}

/* ---- XV2: probe ------------------------------------------------------------------------------------ */
static int probe_with(const uint8_t *base, unsigned off, const uint8_t *bytes, unsigned n, uint64_t *size) {
 uint8_t bs[512];
 memcpy(bs, base, 512);
 memcpy(bs + off, bytes, n);
 return EX->probe(bs, size);
}
static void xv2_probe(void) {
 struct img m;
 struct xf x;
 uint8_t bs[512], b1[1], b4[4], b8[8];
 uint64_t size = 0;
 uint32_t cc, fl, cho;
 b0(&m, &x);
 memcpy(bs, img_get(&m, 2048), 512);
 cc = x.clusters; fl = x.fat_len; cho = x.heap_off;
 CHECK(EX->probe(bs, &size) == 1 && size == XSEC);
 CHECK(probe_with(bs, 3, (const uint8_t *)"EXFAT  X", 8, &size) == 0);           /* not exFAT */
 CHECK(probe_with(bs, 3, (const uint8_t *)"NTFS    ", 8, &size) == 0);
 b1[0] = 0x02; CHECK(probe_with(bs, 106, b1, 1, &size) == 1);                     /* F1 VolumeDirty: allowed */
 b1[0] = 0x04; CHECK(probe_with(bs, 106, b1, 1, &size) == 2);                     /* F2 MediaFailure */
 b1[0] = 0x01; CHECK(probe_with(bs, 106, b1, 1, &size) == 2);                     /* F3 ActiveFat, one FAT */
 b1[0] = 0x08; CHECK(probe_with(bs, 106, b1, 1, &size) == 1);                     /* bits 3-15 ignored */
 b1[0] = 0x00; CHECK(probe_with(bs, 2, b1, 1, &size) == 2);                       /* F4 JumpBoot EB 76 00: recognised */
 b1[0] = 0xE9; CHECK(probe_with(bs, 0, b1, 1, &size) == 2);
 b1[0] = 0x00; CHECK(probe_with(bs, 511, b1, 1, &size) == 2);                     /* no 55 AA */
 b1[0] = 2; CHECK(probe_with(bs, 110, b1, 1, &size) == 2);                        /* F7 two FATs (TexFAT) */
 b1[0] = 0; CHECK(probe_with(bs, 110, b1, 1, &size) == 2);
 b1[0] = 12; CHECK(probe_with(bs, 108, b1, 1, &size) == 2);                       /* M8 4 KiB sectors */
 b1[0] = 10; CHECK(probe_with(bs, 108, b1, 1, &size) == 2);
 b1[0] = 1; CHECK(probe_with(bs, 40, b1, 1, &size) == 2);                         /* must-be-zero bytes 11-63 */
 CHECK(probe_with(bs, 11, b1, 1, &size) == 2 && probe_with(bs, 63, b1, 1, &size) == 2);
 b1[0] = 2; CHECK(probe_with(bs, 105, b1, 1, &size) == 2);                        /* revision 2.0 */
 b1[0] = 17; CHECK(probe_with(bs, 109, b1, 1, &size) == 2);                       /* a 64 MiB cluster */
 fl = (uint32_t)((((uint64_t)cc + 2u) * 4u + 511u) / 512u);                        /* the shortest FAT for every cluster */
 put32(b4, fl); CHECK(probe_with(bs, 84, b4, 4, &size) == 1);
 put32(b4, fl - 1); CHECK(probe_with(bs, 84, b4, 4, &size) == 2);                 /* one sector short */
 fl = x.fat_len;
 put32(b4, 23); CHECK(probe_with(bs, 80, b4, 4, &size) == 2);                     /* FatOffset below 24 */
 put32(b4, x.fat_off + fl - 1); CHECK(probe_with(bs, 88, b4, 4, &size) == 2);     /* the heap overlapping the FAT */
 put64(b8, (uint64_t)cho + ((uint64_t)cc << 3) - 1); CHECK(probe_with(bs, 72, b8, 8, &size) == 2);   /* the heap past VolumeLength by 1 */
 put64(b8, (uint64_t)cho + ((uint64_t)cc << 3)); CHECK(probe_with(bs, 72, b8, 8, &size) == 1 && size == (uint64_t)cho + ((uint64_t)cc << 3));
 put32(b4, 1); CHECK(probe_with(bs, 96, b4, 4, &size) == 2);                      /* root 1 */
 put32(b4, cc + 2); CHECK(probe_with(bs, 96, b4, 4, &size) == 2);                 /* root ClusterCount + 2 */
 put32(b4, cc + 1); CHECK(probe_with(bs, 96, b4, 4, &size) == 1);                 /* the last cluster is in range */
 put32(b4, 0); CHECK(probe_with(bs, 92, b4, 4, &size) == 2);                      /* no clusters */
 put32(b4, 0xFFFFFFF6u); CHECK(probe_with(bs, 92, b4, 4, &size) == 2);
 {                                                                                 /* ClusterCount << shift past 2^32: no wrap */
  uint8_t w[512];
  memcpy(w, bs, 512);
  w[109] = 16; put32(w + 92, 0x10010u); put32(w + 84, (0x10012u * 4u + 511u) / 512u); put32(w + 88, 32u + (0x10012u * 4u + 511u) / 512u);
  put64(w + 72, 1ull << 21);                                                       /* 1 GiB: far below the heap */
  CHECK(EX->probe(w, &size) == 2);
  put64(w + 72, 32u + (0x10012u * 4u + 511u) / 512u + (0x10010ull << 16));          /* exactly the heap's end */
  CHECK(EX->probe(w, &size) == 1);
 }
 /* the locator: a refused probe is sticky incomplete; an accepted one is a candidate */
 img_sec(&m, 2048)[106] = 0x04; xf_seal(&x);
 { struct ub_vol_found r = locate(&m); CHECK(r.fs == UB_UFS_FS_NONE && r.incomplete && !r.candidates); }
 both(&m, 2048);
 img_sec(&m, 2048)[106] = 0x02; xf_seal(&x);
 { struct ub_vol_found r = locate(&m); CHECK(r.fs == UB_UFS_FS_EXFAT && !r.incomplete); }
 both(&m, 2048);
 img_free(&m);
}

/* ---- XV3: confirm (every word of sector 11; the sector-0 copy is never written) --------------------- */
static void xv3_confirm(void) {
 struct img m;
 struct xf x;
 struct ub_vol_dev d;
 uint8_t sector[512];
 b0(&m, &x);
 d = img_dev(&m);
 CHECK(EX->confirm(&d, 2048, img_get(&m, 2048), sector) == 1);
 img_sec(&m, 2048 + 11)[160] ^= 1;                                               /* F5: word 40 (stock compares 32) */
 CHECK(EX->confirm(&d, 2048, img_get(&m, 2048), sector) == 0);
 { struct ub_vol_found r = locate(&m); CHECK(r.fs == UB_UFS_FS_NONE && r.incomplete); }
 both(&m, 2048);
 img_sec(&m, 2048 + 11)[160] ^= 1;
 img_sec(&m, 2048 + 11)[508] ^= 1;                                               /* the last word */
 CHECK(EX->confirm(&d, 2048, img_get(&m, 2048), sector) == 0);
 img_sec(&m, 2048 + 11)[508] ^= 1;
 img_sec(&m, 2048 + 11)[0] ^= 1;                                                 /* F6: word 0 */
 CHECK(EX->confirm(&d, 2048, img_get(&m, 2048), sector) == 0);
 img_sec(&m, 2048 + 11)[0] ^= 1;
 img_sec(&m, 2048 + 7)[100] ^= 1;                                                /* a covered byte of sector 7 */
 CHECK(EX->confirm(&d, 2048, img_get(&m, 2048), sector) == 0);
 img_sec(&m, 2048 + 7)[100] ^= 1;
 img_sec(&m, 2048)[112] = 0x37; img_sec(&m, 2048)[106] = 0x02;                   /* excluded bytes: no effect */
 CHECK(EX->confirm(&d, 2048, img_get(&m, 2048), sector) == 1);
 /* non-zero extended boot sectors and OEM parameters (Windows boot code, SDXC flash parameters), sealed */
 for (unsigned s = 1; s <= 9; s++) for (unsigned i = 0; i < 510; i++) img_sec(&m, 2048 + s)[i] = (uint8_t)(s * 17 + i);
 xf_seal(&x);
 CHECK(EX->confirm(&d, 2048, img_get(&m, 2048), sector) == 1);
 /* the locator's sector-0 copy is byte-equal to the medium after confirm (the scratch pre-filled) */
 memset(&S, 0xA5, sizeof S);
 { struct ub_vol_found r = locate(&m); CHECK(r.fs == UB_UFS_FS_EXFAT && !memcmp(S.bs, img_get(&m, 2048), 512)); }
 both(&m, 2048);
 m.fail_lba_set = 1; m.fail_lba = 2048 + 11;
 CHECK(EX->confirm(&d, 2048, img_get(&m, 2048), sector) == -1);
 img_free(&m);
}

/* ---- XV4: digest ------------------------------------------------------------------------------------ */
static void xv4_digest(void) {
 struct img m;
 struct xf x;
 struct fat f;
 uint8_t bs[512], c[512];
 uint32_t d0;
 struct ub_vol_found r0, r;
 b0(&m, &x);
 memcpy(bs, img_get(&m, 2048), 512);
 d0 = EX->digest(bs);
 CHECK(d0 == digest_of(bs, 1) || (!d0 && digest_of(bs, 1) == 1));
 for (unsigned i = 0; i < 4; i++) {
  static const unsigned off[4] = {106, 107, 112, 112};
  memcpy(c, bs, 512); c[off[i]] ^= (uint8_t)(0x5A + i);
  CHECK(EX->digest(c) == d0);                                                     /* VolumeFlags, PercentInUse */
 }
 memcpy(c, bs, 512); c[105] ^= 1; CHECK(EX->digest(c) != d0);
 memcpy(c, bs, 512); c[113] ^= 1; CHECK(EX->digest(c) != d0);
 memcpy(c, bs, 512); c[100] ^= 1; CHECK(EX->digest(c) != d0);                    /* the serial */
 r0 = locate(&m);
 img_sec(&m, 2048)[106] = 0x02; img_sec(&m, 2048)[112] = 0x11; xf_seal(&x);      /* F1 + a stock mount's byte 112 */
 r = locate(&m); CHECK(r.fs == UB_UFS_FS_EXFAT && r.vbr_digest == r0.vbr_digest);
 img_free(&m);
 /* FAT32: all 512 bytes, unchanged */
 img_init(&m, 80000); img_mbr(&m, 0, 0x0C, 2048, 70000); fat_mkfs(&f, &m, 2048, 70000, 1, "HELPER     ");
 r = locate(&m);
 CHECK(r.fs == UB_UFS_FS_FAT32 && r.vbr_digest == digest_of(img_get(&m, 2048), 0) && ub_vol_fs_table[0]->digest(img_get(&m, 2048)) == ub_ufs_fnv1a(img_get(&m, 2048), 512));
 img_free(&m);
}

/* ---- XV5: the allocation bitmap at open ------------------------------------------------------------- */
static uint8_t *root_slot(struct xf *x, unsigned type) {   /* the first root entry of this type */
 struct xdir root = {x->root, 1, 0, 1};
 for (unsigned k = 0; k < 64; k++) { uint8_t *e = xf_slot(x, &root, k); if (e[0] == type) return e; }
 return 0;
}
static int open_err(struct img *m, uint64_t lba) {
 struct ub_vol v; struct ub_vol_dev d;
 return vopen(&v, m, &d, lba) ? v.err : 0;
}
static void xv5_bitmap(void) {
 struct img m;
 struct xf x;
 struct xdir root;
 struct ub_vol v;
 struct ub_vol_dev d;
 uint8_t *e;
 /* M1: 512-byte clusters, a bitmap of many clusters, contiguous: accepted, files read */
 img_init(&m, XSEC); root = xf_mkfs(&x, &m, 0, XSEC, 0);
 CHECK(x.bitmap_n > 30);
 xf_file(&x, &root, "plain.cfg", pat, 300, XF_CHAIN);
 xf_file(&x, &root, "big.bin", pat, 70000, XF_CHAIN);
 CHECK(vopen(&v, &m, &d, 0) == 0 && v.bitmap_lba == x.heap_off && read_exact(&v, "big.bin", pat, 70000));
 both(&m, 0); save(&m, 0, "m1-512");
 /* B3: the bitmap's second cluster moved, the chain relinked (fsck-clean before; stock corrupts it) */
 {
  uint32_t c1 = x.bitmap_first + 1, mv = xf_take(&x);
  memcpy(img_sec(&m, xf_clba(&x, mv)), img_sec(&m, xf_clba(&x, c1)), 512);
  xf_set_fat(&x, x.bitmap_first, mv); xf_set_fat(&x, mv, c1 + 1); xf_set_fat(&x, c1, 0);
  xf_bit(&x, mv, 1); xf_bit(&x, c1, 0);
  CHECK(open_err(&m, 0) == UB_VOL_E_STRUCT); both(&m, 0);
  xf_set_fat(&x, c1, XF_EOC); xf_bit(&x, c1, 1);                                  /* c1 reused by a file: every bit set */
  CHECK(open_err(&m, 0) == UB_VOL_E_STRUCT); both(&m, 0);
  memcpy(img_sec(&m, xf_clba(&x, c1)), img_sec(&m, xf_clba(&x, mv)), 512);
  xf_set_fat(&x, x.bitmap_first, c1); xf_set_fat(&x, c1, c1 + 1); xf_set_fat(&x, mv, 0); xf_bit(&x, mv, 0);
  CHECK(open_err(&m, 0) == 0);
 }
 /* the chain's last link: anything but 0xFFFFFFFF; a link one too far */
 { uint32_t last = x.bitmap_first + x.bitmap_n - 1;
   xf_set_fat(&x, last, 0xFFFFFFF8u); CHECK(open_err(&m, 0) == UB_VOL_E_STRUCT);
   xf_set_fat(&x, last, last + 1); CHECK(open_err(&m, 0) == UB_VOL_E_STRUCT);
   xf_set_fat(&x, last, XF_EOC); CHECK(open_err(&m, 0) == 0); }
 img_free(&m);
 /* B1, B2, B4, B5 on B0 */
 b0(&m, &x);
 e = root_slot(&x, 0x81);
 e[1] = 1; CHECK(open_err(&m, 2048) == UB_VOL_E_STRUCT); both(&m, 2048); e[1] = 0;            /* B1: BitmapFlags 1 */
 { uint64_t dl = x.bitmap_dl; put64(e + 24, dl - 1); CHECK(open_err(&m, 2048) == UB_VOL_E_STRUCT); both(&m, 2048); put64(e + 24, dl); }   /* B5 */
 put32(e + 20, 1); CHECK(open_err(&m, 2048) == UB_VOL_E_STRUCT); put32(e + 20, x.clusters + 2); CHECK(open_err(&m, 2048) == UB_VOL_E_STRUCT);
 put32(e + 20, x.bitmap_first);
 xf_bit(&x, x.bitmap_first, 0); CHECK(open_err(&m, 2048) == UB_VOL_E_STRUCT); both(&m, 2048); xf_bit(&x, x.bitmap_first, 1);   /* B4 */
 CHECK(open_err(&m, 2048) == 0);
 {                                                                                 /* B2: a second 0x81 after the label */
  struct xdir r2 = {x.root, 1, 0, 1};
  uint8_t *dup = xf_slot(&x, &r2, xf_free_slot(&x, &r2));
  memcpy(dup, e, 32);
  CHECK(open_err(&m, 2048) == UB_VOL_E_STRUCT); both(&m, 2048);
  dup[0] = 0x01;                                                                   /* deleted: ignored */
  CHECK(open_err(&m, 2048) == 0);
  dup[0] = 0;
 }
 e[0] = 0x01; CHECK(open_err(&m, 2048) == UB_VOL_E_STRUCT); e[0] = 0x81;          /* none in use */
 img_free(&m);
 /* N1: a bitmap above 2 TiB (32 MiB clusters, the bitmap at cluster 70002): its LBA is 64-bit */
 {
  uint64_t sectors = 32u + 560u + (70016ull << 16);
  img_init(&m, sectors);
  root = xf_mkfs_at(&x, &m, 0, sectors, 16, "BIG", 70002);
  xf_file(&x, &root, "plain.cfg", pat, 300, XF_CHAIN);
  CHECK(vopen(&v, &m, &d, 0) == 0 && v.bitmap_lba == (uint64_t)x.heap_off + (70000ull << 16) && v.bitmap_lba > 0xFFFFFFFFull);
  CHECK(read_exact(&v, "plain.cfg", pat, 300));
  both(&m, 0);
  img_free(&m);
 }
}

/* ---- XV6: entry sets -------------------------------------------------------------------------------- */
static int lookup_rc(struct img *m, uint64_t lba, const char *path, uint8_t *err) {
 struct ub_vol v; struct ub_vol_dev d; struct ub_vol_entry e;
 int rc;
 if (vopen(&v, m, &d, lba)) { *err = v.err; return -2; }
 rc = ub_vol_lookup_path(&v, path, &e);
 *err = v.err;
 return rc;
}
static void xv6_sets(void) {
 struct img m;
 struct xf x;
 struct xdir root;
 struct ub_vol v;
 struct ub_vol_dev d;
 uint8_t err, *e;
 char longname[256];
 unsigned k;
 /* E1: a 255-unit ASCII name with 0xE0 and 0xE1 secondaries (SecondaryCount 20, as stock writes them) */
 root = b0(&m, &x);
 for (int i = 0; i < 255; i++) longname[i] = (char)('a' + i % 26);
 longname[255] = 0;
 k = xf_set(&x, &root, longname, 0x20, 1, xf_clusters(&x, 1, XF_CHAIN), 700, 700, 2);
 { uint64_t at = xf_clba(&x, get32(xf_slot(&x, &root, k + 1) + 20));
   memcpy(img_sec(&m, at), pat, 512); memcpy(img_sec(&m, at + 1), pat + 512, 188); }
 CHECK(xf_slot(&x, &root, k)[1] == 20);
 xf_slot(&x, &root, k + 19)[0] = 0xE1; xf_resum(&x, &root, k);
 CHECK(vopen(&v, &m, &d, 2048) == 0 && read_exact(&v, longname, pat, 700) && read_exact(&v, "plain.cfg", pat, 300));
 both(&m, 2048); save(&m, 2048, "e1");
 /* E2: SecondaryCount 255 (253 benign), the set across root clusters (fsck.exfat refuses it: its limit) */
 k = xf_set(&x, &root, "e2.cfg", 0x20, 1, xf_clusters(&x, 1, XF_CHAIN), 10, 10, 253);
 memcpy(img_sec(&m, xf_clba(&x, get32(xf_slot(&x, &root, k + 1) + 20))), pat, 10);
 CHECK(xf_slot(&x, &root, k)[1] == 255);
 CHECK(vopen(&v, &m, &d, 2048) == 0 && read_exact(&v, "e2.cfg", pat, 10) && read_exact(&v, "plain.cfg", pat, 300));
 /* the SetChecksum: one name byte changed without it */
 e = xf_slot(&x, &root, k + 2); e[2] ^= 0x20;                                     /* 'e' -> 'E': same name folded */
 CHECK(lookup_rc(&m, 2048, "plain.cfg", &err) == -1 && err == UB_VOL_E_STRUCT);
 xf_resum(&x, &root, k);
 CHECK(lookup_rc(&m, 2048, "E2.CFG", &err) == 0);
 /* E9: a critical 0xC2 secondary in the tail */
 e = xf_slot(&x, &root, k + 10); e[0] = 0xC2; xf_resum(&x, &root, k);
 CHECK(lookup_rc(&m, 2048, "plain.cfg", &err) == -1 && err == UB_VOL_E_STRUCT);
 e[0] = 0xC1; xf_resum(&x, &root, k);                                             /* a name entry in the tail */
 CHECK(lookup_rc(&m, 2048, "plain.cfg", &err) == -1);
 e[0] = 0xFF; xf_resum(&x, &root, k);                                             /* any benign one */
 CHECK(lookup_rc(&m, 2048, "plain.cfg", &err) == 0);
 /* R5, R6: an end mark or a deleted entry inside the set */
 e[0] = 0x00; CHECK(lookup_rc(&m, 2048, "plain.cfg", &err) == -1 && err == UB_VOL_E_STRUCT);
 e[0] = 0x60; CHECK(lookup_rc(&m, 2048, "plain.cfg", &err) == -1);
 e[0] = 0xE0; xf_resum(&x, &root, k);
 CHECK(lookup_rc(&m, 2048, "plain.cfg", &err) == 0);
 img_free(&m);
 /* R1, R2, E8, R3 and the stream rules, one set each */
 for (int c = 0; c < 8; c++) {
  root = b0(&m, &x);
  k = xf_set(&x, &root, "abcdefghijklmnopq", 0x20, 1, 0, 0, 0, 0);              /* 17 units: 2 name entries */
  switch (c) {
  case 0: xf_slot(&x, &root, k)[1] = 1; break;                                  /* R1 SecondaryCount 1 */
  case 1: xf_slot(&x, &root, k + 1)[3] = 0; break;                              /* R2 NameLength 0 */
  case 2: put16(xf_slot(&x, &root, k + 3) + 2, 0); break;                       /* E8: unit 15 (inside NameLength) 0 */
  case 3: put16(xf_slot(&x, &root, k + 3) + 6, 0x4141); break;                 /* R3: padding junk: legal */
  case 4: xf_slot(&x, &root, k)[1] = 4; xf_slot(&x, &root, k + 4)[0] = 0xC1; break;   /* a third name entry */
  case 5: xf_slot(&x, &root, k + 1)[0] = 0xC1; break;                           /* no stream first */
  case 6: xf_slot(&x, &root, k + 1)[3] = 31; break;                             /* NameLength needing 3 entries, 2 there */
  case 7: break;
  }
  xf_resum(&x, &root, k);
  CHECK(lookup_rc(&m, 2048, "plain.cfg", &err) == (c == 3 || c == 7 ? 0 : -1));
  if (c == 3 || c == 7) CHECK(lookup_rc(&m, 2048, "abcdefghijklmnopq", &err) == 0);
  img_free(&m);
 }
 /* E3: a benign primary counting the next two (or all three) entries of a File set behind it; E4: an orphan
  * 0xC1; an unknown critical primary; a benign set of benign secondaries (accepted) */
 for (int c = 0; c < 5; c++) {
  root = b0(&m, &x);
  e = xf_slot(&x, &root, xf_free_slot(&x, &root));
  e[0] = (uint8_t)(c == 0 || c == 4 ? 0xA0 : c == 1 ? 0xC1 : c == 2 ? 0x84 : 0xA1); e[1] = (uint8_t)(c == 0 ? 2 : c == 4 ? 3 : c == 3 ? 1 : 0);
  if (c == 3) { uint8_t *g = xf_slot(&x, &root, xf_free_slot(&x, &root)); g[0] = 0xE5; }   /* a benign set: accepted */
  xf_file(&x, &root, "hidden.cfg", pat, 10, XF_CHAIN);
  CHECK(lookup_rc(&m, 2048, "plain.cfg", &err) == (c == 3 ? 0 : -1));
  if (c != 3) CHECK(err == UB_VOL_E_STRUCT);
  both(&m, 2048);
  img_free(&m);
 }
 /* unlabelled volumes (no label, a deleted label, CharacterCount 0) and a Volume GUID (0xA0, SecondaryCount 0) */
 for (int c = 0; c < 4; c++) {
  img_init(&m, XSEC);
  root = xf_mkfs_at(&x, &m, 0, XSEC, 3, c == 0 ? (const char *)0 : "HELPER", 0);
  e = root_slot(&x, 0x83);
  if (c == 1) e[0] = 0x03;
  if (c == 2) { e[1] = 0; memset(e + 2, 0, 22); }
  if (c == 3) { e = xf_slot(&x, &root, xf_free_slot(&x, &root)); e[0] = 0xA0; for (int i = 6; i < 22; i++) e[i] = (uint8_t)i; put16(e + 2, 0x1234); }
  xf_file(&x, &root, "plain.cfg", pat, 300, XF_CHAIN);
  CHECK(lookup_rc(&m, 0, "plain.cfg", &err) == 0);
  if (c == 0) save(&m, 0, "unlabelled");
  img_free(&m);
 }
 /* R4: sets across a sector boundary and across two non-adjacent root clusters (and a 2-cluster root) */
 root = b0(&m, &x);
 while (xf_free_slot(&x, &root) % 16u != 15u) xf_file(&x, &root, "pad.txt", 0, 0, XF_CHAIN), xf_slot(&x, &root, xf_free_slot(&x, &root) - 3)[0] = 0x05,
                                                     xf_slot(&x, &root, xf_free_slot(&x, &root) - 2)[0] = 0x40, xf_slot(&x, &root, xf_free_slot(&x, &root) - 1)[0] = 0x41;
 k = xf_file(&x, &root, "across.cfg", pat, 50, XF_CHAIN);
 CHECK(k % 16u == 15u);
 xf_file(&x, &root, "between.bin", pat, 5000, XF_CHAIN);                          /* clusters between the root's */
 while (xf_free_slot(&x, &root) < 127u) { unsigned j = xf_free_slot(&x, &root); uint8_t *g = xf_slot(&x, &root, j); g[0] = 0x05; }
 k = xf_file(&x, &root, "span.cfg", pat, 60, XF_CHAIN);                           /* slots 127..129: root clusters 1 and 2 */
 CHECK(k == 127 && root.n == 2 && xf_fat(&x, x.root) != x.root + 1);
 CHECK(vopen(&v, &m, &d, 2048) == 0 && read_exact(&v, "across.cfg", pat, 50) && read_exact(&v, "span.cfg", pat, 60));
 both(&m, 2048); save(&m, 2048, "r4-span");
 img_free(&m);
}

/* ---- XV7: structure and reads ----------------------------------------------------------------------- */
struct counted { struct img *m; uint64_t lo, hi; unsigned in_range, reads; };   /* reads of sectors in [lo, hi) */
static int counted_read(void *ctx, uint64_t lba, uint32_t count, uint8_t *buf) {
 struct counted *c = ctx;
 c->reads++;
 for (uint32_t k = 0; k < count; k++) if (lba + k >= c->lo && lba + k < c->hi) c->in_range++;
 return img_read(c->m, lba, count, buf);
}
static void xv7_structure(void) {
 struct img m;
 struct xf x;
 struct xdir root, sub;
 struct ub_vol v;
 struct ub_vol_dev d;
 struct ub_vol_entry e;
 uint32_t got;
 uint8_t err;
 unsigned k, k3;
 /* E5: a preallocated file (VDL < DL) does not disable its folder; its content read is refused */
 root = b0(&m, &x);
 k = xf_file(&x, &root, "prealloc.bin", pat, 8192, XF_CHAIN);
 put64(xf_slot(&x, &root, k + 1) + 8, 1000); xf_resum(&x, &root, k);
 CHECK(vopen(&v, &m, &d, 2048) == 0 && read_exact(&v, "plain.cfg", pat, 300));
 CHECK(ub_vol_lookup_path(&v, "prealloc.bin", &e) == 0 && e.size == 8192 && !e.vdl_ok);
 CHECK(v.fs->read(&v, &e, out, sizeof out, &got) == -1 && v.err == UB_VOL_E_STRUCT);
 /* R8: VDL > DL; R9: DL 0 with a first cluster */
 put64(xf_slot(&x, &root, k + 1) + 8, 8193); xf_resum(&x, &root, k);
 CHECK(lookup_rc(&m, 2048, "plain.cfg", &err) == -1 && err == UB_VOL_E_STRUCT);
 put64(xf_slot(&x, &root, k + 1) + 8, 0); put64(xf_slot(&x, &root, k + 1) + 24, 0); xf_resum(&x, &root, k);
 CHECK(lookup_rc(&m, 2048, "plain.cfg", &err) == -1 && err == UB_VOL_E_STRUCT);
 put32(xf_slot(&x, &root, k + 1) + 20, 0); xf_resum(&x, &root, k);                /* now an empty file */
 CHECK(lookup_rc(&m, 2048, "prealloc.bin", &err) == 0);
 /* N3: empty files with AllocationPossible and with NoFatChain too (Windows, macOS, Linux) */
 xf_set(&x, &root, "empty1", 0x20, 1, 0, 0, 0, 0);
 k3 = xf_set(&x, &root, "empty3", 0x20, 3, 0, 0, 0, 0);
 CHECK(vopen(&v, &m, &d, 2048) == 0);
 CHECK(ub_vol_lookup_path(&v, "empty1", &e) == 0 && !e.size && v.fs->read(&v, &e, out, 10, &got) == 0 && got == 0);
 CHECK(ub_vol_lookup_path(&v, "empty3", &e) == 0 && !e.size && v.fs->read(&v, &e, out, 10, &got) == 0 && got == 0);
 k = xf_set(&x, &root, "noalloc", 0x20, 0, 0, 0, 0, 0);                          /* AllocationPossible clear, nothing: fine */
 CHECK(lookup_rc(&m, 2048, "noalloc", &err) == 0);
 put32(xf_slot(&x, &root, k + 1) + 20, 9); put64(xf_slot(&x, &root, k + 1) + 24, 10); put64(xf_slot(&x, &root, k + 1) + 8, 10); xf_resum(&x, &root, k);
 CHECK(lookup_rc(&m, 2048, "plain.cfg", &err) == -1);                            /* clear, yet allocated */
 xf_slot(&x, &root, k)[0] = 0x05; xf_slot(&x, &root, k + 1)[0] = 0x40; xf_slot(&x, &root, k + 2)[0] = 0x41;
 /* E10: a NoFatChain file read without any FAT read */
 xf_file(&x, &root, "contig.bin", pat, 10000, XF_CONTIG);
 {
  struct counted c = {&m, 2048 + x.fat_off, 2048 + x.fat_off + x.fat_len, 0, 0};
  struct ub_vol_dev cd = {counted_read, &c, m.sectors};
  const uint8_t *bs = img_get(&m, 2048);
  struct ub_ufs_media p = pin_of(UB_UFS_FS_EXFAT, 2048, digest_of(bs, 1));
  CHECK(ub_vol_open_pinned(&v, &cd, &p, &S) == 0 && ub_vol_lookup_path(&v, "contig.bin", &e) == 0 && e.contig);
  c.in_range = 0;
  CHECK(v.fs->read(&v, &e, out, sizeof out, &got) == 0 && got == 10000 && !memcmp(out, pat, 10000) && c.in_range == 0);
  /* R10: a NoFatChain range one cluster past the heap: refused before any data sector */
  c.lo = 2048 + x.heap_off; c.hi = m.sectors; c.in_range = 0;
  e.first = x.clusters + 2u - 2u; e.size = 3u * xf_csize(&x);                    /* clusters CC .. CC+2: one past */
  CHECK(v.fs->read(&v, &e, out, sizeof out, &got) == -1 && v.err == UB_VOL_E_STRUCT && c.in_range == 0);
  e.size = 2u * xf_csize(&x);                                                      /* CC .. CC+1: inside */
 }
 k = xf_file(&x, &root, "past.bin", pat, 100, XF_CONTIG);
 put32(xf_slot(&x, &root, k + 1) + 20, x.clusters); put64(xf_slot(&x, &root, k + 1) + 24, 3u * xf_csize(&x));
 put64(xf_slot(&x, &root, k + 1) + 8, 3u * xf_csize(&x)); xf_resum(&x, &root, k);
 CHECK(lookup_rc(&m, 2048, "plain.cfg", &err) == -1 && err == UB_VOL_E_STRUCT);   /* the scan's rule */
 put64(xf_slot(&x, &root, k + 1) + 24, 0xFFFFFFFFFFFFFF00ull); put64(xf_slot(&x, &root, k + 1) + 8, 0xFFFFFFFFFFFFFF00ull);
 put32(xf_slot(&x, &root, k + 1) + 20, 2); xf_resum(&x, &root, k);              /* a DataLength near 2^64: no wrap */
 CHECK(lookup_rc(&m, 2048, "plain.cfg", &err) == -1 && err == UB_VOL_E_STRUCT);
 xf_slot(&x, &root, k)[0] = 0x05; xf_slot(&x, &root, k + 1)[0] = 0x40; xf_slot(&x, &root, k + 2)[0] = 0x41;
 /* R11: chains one short, one long, a free link, a bad link */
 k = xf_file(&x, &root, "chain.bin", pat, 3 * 4096, XF_CHAIN);
 {
  uint32_t c0 = get32(xf_slot(&x, &root, k + 1) + 20), c2 = xf_fat(&x, xf_fat(&x, c0));
  static const uint32_t links[4] = {XF_EOC, 0, 0xFFFFFFF7u, 0xFFFFFFF8u};
  CHECK(vopen(&v, &m, &d, 2048) == 0 && read_exact(&v, "chain.bin", pat, 3 * 4096));
  for (int i = 0; i < 4; i++) {                                                    /* the 2nd cluster's link */
   uint32_t c1 = xf_fat(&x, c0);
   xf_set_fat(&x, c1, links[i]);
   CHECK(!read_exact(&v, "chain.bin", pat, 3 * 4096) && v.err == UB_VOL_E_STRUCT);
   xf_set_fat(&x, c1, c2);
  }
  { uint32_t extra = xf_alloc(&x); xf_set_fat(&x, c2, extra);                     /* one long */
    CHECK(!read_exact(&v, "chain.bin", pat, 3 * 4096) && v.err == UB_VOL_E_STRUCT);
    CHECK(ub_vol_lookup_path(&v, "chain.bin", &e) == 0 && v.fs->read(&v, &e, out, 8193, &got) == -1);   /* a prefix into the last */
    CHECK(v.fs->read(&v, &e, out, 8192, &got) == 0 && got == 8192);                                       /* two clusters only */
    xf_set_fat(&x, c2, XF_EOC); }
  CHECK(read_exact(&v, "chain.bin", pat, 3 * 4096));
 }
 /* R7: folders. A subfolder of DataLength 0, or not a cluster multiple, or VDL < DL: refused; a NoFatChain
  * subfolder of exactly its length, also of 2 clusters, is read; the root has no length */
 sub = xf_mkdir(&x, &root, "nofat", 2, 1);
 xf_file(&x, &sub, "early.cfg", pat, 33, XF_CHAIN);                               /* a match in its 1st cluster */
 for (int i = 0; i < 200; i++) { uint8_t *g = xf_slot(&x, &sub, xf_free_slot(&x, &sub)); g[0] = 0x05; }   /* deleted entries: into its 2nd cluster */
 xf_file(&x, &sub, "deep.cfg", pat, 77, XF_CHAIN);
 CHECK(vopen(&v, &m, &d, 2048) == 0 && read_exact(&v, "nofat/deep.cfg", pat, 77) && read_exact(&v, "nofat/early.cfg", pat, 33));
 xf_slot(&x, &root, k3)[0] = 0x05; xf_slot(&x, &root, k3 + 1)[0] = 0x40; xf_slot(&x, &root, k3 + 2)[0] = 0x41;
 save(&m, 2048, "r7-folders");                                                    /* fsck.exfat refuses empty3 (NoFatChain on DL 0) */
 xf_slot(&x, &root, k3)[0] = 0x85; xf_slot(&x, &root, k3 + 1)[0] = 0xC0; xf_slot(&x, &root, k3 + 2)[0] = 0xC1;
 both(&m, 2048);
 for (int c = 0; c < 3; c++) {
  struct xdir bad = xf_mkdir(&x, &root, "badlen", 1, 0);
  unsigned bk = xf_free_slot(&x, &root) - 3;
  uint8_t *st = xf_slot(&x, &root, bk + 1);
  (void)bad;
  if (c == 0) { put64(st + 24, 0); put64(st + 8, 0); put32(st + 20, 0); }
  if (c == 1) { put64(st + 24, 4096 + 512); put64(st + 8, 4096 + 512); }
  if (c == 2) put64(st + 8, 2048);
  xf_resum(&x, &root, bk);
  CHECK(lookup_rc(&m, 2048, "plain.cfg", &err) == -1 && err == UB_VOL_E_STRUCT);
  xf_slot(&x, &root, bk)[0] = 0x05; xf_slot(&x, &root, bk + 1)[0] = 0x40; xf_slot(&x, &root, bk + 2)[0] = 0x41;
 }
 /* a chained subfolder whose chain is longer than its length */
 {
  struct xdir ch = xf_mkdir(&x, &root, "chained", 1, 0);
  uint32_t extra = xf_alloc(&x);
  xf_file(&x, &ch, "in.cfg", pat, 5, XF_CHAIN);
  CHECK(lookup_rc(&m, 2048, "chained/in.cfg", &err) == 0);
  xf_set_fat(&x, ch.first, extra);
  CHECK(lookup_rc(&m, 2048, "chained/in.cfg", &err) == -1 && err == UB_VOL_E_STRUCT);
  xf_set_fat(&x, ch.first, XF_EOC);
 }
 img_free(&m);
 /* R13: a 5 GiB DataLength (sparse, NoFatChain): a 64-bit size and a 64 KiB prefix */
 {
  uint64_t sectors = 11u << 20;                                                     /* 5.5 GiB at 32 KiB clusters */
  img_init(&m, sectors);
  root = xf_mkfs(&x, &m, 0, sectors, 6);
  k = xf_file(&x, &root, "huge.bin", 0, 5368709120ull, XF_CONTIG);
  { uint32_t f0 = get32(xf_slot(&x, &root, k + 1) + 20);
    for (unsigned s = 0; s < 128; s++) memcpy(img_sec(&m, xf_clba(&x, f0) + s), pat + s * 512, 512); }
  CHECK(vopen(&v, &m, &d, 0) == 0 && ub_vol_lookup_path(&v, "huge.bin", &e) == 0 && e.size == 5368709120ull && e.contig);
  CHECK(v.fs->read(&v, &e, out, 65536, &got) == 0 && got == 65536 && !memcmp(out, pat, 65536));
  img_free(&m);
 }
}

/* ---- XV8: the allocation bit of every consumed cluster (R12) ----------------------------------------- */
struct names { int n; char lfn[16][64]; size_t len[16], sfn_len[16]; uint8_t dir[16]; };
static int note(void *ctx, const char *lfn, size_t lfn_len, const char *sfn, size_t sfn_len, const struct ub_vol_entry *e) {
 struct names *s = ctx;
 (void)sfn;
 if (s->n < 16) { snprintf(s->lfn[s->n], 64, "%.*s", (int)lfn_len, lfn); s->len[s->n] = lfn_len; s->sfn_len[s->n] = sfn_len; s->dir[s->n] = e->dir; }
 s->n++;
 return 0;
}
static void xv8_allocation(void) {
 struct img m;
 struct xf x;
 struct xdir root, sub;
 struct ub_vol v;
 struct ub_vol_dev d;
 struct ub_vol_entry e;
 struct names nm;
 uint32_t got, c;
 unsigned k;
 root = b0(&m, &x);
 sub = xf_mkdir(&x, &root, "sub", 1, 0);
 xf_file(&x, &sub, "in.cfg", pat, 5, XF_CHAIN);
 k = xf_file(&x, &root, "data.bin", pat, 3 * 4096, XF_CHAIN);
 c = get32(xf_slot(&x, &root, k + 1) + 20);
 CHECK(vopen(&v, &m, &d, 2048) == 0 && read_exact(&v, "data.bin", pat, 3 * 4096));
 xf_bit(&x, xf_fat(&x, c), 0);                                                     /* a data cluster */
 CHECK(!read_exact(&v, "data.bin", pat, 3 * 4096) && v.err == UB_VOL_E_STRUCT);
 CHECK(ub_vol_lookup_path(&v, "data.bin", &e) == 0 && v.fs->read(&v, &e, out, 4096, &got) == 0);   /* a prefix before it */
 xf_bit(&x, xf_fat(&x, c), 1);
 xf_bit(&x, sub.first, 0);                                                         /* a subfolder cluster */
 memset(&nm, 0, sizeof nm);
 CHECK(ub_vol_lookup_path(&v, "sub/in.cfg", &e) == -1 && v.err == UB_VOL_E_STRUCT);
 CHECK(ub_vol_walk_path(&v, "sub", note, &nm) == -1 && v.err == UB_VOL_E_STRUCT);
 xf_bit(&x, sub.first, 1);
 xf_bit(&x, x.root, 0);                                                            /* the root's cluster */
 CHECK(ub_vol_lookup_path(&v, "plain.cfg", &e) == -1 && v.err == UB_VOL_E_STRUCT);
 CHECK(ub_vol_walk_path(&v, "", note, &nm) == -1 && v.err == UB_VOL_E_STRUCT);
 xf_bit(&x, x.root, 1);
 k = xf_file(&x, &root, "contig.bin", pat, 3 * 4096, XF_CONTIG);                  /* inside a NoFatChain range */
 c = get32(xf_slot(&x, &root, k + 1) + 20);
 CHECK(vopen(&v, &m, &d, 2048) == 0 && read_exact(&v, "contig.bin", pat, 3 * 4096));
 xf_bit(&x, c + 1, 0);
 CHECK(!read_exact(&v, "contig.bin", pat, 3 * 4096) && v.err == UB_VOL_E_STRUCT);
 xf_bit(&x, c + 1, 1);
 CHECK(read_exact(&v, "contig.bin", pat, 3 * 4096));
 img_free(&m);
}

/* ---- XV9: one object per name ----------------------------------------------------------------------- */
static void xv9_names(void) {
 struct img m;
 struct xf x;
 struct xdir root, a;
 uint8_t err;
 unsigned k;
 root = b0(&m, &x);
 k = xf_file(&x, &root, "badhash.cfg", pat, 10, XF_CHAIN);                         /* E6 */
 put16(xf_slot(&x, &root, k + 1) + 4, 0xD886); xf_resum(&x, &root, k);
 CHECK(lookup_rc(&m, 2048, "badhash.cfg", &err) == -1 && err == UB_VOL_E_STRUCT);
 CHECK(lookup_rc(&m, 2048, "plain.cfg", &err) == 0);
 xf_file(&x, &root, "dup.cfg", pat, 10, XF_CHAIN);                                 /* E7 */
 CHECK(lookup_rc(&m, 2048, "DUP.cfg", &err) == 0);
 xf_file(&x, &root, "DUP.cfg", pat + 1, 10, XF_CHAIN);
 CHECK(lookup_rc(&m, 2048, "dup.cfg", &err) == -1 && err == UB_VOL_E_STRUCT);
 CHECK(lookup_rc(&m, 2048, "Dup.CFG", &err) == -1 && err == UB_VOL_E_STRUCT);
 CHECK(lookup_rc(&m, 2048, "plain.cfg", &err) == 0);                               /* other names unaffected */
 a = xf_mkdir(&x, &root, "sub", 1, 0); xf_file(&x, &a, "x.cfg", pat, 3, XF_CHAIN);   /* a duplicate folder on a path */
 CHECK(lookup_rc(&m, 2048, "sub/x.cfg", &err) == 0);
 a = xf_mkdir(&x, &root, "SUB", 1, 0); xf_file(&x, &a, "x.cfg", pat, 3, XF_CHAIN);
 CHECK(lookup_rc(&m, 2048, "sub/x.cfg", &err) == -1 && err == UB_VOL_E_STRUCT);
 img_free(&m);
 /* U1, U2: the up-case table is not read (its content and checksum do not matter to the reader) */
 root = b0(&m, &x);
 put16(img_sec(&m, xf_clba(&x, x.upcase_first)) + 4, 'a');                         /* U1: 'a' -> 'a' */
 CHECK(lookup_rc(&m, 2048, "PLAIN.CFG", &err) == 0);
 root_slot(&x, 0x82)[4] ^= 1;                                                       /* U2: its checksum wrong */
 CHECK(lookup_rc(&m, 2048, "plain.cfg", &err) == 0);
 img_free(&m);
}

/* ---- XV10: walks ------------------------------------------------------------------------------------ */
static void xv10_walk(void) {
 struct img m;
 struct xf x;
 struct xdir root, sub;
 struct ub_vol v;
 struct ub_vol_dev d;
 struct names nm;
 unsigned k;
 root = b0(&m, &x);
 sub = xf_mkdir(&x, &root, "sub", 1, 0);
 xf_file(&x, &sub, "ub820_menu.cfg", pat, 5, XF_CHAIN);
 k = xf_file(&x, &sub, "gone.cfg", pat, 5, XF_CHAIN);                              /* deleted */
 xf_slot(&x, &sub, k)[0] = 0x05; xf_slot(&x, &sub, k + 1)[0] = 0x40; xf_slot(&x, &sub, k + 2)[0] = 0x41;
 { uint8_t *g = xf_slot(&x, &sub, xf_free_slot(&x, &sub)); g[0] = 0xA0; }           /* a benign primary */
 xf_file(&x, &sub, "emoji-\xf0\x9f\x98\x80.cfg", pat, 5, XF_CHAIN);                   /* E11: a surrogate pair */
 xf_mkdir(&x, &sub, "inner", 1, 0);
 CHECK(vopen(&v, &m, &d, 2048) == 0);
 memset(&nm, 0, sizeof nm);
 CHECK(ub_vol_walk_path(&v, "sub", note, &nm) == 0 && nm.n == 3);
 CHECK(!strcmp(nm.lfn[0], "ub820_menu.cfg") && nm.len[0] == 14 && nm.sfn_len[0] == 0 && !nm.dir[0]);
 CHECK(nm.len[1] == 12 && !memcmp(nm.lfn[1], "emoji-\x01\x01.cfg", 12));            /* two units, each 0x01 */
 CHECK(!strcmp(nm.lfn[2], "inner") && nm.dir[2]);
 { struct ub_vol_entry e; CHECK(ub_vol_lookup_path(&v, "sub/emoji-\x01\x01.cfg", &e) == 1); }   /* never an ASCII match */
 memset(&nm, 0, sizeof nm);
 CHECK(ub_vol_walk_path(&v, "", note, &nm) == 0 && nm.n == 2);                     /* plain.cfg, sub: no label, bitmap, up-case */
 /* the root's chain after its end mark is still followed and its links and bits checked */
 { uint32_t extra = xf_alloc(&x); xf_set_fat(&x, x.root, extra);
   CHECK(ub_vol_walk_path(&v, "", note, &nm) == 0);
   xf_set_fat(&x, extra, 0); CHECK(ub_vol_walk_path(&v, "", note, &nm) == -1 && v.err == UB_VOL_E_STRUCT);
   xf_set_fat(&x, extra, XF_EOC); xf_bit(&x, extra, 0); CHECK(ub_vol_walk_path(&v, "", note, &nm) == -1 && v.err == UB_VOL_E_STRUCT);
   xf_bit(&x, extra, 1); CHECK(ub_vol_walk_path(&v, "", note, &nm) == 0); }
 img_free(&m);
 /* R14: 65,536 entries are complete, one more is the cap (1 KiB clusters: the entry cap comes first) */
 {
  struct xdir big[2];
  img_init(&m, XSEC); root = xf_mkfs(&x, &m, 0, XSEC, 1);
  for (int b = 0; b < 2; b++) {
   big[b] = xf_mkdir(&x, &root, b ? "bigger" : "big", 2048u + (uint32_t)b, 1);
   for (uint32_t c = 0; c < big[b].n; c++) for (unsigned s = 0; s < 2; s++) {
    uint8_t *p = img_sec(&m, xf_clba(&x, big[b].first + c) + s);
    for (unsigned i = 0; i < 16; i++) p[i * 32] = 0xA0;
   }
  }
  CHECK(vopen(&v, &m, &d, 0) == 0);
  memset(&nm, 0, sizeof nm);
  CHECK(ub_vol_walk_path(&v, "big", note, &nm) == 0 && nm.n == 0);                  /* 65,536 entries, no end mark */
  CHECK(ub_vol_walk_path(&v, "bigger", note, &nm) == -1 && v.err == UB_VOL_E_CAP);   /* 65,568 */
  { struct ub_vol_entry e; CHECK(ub_vol_lookup_path(&v, "bigger/nothere", &e) == -1 && v.err == UB_VOL_E_CAP); }
  img_free(&m);
 }
}

/* ---- XE1: the extent map ----------------------------------------------------------------------------- */
/* A device whose FAT window changes after its first read (the only way to a repeated cluster that still
 * ends at N), counting the reads that touch [lo, hi). */
struct flip { struct img *m; uint64_t lo, hi, fat_sec; unsigned in_range, fat_reads; uint8_t alt[512]; };
static int flip_read(void *ctx, uint64_t lba, uint32_t count, uint8_t *buf) {
 struct flip *f = ctx;
 if (img_read(f->m, lba, count, buf)) return -1;
 for (uint32_t k = 0; k < count; k++) {
  if (lba + k >= f->lo && lba + k < f->hi) f->in_range++;
  if (lba + k == f->fat_sec && f->fat_reads++) memcpy(buf + k * 512u, f->alt, 512);   /* the second read differs */
 }
 return 0;
}
static int map_of(struct ub_vol *v, const char *path, struct ub_vol_extent *ext, uint32_t cap, uint32_t *n) {
 struct ub_vol_entry e;
 if (ub_vol_lookup_path(v, path, &e)) return -2;
 return v->fs->map(v, &e, ext, cap, n);
}
static struct ub_vol_extent EXT[5000];
static void xe1_map(void) {
 struct img m;
 struct xf x;
 struct fat f;
 struct xdir root;
 struct ub_vol v;
 struct ub_vol_dev d;
 struct ub_vol_entry e;
 uint32_t n = 0, c;
 unsigned k;
 root = b0(&m, &x);
 k = xf_file(&x, &root, "contig.bin", pat, 10000, XF_CONTIG);                     /* NoFatChain: one run */
 c = get32(xf_slot(&x, &root, k + 1) + 20);
 xf_file(&x, &root, "chain.bin", pat, 3 * 4096 + 1, XF_CHAIN);                   /* 4 adjacent clusters: one run */
 k = xf_file(&x, &root, "frag.bin", pat, 3 * 4096, XF_FRAG);                      /* 3 fragments */
 xf_set(&x, &root, "empty3", 0x20, 3, 0, 0, 0, 0);
 CHECK(vopen(&v, &m, &d, 2048) == 0);
 CHECK(map_of(&v, "contig.bin", EXT, 8, &n) == 0 && n == 1 && EXT[0].lba == xf_clba(&x, c) && EXT[0].sectors == 3 * 8);
 CHECK(map_of(&v, "chain.bin", EXT, 8, &n) == 0 && n == 1 && EXT[0].sectors == 4 * 8);
 CHECK(map_of(&v, "frag.bin", EXT, 8, &n) == 0 && n == 3);
 { uint32_t f0 = get32(xf_slot(&x, &root, k + 1) + 20), f1 = xf_fat(&x, f0), f2 = xf_fat(&x, f1);
   CHECK(EXT[0].lba == xf_clba(&x, f0) && EXT[1].lba == xf_clba(&x, f1) && EXT[2].lba == xf_clba(&x, f2) && EXT[2].sectors == 8);
   CHECK(map_of(&v, "frag.bin", EXT, 2, &n) == -1 && v.err == UB_VOL_E_CAP);       /* more runs than cap */
   CHECK(map_of(&v, "frag.bin", EXT, 0, &n) == -1 && v.err == UB_VOL_E_CAP);
   xf_set_fat(&x, f1, XF_EOC); CHECK(map_of(&v, "frag.bin", EXT, 8, &n) == -1 && v.err == UB_VOL_E_STRUCT);   /* one short */
   xf_set_fat(&x, f1, f2); xf_set_fat(&x, f2, xf_alloc(&x)); CHECK(map_of(&v, "frag.bin", EXT, 8, &n) == -1 && v.err == UB_VOL_E_STRUCT);   /* one long */
   xf_set_fat(&x, f2, XF_EOC);
   xf_bit(&x, f2, 0); CHECK(map_of(&v, "frag.bin", EXT, 8, &n) == -1 && v.err == UB_VOL_E_STRUCT); xf_bit(&x, f2, 1); }
 xf_bit(&x, c + 1, 0);                                                            /* a clear bit inside a NoFatChain run */
 CHECK(map_of(&v, "contig.bin", EXT, 8, &n) == -1 && v.err == UB_VOL_E_STRUCT);
 xf_bit(&x, c + 1, 1);
 CHECK(map_of(&v, "empty3", EXT, 8, &n) == 0 && n == 0);                          /* size 0: no run */
 CHECK(ub_vol_lookup_path(&v, "contig.bin", &e) == 0);
 e.vdl_ok = 0; CHECK(v.fs->map(&v, &e, EXT, 8, &n) == -1 && v.err == UB_VOL_E_STRUCT);   /* VDL < DL */
 CHECK(ub_vol_lookup_path(&v, "", &e) == 0 && v.fs->map(&v, &e, EXT, 8, &n) == -1);       /* a folder */
 img_free(&m);
 /* 4097 runs with cap 4096 (and 5000: never past the scratch's index) -> CAP; 4096 runs fit; windows: a
  * chain inside one FAT window costs one FAT read */
 {
  struct counted cr;
  struct ub_vol_dev cd;
  const uint8_t *bs;
  struct ub_ufs_media p;
  img_init(&m, XSEC); root = xf_mkfs(&x, &m, 0, XSEC, 0);
  xf_file(&x, &root, "f4097.bin", 0, 4097u * 512u, XF_FRAG);
  xf_file(&x, &root, "f4096.bin", 0, 4096u * 512u, XF_FRAG);
  xf_file(&x, &root, "long.bin", 0, 3000u * 512u, XF_CHAIN);
  bs = img_get(&m, 0); p = pin_of(UB_UFS_FS_EXFAT, 0, digest_of(bs, 1));
  memset(&cr, 0, sizeof cr); cr.m = &m; cr.lo = x.fat_off; cr.hi = x.fat_off + x.fat_len;
  cd.read = counted_read; cd.ctx = &cr; cd.sectors = m.sectors;
  CHECK(ub_vol_open_pinned(&v, &cd, &p, &S) == 0);
  CHECK(map_of(&v, "f4097.bin", EXT, 4096, &n) == -1 && v.err == UB_VOL_E_CAP);
  CHECK(map_of(&v, "f4097.bin", EXT, 5000, &n) == -1 && v.err == UB_VOL_E_CAP);
  CHECK(map_of(&v, "f4096.bin", EXT, 5000, &n) == 0 && n == 4096);
  CHECK(ub_vol_lookup_path(&v, "long.bin", &e) == 0);
  cr.reads = 0; cr.in_range = 0;
  CHECK(v.fs->map(&v, &e, EXT, 8, &n) == 0 && n == 1 && EXT[0].sectors == 3000);
  CHECK(cr.in_range > 0 && cr.reads <= 3);                                          /* one FAT window, one bitmap window */
  img_free(&m);
 }
 /* the overlap check on a volume of 512-byte clusters (an exFAT FAT window holds 16,384 entries):
  * chain A (window 0) -> B (window 1) -> A, whose link reads EOC the second time */
 {
  uint32_t a = 40, b = 16384 + 40;
  struct flip fl;
  struct ub_vol_dev fd;
  const uint8_t *bs;
  struct ub_ufs_media p;
  img_init(&m, XSEC); root = xf_mkfs(&x, &m, 0, XSEC, 0);
  bs = img_get(&m, 0); p = pin_of(UB_UFS_FS_EXFAT, 0, digest_of(bs, 1));
  CHECK(b < x.clusters && a > x.root);
  xf_set_fat(&x, a, b); xf_set_fat(&x, b, a); xf_bit(&x, a, 1); xf_bit(&x, b, 1);
  xf_set(&x, &root, "loop.bin", 0x20, 1, a, 3 * 512, 3 * 512, 0);
  memset(&fl, 0, sizeof fl); fl.m = &m; fl.fat_sec = x.fat_off + (a >> 7);
  memcpy(fl.alt, img_get(&m, fl.fat_sec), 512); put32(fl.alt + ((a & 127u) << 2), XF_EOC);
  fd.read = flip_read; fd.ctx = &fl; fd.sectors = m.sectors;
  CHECK(ub_vol_open_pinned(&v, &fd, &p, &S) == 0 && ub_vol_lookup_path(&v, "loop.bin", &e) == 0);
  fl.fat_reads = 0;                                                                 /* the map's own window reads */
  CHECK(v.fs->map(&v, &e, EXT, 8, &n) == -1 && v.err == UB_VOL_E_STRUCT && fl.fat_reads == 2);
  {                                                                                 /* the control: a FAT that holds still */
   struct ub_vol_dev sd = img_dev(&m);
   put32(img_sec(&m, fl.fat_sec) + ((a & 127u) << 2), b); xf_set_fat(&x, b, XF_EOC);
   e.size = 2 * 512;
   CHECK(ub_vol_open_pinned(&v, &sd, &p, &S) == 0 && v.fs->map(&v, &e, EXT, 8, &n) == 0 && n == 2);
  }
  img_free(&m);
 }
 /* a 5 GiB NoFatChain file: one run */
 {
  uint64_t sectors = 11u << 20;
  img_init(&m, sectors); root = xf_mkfs(&x, &m, 0, sectors, 6);
  k = xf_file(&x, &root, "huge.bin", 0, 5368709120ull, XF_CONTIG);
  CHECK(vopen(&v, &m, &d, 0) == 0 && map_of(&v, "huge.bin", EXT, 1, &n) == 0 && n == 1 && EXT[0].sectors == 5368709120ull / 512u);
  img_free(&m);
 }
 /* FAT32: both copies, entry by entry */
 img_init(&m, 80000); img_mbr(&m, 0, 0x0C, 2048, 70000); fat_mkfs(&f, &m, 2048, 70000, 1, "HELPER     ");
 c = f.next; fat_file(&f, f.root, "THREE   BIN", 0, pat, 1500, 1);
 {
  struct ub_ufs_media p = pin_of(UB_UFS_FS_FAT32, 2048, digest_of(img_get(&m, 2048), 0));
  d = img_dev(&m);
  CHECK(ub_vol_open_pinned(&v, &d, &p, &S) == 0 && map_of(&v, "three.bin", EXT, 8, &n) == 0 && n == 3);
  fat_set2(&f, c, c + 4);
  CHECK(map_of(&v, "three.bin", EXT, 8, &n) == -1 && v.err == UB_VOL_E_MIRROR);
 }
 img_free(&m);
}

/* ---- XV13: exact (UTF-8) lookups ---------------------------------------------------------------------- */
static int utf8_rc(struct ub_vol *v, const char *path, size_t len, struct ub_vol_entry *e) {
 return ub_vol_lookup_path_utf8(v, path, len, e);
}
#define U8(v, s, e) utf8_rc(v, s, sizeof s - 1, e)
static void xv13_utf8(void) {
 struct img m;
 struct xf x;
 struct fat f;
 struct xdir root, dir;
 struct ub_vol v;
 struct ub_vol_dev d;
 struct ub_vol_entry e;
 char big[300];
 unsigned k;
 root = b0(&m, &x);
 dir = xf_mkdir(&x, &root, "fonts", 1, 0);
 xf_file(&x, &dir, "\xc5\x9a" "cie\xc5\xbc" "ka.thd", pat, 11, XF_CHAIN);          /* Ścieżka.thd */
 xf_file(&x, &dir, "\xe5\xad\x97\xe5\xb9\x95.ttf", pat, 12, XF_CHAIN);              /* 字幕.ttf */
 xf_file(&x, &dir, "emoji-\xf0\x9f\x98\x80.cfg", pat, 13, XF_CHAIN);                /* E11 */
 xf_file(&x, &dir, "e\xcc\x81" "t\xc3\xa9.otf", pat, 14, XF_CHAIN);                 /* NFD e + U+0301, then NFC \xe9 */
 xf_file(&x, &dir, "Mixed.TTF", pat, 15, XF_CHAIN);
 k = xf_file(&x, &dir, "lone.ttf", pat, 16, XF_CHAIN);
 put16(xf_slot(&x, &dir, k + 2) + 2 + 2 * 1, 0xD800); xf_resum(&x, &dir, k);      /* "l" + an unpaired surrogate + "ne.ttf" */
 CHECK(vopen(&v, &m, &d, 2048) == 0);
 CHECK(U8(&v, "fonts/\xc5\x9a" "cie\xc5\xbc" "ka.thd", &e) == 0 && e.size == 11);
 CHECK(U8(&v, "fonts/\xe5\xad\x97\xe5\xb9\x95.ttf", &e) == 0 && e.size == 12);
 CHECK(U8(&v, "fonts/emoji-\xf0\x9f\x98\x80.cfg", &e) == 0 && e.size == 13);
 CHECK(U8(&v, "fonts/e\xcc\x81" "t\xc3\xa9.otf", &e) == 0 && e.size == 14);
 CHECK(U8(&v, "fonts/\xc3\xa9t\xc3\xa9.otf", &e) == 1);                              /* the NFC form: never */
 CHECK(U8(&v, "fonts/E\xcc\x81" "t\xc3\xa9.otf", &e) == 1);                          /* another case: never */
 CHECK(U8(&v, "fonts/\xc5\x9b" "cie\xc5\xbc" "ka.thd", &e) == 1);                    /* ś for Ś: never */
 CHECK(U8(&v, "fonts/Mixed.TTF", &e) == 0 && U8(&v, "fonts/mixed.ttf", &e) == 1);  /* exact bytes only */
 CHECK(U8(&v, "FONTS/Mixed.TTF", &e) == 1);
 CHECK(U8(&v, "fonts/l\xed\xa0\x80ne.ttf", &e) == 1);                               /* CESU bytes of the surrogate: never */
 CHECK(U8(&v, "fonts/emoji-\xf0\x9f\x98.cfg", &e) == 1);                             /* a cut sequence: not UTF-8 */
 CHECK(utf8_rc(&v, "fonts/Mixed.TTF\x00x", 17, &e) == 1);                             /* an embedded NUL */
 CHECK(U8(&v, "/fonts/Mixed.TTF", &e) == 1 && U8(&v, "fonts/Mixed.TTF/", &e) == 1 && U8(&v, "fonts//Mixed.TTF", &e) == 1);
 CHECK(utf8_rc(&v, "", 0, &e) == 1);
 CHECK(U8(&v, "fonts", &e) == 0 && e.dir);
 memset(big, 'a', sizeof big); memcpy(big, "fonts/", 6);
 CHECK(utf8_rc(&v, big, 6 + 256, &e) == 1);                                         /* a 256-byte component: absent */
 CHECK(U8(&v, "fonts/Mixed.TTF/x", &e) == 1);                                       /* a file as a folder */
 /* duplicates: byte-equal, and for an ASCII component fold-equal; a non-ASCII name's case twin is fine */
 xf_file(&x, &dir, "mixed.ttf", pat, 3, XF_CHAIN);
 CHECK(U8(&v, "fonts/Mixed.TTF", &e) == -1 && v.err == UB_VOL_E_STRUCT);
 CHECK(U8(&v, "fonts/mixed.ttf", &e) == -1 && v.err == UB_VOL_E_STRUCT);
 xf_file(&x, &dir, "\xc5\x9b" "cie\xc5\xbc" "ka.thd", pat, 3, XF_CHAIN);              /* ścieżka.thd beside Ścieżka.thd */
 CHECK(U8(&v, "fonts/\xc5\x9a" "cie\xc5\xbc" "ka.thd", &e) == 0 && e.size == 11);   /* (no up-case table) */
 xf_file(&x, &dir, "\xe5\xad\x97\xe5\xb9\x95.ttf", pat, 3, XF_CHAIN);                /* a byte-equal twin */
 CHECK(U8(&v, "fonts/\xe5\xad\x97\xe5\xb9\x95.ttf", &e) == -1 && v.err == UB_VOL_E_STRUCT);
 k = xf_file(&x, &root, "Hash.cfg", pat, 3, XF_CHAIN);                              /* an ASCII match's NameHash */
 CHECK(U8(&v, "Hash.cfg", &e) == 0);
 put16(xf_slot(&x, &root, k + 1) + 4, 0x1234); xf_resum(&x, &root, k);
 CHECK(U8(&v, "Hash.cfg", &e) == -1 && v.err == UB_VOL_E_STRUCT);
 img_free(&m);
 /* FAT32: the long name's UTF-8; an 8.3-only name in any case; an 8.3 byte >= 0x80 never; duplicates */
 img_init(&m, 80000); img_mbr(&m, 0, 0x0C, 2048, 70000); fat_mkfs(&f, &m, 2048, 70000, 1, "HELPER     ");
 {
  uint32_t sub = fat_mkdir(&f, f.root, "FONTS      ", "fonts");
  struct ub_ufs_media p;
  uint8_t *s;
  fat_file(&f, sub, "ZAOC~1  CFG", "Zazolc.cfg", pat, 5, 0);                    /* one long-name part, its units below */
  fat_file(&f, sub, "PLAIN   TTF", 0, pat, 6, 0);
  fat_file(&f, sub, "CAFE    TTF", 0, pat, 7, 0);
  p = pin_of(UB_UFS_FS_FAT32, 2048, digest_of(img_get(&m, 2048), 0)); d = img_dev(&m);
  /* fat_entry stores one byte per unit: write Zaż\xf3łć's real units into its long-name entry */
  s = img_sec(&m, fat_clba(&f, sub));
  for (int i = 0; i < 16; i++) {
   uint8_t *x2 = s + i * 32;
   static const uint8_t pos[13] = {1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30};
   static const uint16_t z[11] = {'Z', 'a', 0x017C, 0x00F3, 0x0142, 0x0107, '.', 'c', 'f', 'g', 0};
   if ((x2[11] & 0x3F) == 0x0F && x2[13] == lfn_checksum((const uint8_t *)"ZAOC~1  CFG"))
    for (int q = 0; q < 13; q++) put16(x2 + pos[q], q < 11 ? z[q] : 0xFFFF);
   if (!memcmp(x2, "CAFE    TTF", 11)) x2[3] = 0xC9;                                 /* CAF\xc9: an OEM byte */
  }
  CHECK(ub_vol_open_pinned(&v, &d, &p, &S) == 0);
  CHECK(U8(&v, "fonts/Za\xc5\xbc\xc3\xb3\xc5\x82\xc4\x87.cfg", &e) == 0 && e.size == 5);
  CHECK(U8(&v, "fonts/ZA\xc5\xbc\xc3\xb3\xc5\x82\xc4\x87.cfg", &e) == 1);
  CHECK(U8(&v, "fonts/plain.ttf", &e) == 0 && e.size == 6 && U8(&v, "fonts/PLAIN.TTF", &e) == 0 && U8(&v, "FONTS/Plain.Ttf", &e) == 1);
  CHECK(U8(&v, "fonts/CAF\xc9.TTF", &e) == 1 && U8(&v, "fonts/caf\xc3\xa9.ttf", &e) == 1);
  fat_file(&f, sub, "PLAIN2  TTF", "Plain.ttf", pat, 8, 0);                          /* folds equal to PLAIN.TTF */
  CHECK(U8(&v, "fonts/Plain.ttf", &e) == -1 && v.err == UB_VOL_E_STRUCT);
  CHECK(U8(&v, "fonts/plain.ttf", &e) == -1 && v.err == UB_VOL_E_STRUCT);
  CHECK(ub_vol_lookup_path(&v, "fonts/plain.ttf", &e) == 0 && e.size == 6);           /* fold keys: DFAT's first match */
 }
 img_free(&m);
}

/* ---- XE2: ub_vol_open_pinned; XE6: ub_vol_check_digest; XE3: two scratches ------------------------------ */
static void xe2_pinned(void) {
 struct img a, b;
 struct xf x, y;
 struct fat f;
 struct ub_vol v;
 struct ub_vol_dev d;
 struct ub_ufs_media p;
 b0(&a, &x); b0(&b, &y);
 img_sec(&b, 2048)[100] ^= 0x77; xf_seal(&y);                                     /* B: another serial */
 p = pin_of(UB_UFS_FS_EXFAT, 2048, digest_of(img_get(&a, 2048), 1));
 d = img_dev(&b);
 CHECK(ub_vol_open_pinned(&v, &d, &p, &S) == -1 && v.err == UB_VOL_E_IDENTITY);    /* A's identity on B */
 d = img_dev(&a);
 CHECK(ub_vol_open_pinned(&v, &d, &p, &S) == 0 && v.digest == p.vbr_digest);
 img_sec(&a, 2048)[112] = 0x42;                                                    /* a stock mount's byte 112 */
 CHECK(ub_vol_open_pinned(&v, &d, &p, &S) == 0);
 img_sec(&a, 2048)[106] = 0x04; xf_seal(&x);                                       /* the same volume, now refused */
 CHECK(ub_vol_open_pinned(&v, &d, &p, &S) == -1 && v.err == UB_VOL_E_STRUCT);
 img_sec(&a, 2048)[100] ^= 1; xf_seal(&x);                                         /* another volume, also refused */
 CHECK(ub_vol_open_pinned(&v, &d, &p, &S) == -1 && v.err == UB_VOL_E_IDENTITY);
 img_sec(&a, 2048)[100] ^= 1; img_sec(&a, 2048)[106] = 0; xf_seal(&x);
 p.fs = UB_UFS_FS_FAT32;                                                           /* pinned FAT32, exFAT there */
 CHECK(ub_vol_open_pinned(&v, &d, &p, &S) == -1 && v.err == UB_VOL_E_IDENTITY);
 p.fs = 7;                                                                         /* a file system not verified here */
 CHECK(ub_vol_open_pinned(&v, &d, &p, &S) == -1 && v.err == UB_VOL_E_STRUCT);
 p.fs = UB_UFS_FS_EXFAT; p.flags = 0;
 CHECK(ub_vol_open_pinned(&v, &d, &p, &S) == -1 && v.err == UB_VOL_E_STRUCT);
 p.flags = UB_UFS_ID_VOLUME; a.fail_lba_set = 1; a.fail_lba = 2048;
 CHECK(ub_vol_open_pinned(&v, &d, &p, &S) == -1 && v.err == UB_VOL_E_IO);
 img_free(&a); img_free(&b);
 img_init(&a, 80000); img_mbr(&a, 0, 0x0C, 2048, 70000); fat_mkfs(&f, &a, 2048, 70000, 1, "HELPER     ");   /* FAT32 */
 p = pin_of(UB_UFS_FS_FAT32, 2048, digest_of(img_get(&a, 2048), 0)); d = img_dev(&a);
 CHECK(ub_vol_open_pinned(&v, &d, &p, &S) == 0);
 p.fs = UB_UFS_FS_EXFAT;
 CHECK(ub_vol_open_pinned(&v, &d, &p, &S) == -1 && v.err == UB_VOL_E_IDENTITY);
 img_free(&a);
}
static void xe6_check_digest(void) {
 struct img m;
 struct xf x;
 struct ub_vol v;
 struct ub_vol_dev d;
 static struct ub_vol_scratch before;
 uint8_t sector[512];
 b0(&m, &x);
 CHECK(vopen(&v, &m, &d, 2048) == 0);
 memcpy(&before, &S, sizeof S);
 CHECK(ub_vol_check_digest(&v, sector) == 0);
 img_sec(&m, 2048)[112] = 0x33; img_sec(&m, 2048)[106] = 0x02;
 CHECK(ub_vol_check_digest(&v, sector) == 0);
 img_sec(&m, 2048)[105] ^= 1;
 CHECK(ub_vol_check_digest(&v, sector) == 1);
 img_sec(&m, 2048)[105] ^= 1;
 m.fail_lba_set = 1; m.fail_lba = 2048;
 CHECK(ub_vol_check_digest(&v, sector) == -1);
 CHECK(!memcmp(&before, &S, sizeof S));                                            /* the scratch untouched */
 img_free(&m);
}
static void xe3_two_scratches(void) {
 struct img a, b;
 struct xf x, y;
 struct xdir ra, rb;
 struct ub_vol va, vb;
 struct ub_vol_dev da, db;
 struct ub_ufs_media p;
 ra = b0(&a, &x); rb = b0(&b, &y);
 xf_file(&x, &ra, "only-a.cfg", pat, 1000, XF_CHAIN);
 xf_file(&y, &rb, "only-b.cfg", pat + 7, 2000, XF_FRAG);
 da = img_dev(&a); db = img_dev(&b);
 p = pin_of(UB_UFS_FS_EXFAT, 2048, digest_of(img_get(&a, 2048), 1));
 CHECK(ub_vol_open_pinned(&va, &da, &p, &S) == 0);
 p = pin_of(UB_UFS_FS_EXFAT, 2048, digest_of(img_get(&b, 2048), 1));
 CHECK(ub_vol_open_pinned(&vb, &db, &p, &S2) == 0);
 for (int i = 0; i < 3; i++) {
  struct ub_vol_entry e;
  CHECK(read_exact(&va, "only-a.cfg", pat, 1000) && ub_vol_lookup_path(&va, "only-b.cfg", &e) == 1);
  CHECK(read_exact(&vb, "only-b.cfg", pat + 7, 2000) && ub_vol_lookup_path(&vb, "only-a.cfg", &e) == 1);
 }
 img_free(&a); img_free(&b);
}

/* XE7: a volume whose pinned open failed (another volume there; the pin names FAT32 where exFAT is) is never
 * read: the lookups and the walk fail STRUCT (never "absent", also for an empty exact key), check_digest -1. */
static int xe7_cb(void *ctx, const char *lfn, size_t lfn_len, const char *sfn, size_t sfn_len, const struct ub_vol_entry *e) {
 (void)lfn; (void)lfn_len; (void)sfn; (void)sfn_len; (void)e;
 ++*(int *)ctx;
 return 0;
}
static void xe7_not_open(void) {
 struct img m;
 struct xf x;
 struct ub_vol_dev d;
 struct ub_vol v;
 struct ub_vol_entry e;
 uint8_t sec[UB_VOL_SECTOR];
 b0(&m, &x);
 d = img_dev(&m);
 for (int k = 0; k < 2; k++) {
  struct ub_ufs_media p = pin_of(k ? UB_UFS_FS_FAT32 : UB_UFS_FS_EXFAT, 2048, digest_of(img_get(&m, 2048), 1) ^ (k ? 0u : 1u));
  int names = 0;
  CHECK(ub_vol_open_pinned(&v, &d, &p, &S) == -1 && v.fs == 0);
  CHECK(ub_vol_lookup_path(&v, "plain.cfg", &e) == -1 && v.err == UB_VOL_E_STRUCT);
  CHECK(ub_vol_lookup_path(&v, "", &e) == -1 && v.err == UB_VOL_E_STRUCT);
  CHECK(ub_vol_lookup_path_utf8(&v, "plain.cfg", 9, &e) == -1 && v.err == UB_VOL_E_STRUCT);
  CHECK(ub_vol_lookup_path_utf8(&v, "", 0, &e) == -1 && v.err == UB_VOL_E_STRUCT);
  CHECK(ub_vol_walk_path(&v, "", xe7_cb, &names) == -1 && v.err == UB_VOL_E_STRUCT && names == 0);
  CHECK(ub_vol_check_digest(&v, sec) == -1);
 }
 CHECK(vopen(&v, &m, &d, 2048) == 0 && read_exact(&v, "plain.cfg", pat, 300));   /* the same image, opened */
 img_free(&m);
}

int main(int argc, char **argv) {
 if (argc == 3 && !strcmp(argv[1], "--save")) save_dir = argv[2];
 for (unsigned i = 0; i < sizeof pat; i++) pat[i] = (uint8_t)(i * 31u + 7u + (i >> 9));
 assert(ub_vol_fs_count == 2 && ub_vol_fs_table[1]->id == UB_UFS_FS_EXFAT);
 EX = ub_vol_fs_table[1];
 xv1_locator();
 xv2_probe();
 xv3_confirm();
 xv4_digest();
 xv5_bitmap();
 xv6_sets();
 xv7_structure();
 xv8_allocation();
 xv9_names();
 xv10_walk();
 xe2_pinned();
 xe6_check_digest();
 xe7_not_open();
 xe3_two_scratches();
 xe1_map();
 xv13_utf8();
 CHECK(xv12_runs >= 20);
 printf("store_exfat_test %s (%d failures): XV1 locator (B0, M9, MBR slots, EBR, GPT of 5, exFAT+FAT32, F5 beside FAT32 both orders, R16), "
        "XV2 probe (F1-F4, F7, M8, every geometry rule, no wrap), XV3 confirm (F5, F6, every word, extended boot sectors, the sector-0 copy), "
        "XV4 digest, XV5 bitmap (B1-B5, M1, chain end, 64-bit bitmap LBA), XV6 sets (E1, E2, E3, E4, E8, E9, R1-R6, labels, GUID, spans), "
        "XV7 structure (E5, E10, R7-R11, R13, empty files), XV8 allocation (R12), XV9 names (E6, E7, U1, U2), XV10 walks (E11, R14), "
        "XV12 locate<=>open (%d images), XE2 pinned, XE6 check_digest, XE7 a volume not opened, XE3 two scratches, XE1 map, XV13 UTF-8 lookups\n",
        failures ? "FAILED" : "passed", failures, xv12_runs);
 return failures != 0;
}
