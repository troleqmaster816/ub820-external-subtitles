/* GTK and libctk as the dark-menus apply (platform/ui/theme.c steps 1-2, hosts/dispsrv/dark.c steps 4-5)
 * meets them, for the menu payload's tests: GTK's sheet calls recorded (a re-parse takes the file when it is
 * newer than what GTK recorded, as gtk_rc_reparse_all 0x299d3a78 does), and a window tree the test builds:
 * each fake widget starts with a class pointer whose first word is its type, as a GtkObject does, and keeps
 * libctk's disabled flags at their offsets (button +0x4c, selector +0x48). Type ids: a fixture that walks a
 * tree returns DF_BUTTON from CTK_button_get_type and DF_CONTAINER from gtk_container_get_type
 * (menu_fixture.h); fixtures that build no tree see an empty toplevel list. Include once, after the code
 * under test. */
#ifndef UB_TEST_DARK_FAKE_H
#define UB_TEST_DARK_FAKE_H
#include "tests/platform/ui/skins_fake.h"
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

enum { DF_WINDOW = 11, DF_FIXED, DF_BUTTON, DF_SELECTOR, DF_LABEL, DF_CONTAINER = 100 };
struct df_widget { union { const GType *klass; unsigned char bytes[0x60]; } u; struct df_widget *child[4]; unsigned children; GType type; };
#define DF_FLAG(w, off) (*(int *)(void *)((w)->u.bytes + (off)))
static struct df_widget *df_top[4];
static unsigned df_tops;
/* what the apply did: sheet calls, re-styled windows, re-fetched disables (button, selector), redraws */
static struct { unsigned parses, reparses, reset, refetch_button, refetch_selector, drawn, flushed; int reparse_result; time_t recorded; char parsed[96]; } df;
static void df_reset(void) { memset(&df, 0, sizeof df); df.reparse_result = 1; df_tops = 0; }
static struct df_widget *df_make(struct df_widget *w, GType type, struct df_widget *parent) {
 memset(w, 0, sizeof *w); w->type = type; w->u.klass = &w->type;
 if (parent) parent->child[parent->children++] = w;
 return w;
}
static struct glist df_cells[4], df_copy[4];
GList *gtk_container_get_toplevels(void) {
 for (unsigned i = 0; i < df_tops; i++) { df_cells[i].data = df_top[i]; df_cells[i].next = i + 1 < df_tops ? &df_cells[i + 1] : 0; df_cells[i].prev = 0; }
 return df_tops ? &df_cells[0] : 0;
}
GList *g_list_copy(GList *l) {
 unsigned n = 0; struct glist *h = 0, *t = 0;
 for (; l && n < 4; l = l->next, n++) { df_copy[n] = *l; df_copy[n].next = 0; if (t) t->next = &df_copy[n]; else h = &df_copy[n]; t = &df_copy[n]; }
 return h;
}
void g_list_free(GList *l) { (void)l; }
int gtk_type_is_a(GType t, GType of) { return t == of || (of == DF_CONTAINER && (t == DF_WINDOW || t == DF_FIXED || t == DF_SELECTOR)); }
GType CTK_selector_get_type(void) { return DF_SELECTOR; }
void gtk_widget_reset_rc_styles(Widget w) { (void)w; df.reset++; }
void gtk_widget_queue_draw(Widget w) { (void)w; df.drawn++; }
void gdk_flush(void) { df.flushed++; }
void gtk_container_forall(Widget w, void (*fn)(Widget, void *), void *d) { struct df_widget *x = w; for (unsigned i = 0; i < x->children; i++) fn(x->child[i], d); }
void CTK_button_set_state_disable(Widget w, int on) { struct df_widget *x = w; if (on && !DF_FLAG(x, 0x4c)) df.refetch_button++; DF_FLAG(x, 0x4c) = on; }
void CTK_selector_set_state_disable(Widget w, int on) { struct df_widget *x = w; if (on && !DF_FLAG(x, 0x48)) df.refetch_selector++; DF_FLAG(x, 0x48) = on; }
void gtk_rc_parse(const char *p) { struct stat s; df.parses++; snprintf(df.parsed, sizeof df.parsed, "%s", p); df.recorded = stat(p, &s) ? 0 : s.st_mtime; }
int gtk_rc_reparse_all(void) {
 struct stat s; df.reparses++;
 if (!df.reparse_result || stat(df.parsed, &s) || s.st_mtime <= df.recorded) return 0;
 df.recorded = s.st_mtime; return 1;
}
#endif
