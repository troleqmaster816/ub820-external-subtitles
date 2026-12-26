/* One volume operation at a time in this short-lived tool. */
#include "tools/ufs/ufs3_disk.h"
static struct ub_raw_work tool_work;
struct ub_raw_work *ufs3_workspace(void) { return &tool_work; }
int ufs3_raw_open(const char *root, unsigned disk, uint64_t sectors, struct ufs3_raw *raw) {
 return ub_raw_open(&tool_work, root, disk, sectors, raw);
}
int ufs3_identity(const char *root, struct ub_ufs_media *m, int *raw_ok) {
 return ub_raw_identity(&tool_work, root, m, raw_ok);
}
int ufs3_vol_open_pinned(const char *root, const struct ub_ufs_media *m, struct ufs3_raw *raw, struct ub_vol *vol) {
 return ub_raw_pinned(&tool_work, root, m, raw, vol);
}
#ifdef UB_HOST_TEST
int (*ufs3_vol_open_hook)(int);
#endif
int ufs3_vol_open(int name, const char *root, const struct ub_ufs_media *m, struct ufs3_raw *raw, struct ub_vol *vol) {
 (void)name; raw->fd = -1;
#ifdef UB_HOST_TEST
 if (ufs3_vol_open_hook && ufs3_vol_open_hook(name)) return UB_VOL_E_IO;
#endif
 return ufs3_vol_open_pinned(root, m, raw, vol);
}
