/* libgtk's GtkAdjustment and libctk's CTK_vscrollbar as the scroll indicator (platform/ui/vscroll.c)
 * meets them, for the tests of the menu and settings payloads:
 *   - an adjustment is GtkObject's 16 bytes, then lower, upper, value, step, page increment, page
 *     size as floats (gtk_adjustment_new, libgtk 0x29997938, 1.82; 1.85 code equal);
 *   - a bar keeps the adjustment it was made with as the range's (gtk_range_get_adjustment returns
 *     it; gtk_range_set_adjustment replaces it);
 *   - libctk's arrow update (0x29aeead4, connected by CTK_vscrollbar_new 0x29aeec28 to "changed" and
 *     "value_changed" of the CREATION adjustment only, and run once there): up lit while lower <
 *     value, down lit while value + page_size < upper. A bar whose range got another adjustment keeps
 *     the arrows of the first one, as on the player.
 * The fixture makes its own bar widget and hands it to vs_made() from its CTK_vscrollbar_new, and
 * reports visibility with vs_visible() from its gtk_widget_show/hide. Include once, after the code
 * under test. */
#ifndef UB_TEST_VSCROLL_FAKE_H
#define UB_TEST_VSCROLL_FAKE_H
#include <assert.h>
#include <string.h>

#define VS_ADJS 4096u   /* reused in turn: a fixture that resets its widgets makes new bars */
#define VS_BARS 4096u
struct vs_bar { void *w; float *watched, *range; int up, down, shown, updates; };
static float vs_adj[VS_ADJS][10];
static unsigned vs_adjs, vs_nbars, vs_changed, vs_value_changed;
static struct vs_bar vs_bars[VS_BARS];

static void vs_reset(void) { memset(vs_adj, 0, sizeof vs_adj); memset(vs_bars, 0, sizeof vs_bars); vs_adjs = vs_nbars = vs_changed = vs_value_changed = 0; }
/* gtk_adjustment_new's object (the fixture's gtk_adjustment_new returns it) */
static void *vs_adjustment(float value, float lower, float upper, float step, float page, float size) {
 float *a = vs_adj[vs_adjs++ % VS_ADJS];
 a[4] = lower; a[5] = upper; a[6] = value; a[7] = step; a[8] = page; a[9] = size;
 return a;
}
static void vs_update(struct vs_bar *b) { float *a = b->watched; b->up = a[4] < a[6]; b->down = a[6] + a[9] < a[5]; b->updates++; }
static struct vs_bar *vs_find(const void *w) { unsigned i; for (i = 0; i < vs_nbars; i++) if (vs_bars[i].w == w) return &vs_bars[i]; return 0; }
/* the fixture's CTK_vscrollbar_new: its widget w becomes a bar watching adj (a widget address the
 * fixture hands out again after resetting its widgets is a new bar) */
static void *vs_made(void *w, void *adj) {
 struct vs_bar *b;
 if (!w) return 0;
 assert(adj);
 if (!(b = vs_find(w))) { assert(vs_nbars < VS_BARS); b = &vs_bars[vs_nbars++]; }
 memset(b, 0, sizeof *b);
 b->w = w; b->watched = b->range = adj;   /* not shown until gtk_widget_show */
 vs_update(b);
 return w;
}
static void vs_visible(const void *w, int on) { struct vs_bar *b = vs_find(w); if (b) b->shown = on; }
/* the bar w as the viewer sees it */
static struct vs_bar *vs_bar(const void *w) { struct vs_bar *b = vs_find(w); assert(b); return b; }
static float vs_field(const void *w, unsigned i) { return vs_bar(w)->range[i]; }

void *gtk_range_get_adjustment(void *w);
void gtk_range_set_adjustment(void *w, void *adj);
void gtk_signal_emit_by_name(void *object, const char *name, ...);
void *gtk_range_get_adjustment(void *w) { struct vs_bar *b = vs_find(w); return b ? b->range : 0; }
void gtk_range_set_adjustment(void *w, void *adj) { vs_bar(w)->range = adj; }
void gtk_signal_emit_by_name(void *object, const char *name, ...) {
 unsigned i;
 int changed = !strcmp(name, "changed"), value = !strcmp(name, "value_changed");
 assert(changed || value);
 if (changed) vs_changed++; else vs_value_changed++;
 for (i = 0; i < vs_nbars; i++) if (vs_bars[i].watched == object) vs_update(&vs_bars[i]);
}
#endif
