/* Helper's startup subtitle settings. The hint supplies position and size. At Open, the BD host
 * writes size to play_dat and preserves native position. The DVD host keeps both in memory.
 * TEXT receives Classic's font_percent and bottom_align in the handoff.
 * Included after engage_core.h and ub.h. No firmware-file writes.
 */
#ifndef UB_DISC_STYLE_H
#define UB_DISC_STYLE_H
/* Values come from the module options (sub/modules.cfg [external_subtitles],
 * or the older sub/disc_style.cfg keys). */
/* size: play_dat byte 2 (0 Normal, 1 Small, 2 Large). */
struct ub_disc_style { int font_percent, position, bottom_align, size; };
static struct ub_disc_style disc_style = {122,-8,1,0};

#endif
