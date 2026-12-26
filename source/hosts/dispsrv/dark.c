/* Dark menus in apl_dispsrv (with Helper's modules; the option ui.dark_menus, SYSTEM option 12, read from
 * engage's topic). The look changes only at a moment no window of the old look can stand next to one of the
 * new: no OPTIONS window exists, Helper's overlay slot is empty, and Helper's page and value list are gone.
 * Until then the change waits; the menu timer checks every tick (UI thread).
 *
 * Stock 1.82 = 1.85: every OPTIONS window lives in one of 36 slots of the OPTIONS context (ctx(0x27) +0x400
 * .. +0x48c), all destroyed and zeroed when OPTIONS ends (0x188a18, 0x1889cc). The apply, in one tick:
 *   1-2  the sheet (platform/ui/theme.h ub_theme_apply): GTK re-parses the stock sheet and ours, clearing
 *        every rc style and the realized-style cache (gtk_rc_reparse_all 0x299d3a78);
 *   3    the prepared skin group and picture lookup (stock 1.82/1.85 0x1b7ef0), then
 *   4    every window GTK keeps (gtk_container_get_toplevels, the list gtk_window_init registers each window
 *        in) gets its rc styles again (gtk_widget_reset_rc_styles 0x299fa61c, recursive); a disabled CTK
 *        button or selector holds a user style that reset skips (0x299fa598 re-styles only widgets with
 *        GTK_RC_STYLE), so the stock disable calls fetch it again from the new sheet (libctk 0x29add918
 *        button, flag [w+0x4c]; 0x29ae1df0 selector, flag [w+0x48]); then a redraw of each window
 *        (a parentless window is not redrawn by the style change itself, 0x299fa2c0; gtk_widget_queue_draw
 *        0x299f5764 returns for a window that is not viewable, so only shown windows draw);
 *   5    gdk_flush.
 * A failed sheet step changes nothing and is said once; the next change of the option tries again. */
#include "hosts/dispsrv/dispsrv_internal.h"
#include "platform/ui/theme.h"
#include "platform/ui/helper_choices.h"
#include "platform/log/log.h"

#ifndef DARK_DIR
#define DARK_DIR UB_THEME_DIR "ds"
#endif
#ifndef STOCK_SHEET
/* apl_dispsrv's FHD sheet in romfs: its start-up (0x18940) parses a /tmp symlink to this one or to the QHD sheet
 * apl_ds_style_qhdbold.rc, and both give the same overlay byte for byte (1.82 and 1.85) */
#define STOCK_SHEET "/usr/dtvrec/pixmaps/apl_dispsrv/apl_ds_style.rc"
#endif
#define OPTIONS_SLOT0 0x400u
#define OPTIONS_SLOTS 36u

typedef struct glist { void *data; struct glist *next, *prev; } GList;
extern GList *gtk_container_get_toplevels(void), *g_list_copy(GList *);
extern void g_list_free(GList *);
extern void gtk_widget_reset_rc_styles(Widget), gtk_widget_queue_draw(Widget), gdk_flush(void);
extern void gtk_container_forall(Widget, void (*)(Widget, void *), void *);
extern int gtk_type_is_a(GType, GType);
extern GType CTK_selector_get_type(void);
extern void CTK_button_set_state_disable(Widget, int), CTK_selector_set_state_disable(Widget, int);

/* The process's one dark-menus state (UI thread): the sheet as GTK holds it, and the value a failed apply
 * was for (no retry until the option changes again; -1 none). */
static struct { struct ub_theme sheet; int failed; struct ub_skins skins; } dk = { .failed = -1 };

char *(*ub_original_picture)(const char *, const char *);
char *ub_hook_picture(const char *dir, const char *name) {
 return ub_original_picture(dk.sheet.dark && ub_theme_picture(name) ? DARK_DIR : dir, name);
}
const char *dark_tile(unsigned id) {
 static const char *const paths[] = { DARK_DIR "/smngbr_01_G.png", DARK_DIR "/smngbr_02_G.png",
                                      DARK_DIR "/smngbr_03_G.png", DARK_DIR "/smngbr_04_G.png" };
 return dk.sheet.dark && id < UB_THEME_TILES ? paths[id] : 0;
}

/* the option as engage states it: 1 dark, 0 light, -1 not known yet */
static int dark_wanted(void) {
 struct hm_row r;
 if (!hm_row_known(&hl.model, UB_SYS_O_DARK_MENUS, &r) || !r.avail || r.stale || r.value < 0) return -1;
 return r.value == UB_SYS_ON;
}
/* no window of the old look can stay beside the new one */
static int dark_quiet(void) {
 uint8_t *ctx = ub_get_ctx ? ub_get_ctx(0x27) : 0;
 if (ctx) for (unsigned i = 0; i < OPTIONS_SLOTS; i++) if (*(uint32_t *)(void *)(ctx + OPTIONS_SLOT0 + 4u * i)) return 0;
 return !ub_ov_busy(&ovm) && ub_ov_state(&ovm, 0, 0) == UB_OV_S_NONE && !m.window && !m.list;
}
static GType dark_type_of(Widget w) { return **(GType **)w; }   /* GtkObject's class, whose first word is its type */
/* a disabled CTK button or selector fetches its disabled style again; containers are walked whole */
static void dark_refetch(Widget w, void *unused) {
 GType t = dark_type_of(w);
 (void)unused;
 if (gtk_type_is_a(t, CTK_button_get_type())) {
  if (*(int *)(void *)((char *)w + 0x4c) == 1) { CTK_button_set_state_disable(w, 0); CTK_button_set_state_disable(w, 1); }
 } else if (gtk_type_is_a(t, CTK_selector_get_type())) {
  if (*(int *)(void *)((char *)w + 0x48) == 1) { CTK_selector_set_state_disable(w, 0); CTK_selector_set_state_disable(w, 1); }
 }
 if (gtk_type_is_a(t, gtk_container_get_type())) gtk_container_forall(w, dark_refetch, 0);
}
static unsigned dark_restyle(void) {
 unsigned count = 0;
 GList *all = g_list_copy(gtk_container_get_toplevels()), *l;   /* a copy: nothing here may change GTK's list */
 for (l = all; l; l = l->next) { count++; gtk_widget_reset_rc_styles(l->data); dark_refetch(l->data, 0); gtk_widget_queue_draw(l->data); }
 g_list_free(all);
 gdk_flush();
 return count;
}
void dark_tick(void) {
 int want = dark_wanted();
 if (want < 0 || want == dk.sheet.dark) { dk.failed = -1; return; }
 if (want == dk.failed || !dark_quiet()) return;
 if (ub_theme_switch(&dk.sheet, &dk.skins, DARK_DIR, STOCK_SHEET, want, 1)) {
  dk.failed = want;
  ub_log_line("dispsrv", "dark menus: the menus could not change to %s; they stay as they are", want ? "dark" : "light");
  return;
 }
 unsigned windows = dark_restyle();
 ub_log_line("dispsrv", "dark menus: tick %s windows=%u", want ? "on" : "off", windows);
}
int dark_state(void) { int want = dark_wanted(); return want < 0 || want == dk.sheet.dark ? DARK_IN_PLACE : want == dk.failed ? DARK_FAILED : DARK_WAITING; }
