/* The stock scroll indicator for a Helper list that holds more rows than it shows: libctk's
 * CTK_vscrollbar, shared by apl_dispsrv's pages (menu payload) and apl_setting's submenu
 * (settings payload). With Helper's modules, each process's UI thread only.
 *
 * CTK_vscrollbar draws an arrow at both ends, never hidden: the up arrow lit (state 2, the
 * style's PRELIGHT colour) while lower < value, the down arrow while value + page_size <
 * upper, else grey (state 0). libctk keeps the arrows current only for the adjustment the bar
 * was made with: CTK_vscrollbar_new (libctk 0x29aeec28, 1.82 and 1.85) connects its arrow
 * update (0x29aeead5) to that adjustment's "changed" and "value_changed" and runs it once. A
 * replaced adjustment (gtk_range_set_adjustment) is never watched, its arrows stay as they
 * were drawn. So a bar keeps the adjustment it was made with; ui_vscroll_set writes its fields
 * and emits "changed" once, as apl_dispsrv's own navigator bar does (0xe6a74, 1.82 and
 * 1.85). The styles: *_ScrA_18 -> scroll_A, *_ScrB_18 -> scroll_B (apl_ds_style.rc,
 * apl_set_style.rc, class CTK_VScrollbar). */
#ifndef UB_UI_VSCROLL_H
#define UB_UI_VSCROLL_H

#pragma GCC visibility push(hidden)
/* A bar put into the fixed container at x, y (w x h), named for its style, hidden until
 * ui_vscroll_set shows it; 0 when GTK or CTK could not make it (nothing is put then). */
void *ui_vscroll_new(void *fixed,const char *name,int x,int y,int w,int h);
/* The list shows rows first .. first+view-1 of total. total <= view: the bar is hidden (nothing
 * to scroll). Otherwise its own adjustment holds lower 0, upper total, value first, step 1,
 * page increment and page size view, "changed" is emitted when any of them changed, and the bar
 * is shown. first is the caller's, already within 0 .. total-view. sb 0: nothing. */
void ui_vscroll_set(void *sb,unsigned int first,unsigned int total,unsigned int view);
#pragma GCC visibility pop
#endif
