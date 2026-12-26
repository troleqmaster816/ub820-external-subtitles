/* The ufs tool's read-only disk access (engage never opens /dev/sdX).
 * O_RDONLY | O_DIRECT, 4 KiB aligned, never a vendor node. */
#ifndef UB_UFS3_DISK_H
#define UB_UFS3_DISK_H
#include <stdint.h>
#include "platform/store/ufs_abi.h"
#include "platform/store/volume.h"

#include "platform/store/raw.h"
struct ub_raw_work *ufs3_workspace(void);
/* Opens /dev/sd<disk> under root ("" on the player). 0 ok. */
int  ufs3_raw_open(const char *root, unsigned disk, uint64_t sectors, struct ufs3_raw *r);
void ufs3_raw_close(struct ufs3_raw *r);
/* The full identity: the sysfs part (platform/store/ident.h) plus the volume located from raw
 * sectors (ID_VOLUME, fs, vol_lba, vbr_digest when exactly one supported volume was found and the
 * partition structure was read whole). Returns enum ub_ident_state; *raw_ok 0 when the disk's logical
 * block size was unreadable or /dev/sdX could not be opened or read; a block size other than 512 is
 * read (raw_ok 1) without a volume: no raw view. */
int  ufs3_identity(const char *root, struct ub_ufs_media *m, int *raw_ok);
/* An op's raw view (a presence walk, mkdir's lookup, W1b's read-back): opens the
 * pinned volume of the expected identity m (UB_UFS_ID_VOLUME). 0 open (close with ufs3_raw_close),
 * else the enum ub_vol_err of the failure (nothing left open). */
int  ufs3_vol_open(int name, const char *root, const struct ub_ufs_media *m, struct ufs3_raw *raw, struct ub_vol *vol);
/* The same without the test hook: the tie's own view. Failures: IO (retried), IDENTITY (another volume
 * at vol_lba), STRUCT/CAP (the pinned volume is refused by the evidence rules). */
int  ufs3_vol_open_pinned(const char *root, const struct ub_ufs_media *m, struct ufs3_raw *raw, struct ub_vol *vol);
#ifdef UB_HOST_TEST
extern int (*ufs3_vol_open_hook)(int);   /* tests: runs first; nonzero fails the open as an I/O error */
extern unsigned ufs3_raw_preads, ufs3_raw_preads_from;   /* tests: reads issued; those at or above count_from */
extern long long ufs3_raw_count_from;
#endif
#endif
