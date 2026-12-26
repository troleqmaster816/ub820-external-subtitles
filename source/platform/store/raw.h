/* At most one open raw view per workspace. The caller owns its lifetime. */
#ifndef UB_RAW_H
#define UB_RAW_H
#include "platform/store/volume.h"
struct ub_raw_work {
 uint8_t block[65536] __attribute__((aligned(4096)));
 struct ub_vol_scratch scratch;
};
struct ufs3_raw { int fd; uint64_t sectors; struct ub_vol_dev dev; struct ub_raw_work *work; };
int ub_raw_open(struct ub_raw_work *, const char *, unsigned, uint64_t, struct ufs3_raw *);
void ufs3_raw_close(struct ufs3_raw *);
int ub_raw_identity(struct ub_raw_work *, const char *, struct ub_ufs_media *, int *);
int ub_raw_pinned(struct ub_raw_work *, const char *, const struct ub_ufs_media *, struct ufs3_raw *, struct ub_vol *);
int ub_raw_tie(struct ub_raw_work *, const char *, const struct ub_ufs_media *,
               uint8_t *raw_buf, uint8_t *lib_buf, uint32_t *compared);
#endif
