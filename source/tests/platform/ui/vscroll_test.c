/* The scroll indicator (platform/ui/vscroll.c) on libgtk's and libctk's model (vscroll_fake.h):
 *   made        ui_vscroll_new puts a named bar where it is asked, hidden; no fixed or no adjustment: 0
 *   fits        total <= view hides the bar and touches nothing (no field written, nothing emitted)
 *   fields      the bar's own adjustment holds lower 0, upper total, value first, step 1, page
 *               increment and page size view; the adjustment is the one it was made with
 *   one_changed one "changed" per new set of values, none for the same values again
 *   arrows      the arrows libctk draws from the creation adjustment: top (down lit), middle (both),
 *               end (up lit); back to fitting hides the bar
 *   no_bar      sb 0 (CTK could not make it): nothing happens */
#include <stdio.h>
#include <stdlib.h>
#include "platform/ui/vscroll.c"
#include "tests/platform/ui/vscroll_fake.h"
#define UB_CASE_TEST "vscroll_test"
#include "tests/ub_test_case.h"

static int failures;
#define CHECK(x) do { if (!(x)) { failures++; printf("FAIL vscroll_test: case %s: %d %s\n", ub_case_now, __LINE__, #x); if (getenv("UB820_TEST_FAILFAST")) exit(1); } } while (0)

/* GTK's widgets as the code calls them: one fixed, bars from a small pool, what was put where */
struct widget { char name[64]; int x, y, w, h, put_x, put_y; void *parent; };
static struct widget pool[8], fixed;
static unsigned used;
static int no_adjustment, no_bar;
static struct widget *W(void *w) { CHECK((struct widget *)w == &fixed || ((struct widget *)w >= pool && (struct widget *)w < pool + 8)); return w; }
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-parameter"
GType gtk_fixed_get_type(void) { return 7; }
void *gtk_type_check_object_cast(void *w, GType t) { CHECK(t == 7 && w == &fixed); return w; }
void *gtk_adjustment_new(float v, float lo, float hi, float st, float pg, float sz) { return no_adjustment ? 0 : vs_adjustment(v, lo, hi, st, pg, sz); }
void *CTK_vscrollbar_new(void *adj) { if (no_bar) return 0; CHECK(used < 8); return vs_made(&pool[used++], adj); }
void gtk_widget_set_name(void *w, const char *n) { snprintf(W(w)->name, sizeof W(w)->name, "%s", n); }
void gtk_widget_show(void *w) { W(w); vs_visible(w, 1); }
void gtk_widget_hide(void *w) { W(w); vs_visible(w, 0); }
void gtk_widget_set_usize(void *w, int a, int b) { W(w)->w = a; W(w)->h = b; }
void gtk_widget_set_uposition(void *w, int a, int b) { W(w)->x = a; W(w)->y = b; }
void gtk_fixed_put(void *f, void *w, int x, int y) { W(f); W(w)->parent = f; W(w)->put_x = x; W(w)->put_y = y; }
#pragma GCC diagnostic pop

static void *bar;
static void fresh(void) { vs_reset(); memset(pool, 0, sizeof pool); used = 0; no_adjustment = no_bar = 0; bar = ui_vscroll_new(&fixed, "x_scroll_ScrA_18", 624, 66, 12, 336); }

static void made(void) {
 struct widget *w;
 fresh(); CHECK(bar); w = bar;
 CHECK(!strcmp(w->name, "x_scroll_ScrA_18") && w->parent == &fixed && w->put_x == 624 && w->put_y == 66 && w->x == 624 && w->y == 66 && w->w == 12 && w->h == 336);
 CHECK(!vs_bar(bar)->shown && !vs_changed);
 vs_reset(); no_adjustment = 1; CHECK(!ui_vscroll_new(&fixed, "a", 0, 0, 1, 1) && used == 1);
 no_adjustment = 0; no_bar = 1; CHECK(!ui_vscroll_new(&fixed, "b", 0, 0, 1, 1));
 no_bar = 0; CHECK(!ui_vscroll_new(0, "c", 0, 0, 1, 1) && used == 1);
}
static void fits(void) {
 float before[10];
 fresh(); memcpy(before, vs_bar(bar)->range, sizeof before);
 ui_vscroll_set(bar, 0, 10, 10); CHECK(!vs_bar(bar)->shown);
 ui_vscroll_set(bar, 0, 3, 10); CHECK(!vs_bar(bar)->shown);
 ui_vscroll_set(bar, 0, 0, 10); CHECK(!vs_bar(bar)->shown);
 CHECK(!vs_changed && !memcmp(before, vs_bar(bar)->range, sizeof before));
}
static void fields(void) {
 float *own;
 fresh(); own = vs_bar(bar)->range;
 ui_vscroll_set(bar, 2, 12, 10);
 CHECK(vs_bar(bar)->shown && vs_bar(bar)->range == own && vs_bar(bar)->watched == own);
 CHECK(vs_field(bar, 4) == 0.0f && vs_field(bar, 5) == 12.0f && vs_field(bar, 6) == 2.0f);
 CHECK(vs_field(bar, 7) == 1.0f && vs_field(bar, 8) == 10.0f && vs_field(bar, 9) == 10.0f);
 ui_vscroll_set(bar, 1, 11, 9);
 CHECK(vs_bar(bar)->range == own && vs_field(bar, 5) == 11.0f && vs_field(bar, 6) == 1.0f && vs_field(bar, 8) == 9.0f && vs_field(bar, 9) == 9.0f);
 CHECK(vs_adjs == 1);   /* never another adjustment */
}
static void one_changed(void) {
 fresh();
 ui_vscroll_set(bar, 0, 11, 10); CHECK(vs_changed == 1 && !vs_value_changed);
 ui_vscroll_set(bar, 0, 11, 10); CHECK(vs_changed == 1 && vs_bar(bar)->shown);   /* the same values: nothing to tell */
 ui_vscroll_set(bar, 1, 11, 10); CHECK(vs_changed == 2);
 ui_vscroll_set(bar, 1, 12, 10); CHECK(vs_changed == 3);
}
static void arrows(void) {
 struct vs_bar *b;
 fresh(); b = vs_bar(bar);
 ui_vscroll_set(bar, 0, 12, 10); CHECK(b->shown && !b->up && b->down);    /* top */
 ui_vscroll_set(bar, 1, 12, 10); CHECK(b->shown && b->up && b->down);     /* middle */
 ui_vscroll_set(bar, 2, 12, 10); CHECK(b->shown && b->up && !b->down);    /* end */
 ui_vscroll_set(bar, 0, 12, 10); CHECK(!b->up && b->down);                /* back to the top */
 ui_vscroll_set(bar, 0, 9, 10); CHECK(!b->shown);                         /* fits again */
 ui_vscroll_set(bar, 160 - 10, 160, 10); CHECK(b->shown && b->up && !b->down);   /* a long log at its end */
}
static void no_bar_set(void) {
 fresh(); ui_vscroll_set(0, 3, 20, 10); CHECK(!vs_changed && !vs_bar(bar)->shown);
}
int main(void) {
 UB_CASE(0, made); UB_CASE(0, fits); UB_CASE(0, fields); UB_CASE(0, one_changed); UB_CASE(0, arrows); UB_CASE(0, no_bar_set);
 if (ub_case_finish() || failures) return 1;
 printf("vscroll_test passed (%u cases)\n", ub_case_count);
 return 0;
}
