/* TEXT's engine limits, in one place for the two engines that must agree: TEXT's in apl_meda_bdplay
 * (text_mode.h) and the font checker's (tools/fontcheck/fontcheck.c), so a user font the checker passed is
 * registered under the very limits it was checked with. Pure. */
#ifndef UB_TEXT_LIMITS_H
#define UB_TEXT_LIMITS_H
#include <string.h>
#include "lib/subtext/include/ub_subtext.h"
#include "features/subtitles/model/font_index.h"

#define UB_TEXT_MAX_FILE (4u << 20)
/* 24 MiB: the looks' boxes and shadows on 1080p, the shown cue plus three ahead and a preview (a cap, not a
 * reservation: the heap grows as used); a borrowed font's bytes are not in it */
#define UB_TEXT_HEAP_BYTES (24u << 20)
_Static_assert(UB_UF_FILE_MAX <= UB_TEXT_HEAP_BYTES, "the engine accepts max_font_bytes only up to its heap");
static inline void ub_text_limits(struct ub_st_limits *lim) {
 memset(lim, 0, sizeof *lim);
 lim->size = sizeof *lim;
 lim->heap_bytes = UB_TEXT_HEAP_BYTES;
 lim->max_file_bytes = UB_TEXT_MAX_FILE;
 lim->max_font_bytes = UB_UF_FILE_MAX;
}
#endif
