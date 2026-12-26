/* Raw volume access for the store's identity and anchors.
 *
 * Pure logic over a sector-read callback: no syscalls, no allocation, no division, no libc and no
 * mutable static: every buffer is the caller's struct ub_vol_scratch (one per thread that uses volumes,
 * one volume operation at a time). Linked into the ufs tool (its discovery, checks and anchor
 * comparison) and the external audio reader in apl_bdv. Keep it freestanding.
 *
 * All file-system knowledge sits behind struct ub_vol_fs: the boot-sector probe, its integrity check
 * and digest, opening a volume, looking a name up in a directory, reading a file and walking a
 * directory's names. A file system is one entry in ub_vol_fs_table and one value of enum ub_ufs_fs;
 * nothing outside volume.c branches on the file system. Every value below is in 512-byte sectors: both
 * file systems are read with 512-byte sectors only (stock libufs mounts exFAT only when its sector size
 * equals the device's, 0x283751f8 -> 0xa602, 1.82 = 1.85, confirmed; the raw view exists only on
 * 512-byte devices, ub_ident_block_size).
 *
 * One acceptance path (volume.c accept()): the locator and ub_vol_open_pinned run the same steps on the
 * same boot-sector copy (probe, size against the extent, confirm, digest, open), so a volume the
 * locator accepted opens unless the medium changed or a read failed, and a volume the locator refused
 * is never pinned (a pin comes only from an accepting locate). The extents differ: the locator measures
 * a volume against its partition, ub_vol_open_pinned against the rest of the disk, so a volume larger
 * than its partition but inside the disk is refused by the locator and would open pinned; a caller
 * that needs the partition rule re-runs ub_vol_locate and requires the same fs, lba and digest.
 *
 * FAT32 evidence rules: with two FATs mirroring must be on (BPB_ExtFlags bit 7 clear), with one FAT its
 * active-FAT bits are 0 (otherwise "recognised but refused"); every FAT entry read is read from both
 * copies and must be equal; every consumed cluster's entry is read, the last one included: a file of N
 * clusters has a valid link after each of its first N-1 and end-of-chain after the N-th, also when only
 * a prefix is read; a directory's whole chain is followed and checked, past its end-of-directory mark.
 * A per-operation cache holds the last FAT sector of each copy and never survives a lookup, read or walk.
 *
 * exFAT evidence rules (volume.c, the exFAT section): 512-byte sectors, one FAT, ActiveFat and
 * MediaFailure clear (VolumeDirty allowed), every word of the main boot checksum, one contiguous
 * allocation bitmap whose bit is checked for every cluster a scan or read consumes, every File set's
 * SetChecksum, whole-folder lookups with duplicates refused and the NameHash of ASCII names checked,
 * ValidDataLength = DataLength for content reads.
 */
#ifndef UB_STORE_VOLUME_H
#define UB_STORE_VOLUME_H
#include <stddef.h>
#include <stdint.h>
#include "platform/store/ufs_abi.h"

#define UB_VOL_SECTOR 512u

/* The disk: read `count` 512-byte sectors at `lba` into buf. 0 ok, -1 error. */
struct ub_vol_dev {
 int (*read)(void *ctx, uint64_t lba, uint32_t count, uint8_t *buf);
 void *ctx;
 uint64_t sectors;              /* disk size in 512-byte sectors */
};

/* A directory entry or file found by lookup (16 bytes). */
struct ub_vol_entry {
 uint64_t size;                 /* bytes: exFAT DataLength; FAT32 its 32-bit size */
 uint32_t first;                /* first cluster (0: none) */
 uint8_t dir;                   /* a folder */
 uint8_t contig;                /* exFAT NoFatChain: clusters first .. first+n-1, the FAT not consulted */
 uint8_t vdl_ok;                /* exFAT ValidDataLength == DataLength; FAT32 always 1 */
 uint8_t reserved;
};

/* Why the last operation on a volume failed (struct ub_vol.err), for the tool's diagnostics. */
enum ub_vol_err {
 UB_VOL_E_NONE = 0,
 UB_VOL_E_IO = 1,               /* a sector could not be read */
 UB_VOL_E_STRUCT = 2,           /* malformed or refused by our rules: a link out of range, a free or bad cluster
                                 * in a chain, a loop, a chain shorter or longer than the size, an entry outside
                                 * the volume, a clear allocation bit, a bad checksum, a duplicate name */
 UB_VOL_E_MIRROR = 3,           /* the two FATs disagree on an entry */
 UB_VOL_E_CAP = 4,              /* a walk bound: WALK_MAX clusters or 65,536 entries */
 UB_VOL_E_IDENTITY = 5          /* the boot sector at vol_lba is not the pinned volume's */
};

/* A name looked up in one folder. fold (exact 0): the store's own ASCII names, matched
 * ASCII-case-insensitively (as DFAT does on both file systems). exact: a name exactly as libufs's ReadDir
 * gave it (UTF-8), matched byte for byte against the stored long name encoded as UTF-8 (FAT32: an entry
 * without a valid long name by its 8.3 name, ASCII-folded; an 8.3 byte >= 0x80 never matches). */
/* exact = 2 accepts a unique folded ASCII or 8.3 match in the same complete exact scan. */
struct ub_vol_key { const char *name; uint16_t len; uint8_t exact, reserved; };
/* A file's data on the disk: absolute LBA and length, in 512-byte sectors. */
struct ub_vol_extent { uint64_t lba, sectors; };
#define UB_VOL_MAP_MAX 4096u            /* runs one map returns at most (the scratch's sort index) */

/* The caller's scratch: one per thread that uses volumes, one volume operation at a time (the tool: one;
 * a payload: one in the context of the thread that reads). The union's members are never live together. */
struct ub_vol_scratch {
 uint8_t bs[UB_VOL_SECTOR];        /* the boot sector of the volume being accepted: read once, never overwritten */
 uint8_t sector[UB_VOL_SECTOR];    /* one directory, data, boot-region or GPT sector */
 uint8_t fat_sector[2][UB_VOL_SECTOR];
 uint8_t bitmap_sector[UB_VOL_SECTOR];
 uint64_t fat_cached[2], bitmap_cached;          /* the sectors held (~0: none); reset by every operation */
 uint64_t gpt_span[128][2];                      /* the locator: used GPT entries (start, last), after the CRC */
 union {
  struct { uint32_t n, slot[8192]; uint16_t name[255]; } scan;   /* lookup, read, walk: visited set + name */
  struct { uint8_t win[65536]; uint16_t order[UB_VOL_MAP_MAX]; } map;   /* map: FAT/bitmap windows, run index */
 } u;
};

/* An opened volume (ub_vol_open_pinned). */
struct ub_vol {
 const struct ub_vol_dev *dev;
 const struct ub_vol_fs *fs;
 struct ub_vol_scratch *s;
 uint64_t lba;                  /* first sector of the volume */
 uint64_t bitmap_lba;           /* exFAT: the allocation bitmap's first sector, relative to lba; FAT32 0 */
 uint32_t spc_shift;            /* log2 sectors per cluster */
 uint32_t fat_lba, data_lba;    /* relative to lba */
 uint32_t root, clusters;
 uint32_t fat_sz;               /* sectors per FAT; FAT2 starts at fat_lba + fat_sz */
 uint32_t bitmap_sectors;       /* exFAT: sectors holding one bit per cluster; FAT32 0 */
 uint32_t matched;              /* ordinal of the exact lookup hit in this parent */
 uint32_t digest;               /* the boot sector's digest at acceptance (never 0) */
 uint8_t nfat;                  /* 1 or 2 */
 uint8_t err;                   /* enum ub_vol_err of the last failure (reset by every lookup, read, walk) */
 uint8_t reserved[2];
};

/* One name of a directory walk: lfn the entry's valid long name ("" and 0 when it has none; non-ASCII
 * characters as 0x01), sfn its 8.3 name "NAME.EXT" upper-case ("" and 0 on exFAT, which has none); e its
 * first cluster, size and kind. Volume labels, ".", ".." and deleted entries are not reported. Returns 0
 * to go on; anything else stops the walk, which then fails. Called from inside the walk: it must not use
 * the volume. */
typedef int (*ub_vol_walk_cb)(void *ctx, const char *lfn, size_t lfn_len, const char *sfn, size_t sfn_len,
                              const struct ub_vol_entry *e);

struct ub_vol_fs {
 uint8_t id;                    /* enum ub_ufs_fs */
 /* 0 not this file system; 1 this file system, verifiable here; 2 this file system's signature, refused
  * by our rules (recognised but refused: the locator's answer becomes incomplete). *sectors: its size. */
 int (*probe)(const uint8_t bs[UB_VOL_SECTOR], uint64_t *sectors);
 /* After probe 1: integrity beyond the boot sector, read through `sector`; bs is never written.
  * 1 whole, 0 refused, -1 a read error. NULL: 1. */
 int (*confirm)(const struct ub_vol_dev *d, uint64_t lba, const uint8_t bs[UB_VOL_SECTOR], uint8_t sector[UB_VOL_SECTOR]);
 /* FNV-1a 32 over the bytes no mounting implementation may change (FAT32 all 512; exFAT 106, 107, 112 as zero). */
 uint32_t (*digest)(const uint8_t bs[UB_VOL_SECTOR]);
 /* Geometry and the allocation structure (exFAT: the bitmap). 0 ok, -1 v->err (IO, STRUCT, CAP). */
 int (*open)(struct ub_vol *v, const uint8_t bs[UB_VOL_SECTOR]);
 int (*root)(struct ub_vol *v, struct ub_vol_entry *out);
 /* 0 found, 1 absent, -1 v->err. */
 int (*lookup)(struct ub_vol *v, const struct ub_vol_entry *dir, const struct ub_vol_key *k, struct ub_vol_entry *out);
 /* Reads up to cap bytes from the start of the file; *got = bytes. 0 ok, -1 v->err. */
 int (*read)(struct ub_vol *v, const struct ub_vol_entry *f, uint8_t *buf, uint32_t cap, uint32_t *got);
 /* Every name of the directory, in order, through cb. 0 complete, -1 error (v->err says why). */
 int (*walk)(struct ub_vol *v, const struct ub_vol_entry *dir, ub_vol_walk_cb cb, void *ctx);
 /* The file's data as at most min(cap, UB_VOL_MAP_MAX) runs in file order, covering exactly ceil(size /
  * cluster) clusters, every link and (exFAT) allocation bit checked; size 0: no run. 0 ok (*n runs); -1
  * v->err: IO, STRUCT (also a folder, VDL < DL, overlapping runs), MIRROR, CAP (more runs needed). */
 int (*map)(struct ub_vol *v, const struct ub_vol_entry *f, struct ub_vol_extent *ext, uint32_t cap, uint32_t *n);
};
extern const struct ub_vol_fs *const ub_vol_fs_table[];
extern const unsigned ub_vol_fs_count;

/* Writer evidence for one name under the USB lock. MATCH is an entry ordinal, valid only
 * within the same unmodified directory. A start check never certifies the rest of a chain. */
enum ub_vol_status { UB_VOL_UNKNOWN, UB_VOL_ABSENT, UB_VOL_EMPTY, UB_VOL_LOCAL, UB_VOL_SHARED, UB_VOL_DIR };
struct ub_vol_name { struct ub_vol_entry entry; uint32_t parent, match; };
int ub_vol_check_head(struct ub_vol *v, const struct ub_vol_entry *f);
/* path relative to the root, no empty components. A nonzero avoid forbids that ancestor. */
int ub_vol_inspect(struct ub_vol *v, const char *path, int stat_rc, uint32_t mode, uint64_t size,
                   uint32_t avoid, struct ub_vol_name *out);
int ub_vol_dir_empty(struct ub_vol *v, const struct ub_vol_entry *dir);

/* The locator's result: the one volume of a supported file system, if exactly one exists. */
struct ub_vol_found {
 uint8_t fs;                    /* enum ub_ufs_fs; UB_UFS_FS_NONE unless exactly one volume */
 uint8_t candidates;            /* supported volumes accepted (0, 1, more) */
 uint8_t incomplete;            /* the structure is malformed or partly outside the disk, or a volume was
                                 * recognised but refused: uniqueness unknown (sticky: nothing later clears it) */
 uint8_t io_error;              /* a sector could not be read: the raw device failed, not the structure */
 uint32_t lba;                  /* below 2^32 */
 uint32_t vbr_digest;           /* its file system's digest of its boot sector, 0 stored as 1 */
};
/* Reads the partition structure (MBR any slot, EBR chain, protective MBR -> GPT with CRC,
 * partitionless) and runs the acceptance path on every candidate: the first table entry whose probe is
 * not 0 decides; probe 2, a volume larger than its partition, a failed confirm or a refused open make
 * the answer incomplete. fs is set only when exactly one volume was accepted and the structure was read
 * whole. 0 read (found may be none: a malformed structure is "no verifiable volume"); -1 a sector could
 * not be read anywhere in the walk (io_error: the device failed; the caller may retry). */
int ub_vol_locate(const struct ub_vol_dev *d, struct ub_vol_found *found, struct ub_vol_scratch *s);
/* The one way to open a volume: the pinned identity's volume (ID_VOLUME, fs, vol_lba, vbr_digest)
 * through the acceptance path. 0 ok; else -1 and v->err: IO (retry), IDENTITY (another volume there),
 * STRUCT/CAP (this volume is refused by our rules). */
int ub_vol_open_pinned(struct ub_vol *v, const struct ub_vol_dev *d, const struct ub_ufs_media *m, struct ub_vol_scratch *s);
/* Re-checks the opened volume at use: reads its boot sector into `sector` (never the scratch) and
 * compares its digest with v->digest. 0 same, 1 differs, -1 a read error or a volume that is not open.
 * The lookups and the walk below fail STRUCT (-1) on a volume whose ub_vol_open_pinned failed. */
int ub_vol_check_digest(const struct ub_vol *v, uint8_t sector[UB_VOL_SECTOR]);
/* "sub/name" (components separated by '/', from the root), ASCII-folded. 0 found, 1 absent, -1 error. */
int ub_vol_lookup_path(struct ub_vol *v, const char *path, struct ub_vol_entry *out);
/* The same with exact keys: path[0..len) as UTF-8 bytes (a picker's name exactly as ReadDir gave it); every
 * component 1..255 bytes, folders until the last. Absent (1): len 0, a NUL byte, a leading, trailing or
 * double '/', a longer component, bytes that are not the stored name's UTF-8. The whole folder is scanned on
 * both file systems: a second byte-equal entry, or for an ASCII component a second ASCII-fold-equal one,
 * is malformed (-1, STRUCT). */
int ub_vol_lookup_path_utf8(struct ub_vol *v, const char *path, size_t len, struct ub_vol_entry *out);
/* Same exact lookup with ".sync" appended to the leaf. The caller passes
 * the original key, validated before the walk. A name that cannot exist
 * in 255 UTF-16 units is absent. Invalid input and failed walks are errors. */
int ub_vol_lookup_sync(struct ub_vol *v, const char *path, size_t len, struct ub_vol_entry *out);
/* Walks the directory "sub" ("" the root). 0 complete (also when the directory does not exist: it has
 * no names), -1 error (v->err), -2 the path exists but is a file. */
int ub_vol_walk_path(struct ub_vol *v, const char *dir_rel, ub_vol_walk_cb cb, void *ctx);
uint32_t ub_vol_crc32(const uint8_t *p, size_t n, uint32_t crc);
#endif
