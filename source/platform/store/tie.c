/* Ties the volume selected on the raw disk to the USB mount, for the store's tool (tools/ufs/ufs3.c).
 * Both byte buffers belong to the caller, each UB_UFS_ANCHOR_BYTES long. */
#include "platform/store/raw.h"
#include "platform/store/libufs_wrap.h"
#include "platform/store/writer.h"
typedef unsigned int u32;
typedef unsigned long long u64;
static const char *const anchors[] = {
#define UB_A(p) p,
 UB_UFS_ANCHOR_LIST(UB_A)
#undef UB_A
};
/* Reads up to cap bytes of /mnt/usb/<rel> through the mount (part of a check): 1 read (*got),
 * 0 absent, -1 error. */
static int mount_read(const char *rel, uint8_t *buf, u32 cap, u32 *got) {
 char path[UB_UFS_PATH_MAX + 1];
 u32 h;
 u64 done;
 int bad = 0;
 *got = 0;
 unsigned n=0;
 for (const char *c=UB_UFS_STICK_PREFIX;*c;c++) path[n++]=*c;
 for (;*rel;rel++) { if (n>=sizeof path-1) return -1; path[n++]=*rel; }
 path[n]=0;
 if (UB_ACQUIRE(UFS_Open(path, 0, 0, &h),UFS_Close(h))) return ub_writer_io()->failed ? -1 : 0;   /* the raw side decides presence; see the tie */
 for (;;) {
  done = 0;
  if (UB_TRANSFER(UFS_Read(h, buf + *got, (u64)(cap - *got), &done)) || done > (u64)(cap - *got)) { bad = 1; break; }
  if (!done) break;
  *got += (u32)done;
  if (*got == cap) break;
 }
 return UB_TRANSFER(UFS_Close(h)) || bad ? -1 : 1;
}
/* The full tie's anchor comparison: 0 pass (*compared >= 1), else a mismatch code. The pinned volume's
 * open is mapped by kind: a read error MM_RAW (retried), another volume at vol_lba MM_KERNEL (a new
 * identity), a volume our evidence rules refuse MM_UNVERIFIABLE (no retry until the stick changes). */
int ub_raw_tie(struct ub_raw_work *work, const char *root, const struct ub_ufs_media *pin,
               uint8_t *raw_buf, uint8_t *lib_buf, u32 *compared) {
 struct ufs3_raw raw;
 struct ub_vol vol;
 int kind;
 *compared = 0;
 if (!ub_ufs_media_verifiable(pin)) return UB_UFS_MM_UNVERIFIABLE;
 kind = ub_raw_pinned(work,root,pin, &raw, &vol);         /* the check's own view, never hooked */
 if (kind) return kind == UB_VOL_E_IO ? UB_UFS_MM_RAW : kind == UB_VOL_E_IDENTITY ? UB_UFS_MM_KERNEL : UB_UFS_MM_UNVERIFIABLE;
 for (unsigned i = 0; i < sizeof anchors / sizeof anchors[0] && *compared < UB_UFS_ANCHOR_MAX; i++) {
  struct ub_vol_entry e;
  u32 rawn = 0, libn = 0;
  int rp = ub_vol_lookup_path(&vol, anchors[i], &e), lp;
  if (rp < 0) { ufs3_raw_close(&raw); return UB_UFS_MM_RAW; }
  if (rp == 0 && (e.dir || vol.fs->read(&vol, &e, raw_buf, UB_UFS_ANCHOR_BYTES, &rawn))) {
   ufs3_raw_close(&raw);
   return UB_UFS_MM_RAW;
  }
  lp = mount_read(anchors[i], lib_buf, UB_UFS_ANCHOR_BYTES, &libn);
  if (lp < 0) { ufs3_raw_close(&raw); return UB_UFS_MM_VENDOR; }
  if ((rp == 0) != (lp == 1)) { ufs3_raw_close(&raw); return UB_UFS_MM_ANCHOR; }
  if (rp != 0) continue;                         /* absent on both sides */
  if (rawn != libn) { ufs3_raw_close(&raw); return UB_UFS_MM_ANCHOR; }
  for (u32 k = 0; k < rawn; k++) if (raw_buf[k] != lib_buf[k]) { ufs3_raw_close(&raw); return UB_UFS_MM_ANCHOR; }
  (*compared)++;
 }
 ufs3_raw_close(&raw);
 return *compared ? 0 : UB_UFS_MM_UNVERIFIABLE;
}
