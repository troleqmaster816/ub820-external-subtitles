/* Dark menus: the th.overlay sheet and its file (theme.h). UI thread of each process only (one static table).
 *
 * The rule, one table for every style (no per-style list):
 *   neutral grey: |R-G| <= 8 and |G-B| <= 8; a coloured field (the yellow focus, blue, red) is never touched;
 *   bg and base in every state but PRELIGHT and SELECTED (the focus colours): L <= 0x28 kept, else
 *     L' = 0x28 + (L - 0x28) / 4 (monotonic, so the stock order of greys survives);
 *   fg and text in NORMAL and INSENSITIVE, on a style whose own bg[NORMAL] is neutral or absent: dark text
 *     (L <= 0x80) becomes light, L' = 0xE2 - L / 2, and white (L >= 0xF0) becomes 0xE2; PRELIGHT and
 *     SELECTED text (on the yellow focus) is kept.
 * L is (R + G + B) / 3 and the new colour is grey L'. A field is written only when L' differs from L.
 * Fields are read as GTK reads them inside a style block: `fg[STATE] = "#RRGGBB"`; a style named twice
 * is one style (GTK amends it, 0x299d4a30), its fields the last value of each, in first-seen order. */
#include "platform/ui/theme.h"
#include "platform/os/linux44.h"
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define LINE_MAX_BYTES 256u
#define NAME_MAX_BYTES 64u
#define STYLES 256u
enum { K_FG, K_BG, K_TEXT, K_BASE, KINDS };
enum { S_NORMAL, S_ACTIVE, S_PRELIGHT, S_SELECTED, S_INSENSITIVE, STATES };
#define FIELDS (KINDS * STATES)
static const char *const kind_word[KINDS] = { "fg", "bg", "text", "base" };
static const char *const state_word[STATES] = { "NORMAL", "ACTIVE", "PRELIGHT", "SELECTED", "INSENSITIVE" };
struct style { char name[NAME_MAX_BYTES]; uint32_t col[FIELDS], have; unsigned char order[FIELDS], fields; };
/* The generator's one context (UI thread): the parsed sheet, and the th.overlay made from it once per process
 * (the FHD and QHD sheets give the same th.overlay). */
static struct { struct style st[STYLES]; char overlay[UB_THEME_OVERLAY_MAX]; size_t overlay_n; } th;

static const char *th_skip(const char *p, const char *e) { while (p < e && (*p == ' ' || *p == '\t')) p++; return p; }
/* p at a word: its length when it is w, else 0 */
static size_t th_word_is(const char *p, const char *e, const char *w) { size_t n = strlen(w); return (size_t)(e - p) >= n && !memcmp(p, w, n) ? n : 0; }
static int th_hex(int c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; }
/* `style "name"`: 1 with the name copied, 0 not such a line, -1 a name too long */
static int th_style_line(const char *p, const char *e, char *name) {
 const char *q; size_t n;
 p = th_skip(p, e);
 if (!(n = th_word_is(p, e, "style")) || p + n >= e || (p[n] != ' ' && p[n] != '\t')) return 0;
 p = th_skip(p + n, e);
 if (p >= e || *p != '"') return 0;
 for (q = ++p; q < e && *q != '"'; q++) {}
 if (q >= e) return 0;
 if ((size_t)(q - p) >= NAME_MAX_BYTES) return -1;
 memcpy(name, p, (size_t)(q - p)); name[q - p] = 0;
 return 1;
}
/* `kind[STATE] = "#RRGGBB"`: the field index and colour, or -1 */
static int th_field_line(const char *p, const char *e, uint32_t *col) {
 int k, s, i;
 size_t n = 0;
 p = th_skip(p, e);
 for (k = 0; k < KINDS && !(n = th_word_is(p, e, kind_word[k])); k++) {}
 if (k == KINDS || p + n >= e || p[n] != '[') return -1;
 p += n + 1;
 for (s = 0; s < STATES && !((n = th_word_is(p, e, state_word[s])) && p + n < e && p[n] == ']'); s++) {}
 if (s == STATES) return -1;
 p = th_skip(p + n + 1, e);
 if (p >= e || *p != '=') return -1;
 p = th_skip(p + 1, e);
 if (e - p < 9 || p[0] != '"' || p[1] != '#' || p[8] != '"') return -1;
 for (*col = 0, i = 2; i < 8; i++) { int h = th_hex(p[i]); if (h < 0) return -1; *col = *col << 4 | (uint32_t)h; }
 return k * STATES + s;
}
static int th_neutral(uint32_t c) { int r = (int)(c >> 16), g = (int)(c >> 8 & 0xff), b = (int)(c & 0xff); return (r > g ? r - g : g - r) <= 8 && (g > b ? g - b : b - g) <= 8; }
static unsigned th_level(uint32_t c) { return ((c >> 16) + (c >> 8 & 0xff) + (c & 0xff)) / 3u; }
/* field index = kind * STATES + state; split by comparison (a division would need libgcc's helper, which the
 * payloads do not import) */
static unsigned th_kind(unsigned f) { return f >= 3u * STATES ? 3u : f >= 2u * STATES ? 2u : f >= STATES ? 1u : 0u; }
static unsigned th_state(unsigned f) { return f - th_kind(f) * STATES; }
/* the field's new grey level, or -1 when the rule leaves it */
static int th_rule(const struct style *s, unsigned f) {
 unsigned kind = th_kind(f), state = th_state(f);
 unsigned L = th_level(s->col[f]), bg = K_BG * STATES + S_NORMAL;
 int own_bg_neutral = !(s->have >> bg & 1u) || th_neutral(s->col[bg]);
 if (!th_neutral(s->col[f])) return -1;
 if ((kind == K_BG || kind == K_BASE) && state != S_PRELIGHT && state != S_SELECTED) return L <= 0x28 ? (int)L : (int)(0x28 + (L - 0x28) / 4);
 if ((kind == K_FG || kind == K_TEXT) && (state == S_NORMAL || state == S_INSENSITIVE) && own_bg_neutral) {
  if (L >= 0xF0) return 0xE2;
  return L <= 0x80 ? (int)(0xE2 - L / 2) : (int)L;
 }
 return -1;
}
__attribute__((format(printf, 4, 5))) static int th_put(char *out, size_t cap, size_t *at, const char *fmt, ...) {
 va_list a; int n;
 if (*at >= cap) return -1;
 va_start(a, fmt); n = vsnprintf(out + *at, cap - *at, fmt, a); va_end(a);
 if (n < 0 || (size_t)n >= cap - *at) return -1;
 *at += (size_t)n;
 return 0;
}
size_t ub_theme_overlay(const char *rc, size_t n, char *out, size_t cap) {
 const char *p = rc, *e = rc + n;
 unsigned styles = 0, cur = STYLES;
 size_t at = 0;
 if (!rc || !out || memchr(rc, 0, n) || memchr(rc, '\r', n)) return 0;
 while (p < e) {
  const char *le = memchr(p, '\n', (size_t)(e - p));
  char name[NAME_MAX_BYTES];
  uint32_t col;
  int r, f;
  if (!le) le = e;
  if ((size_t)(le - p) >= LINE_MAX_BYTES) return 0;
  if ((r = th_style_line(p, le, name)) < 0) return 0;
  if (r) {
   for (cur = 0; cur < styles && strcmp(th.st[cur].name, name); cur++) {}
   if (cur == styles) {
    if (styles == STYLES) return 0;
    static const struct style empty;
    th.st[cur] = empty; memcpy(th.st[cur].name, name, sizeof name); styles++;
   }
  } else if (cur < styles && (f = th_field_line(p, le, &col)) >= 0) {
   struct style *s = &th.st[cur];
   if (!(s->have >> f & 1u)) { s->order[s->fields++] = (unsigned char)f; s->have |= 1u << f; }
   s->col[f] = col;
  }
  p = le < e ? le + 1 : e;
 }
 if (th_put(out, cap, &at, "# UB820 Helper dark menus: generated on the player from the stock style sheet; parsed after it")) return 0;
 for (cur = 0; cur < styles; cur++) {
  const struct style *s = &th.st[cur];
  int open = 0;
  for (unsigned i = 0; i < s->fields; i++) {
   unsigned f = s->order[i];
   int L = th_rule(s, f);
   if (L < 0 || (unsigned)L == th_level(s->col[f])) continue;
   if (!open && th_put(out, cap, &at, "\nstyle \"%s\"\n{", s->name)) return 0;
   open = 1;
   if (th_put(out, cap, &at, "\n  %s[%s] = \"#%02X%02X%02X\"", kind_word[th_kind(f)], state_word[th_state(f)], L, L, L)) return 0;
  }
  if (open && th_put(out, cap, &at, "\n}")) return 0;
 }
 if (th_put(out, cap, &at, "\n")) return 0;
 return at;
}
int ub_theme_write(const char *path, const char *text, size_t n) {
 char tmp[160];
 struct ub_kstat64 cur;
 struct ub_ktime32 now, t[2];
 int fd, ok;
 if (snprintf(tmp, sizeof tmp, "%s.tmp", path) >= (int)sizeof tmp || ub_k_clock_gettime(0 /* CLOCK_REALTIME */, &now)) return -1;
 if (!ub_k_stat(path, &cur) && (int32_t)cur.mtime >= now.sec) now.sec = (int32_t)cur.mtime + 1;   /* the file's own time, not memory */
 fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
 if (fd < 0) return -1;
 ssize_t written;
 do written = write(fd, text, n); while (written < 0 && errno == EINTR);
 ok = written >= 0 && (size_t)written == n;
 t[0].sec = t[1].sec = now.sec; t[0].nsec = t[1].nsec = 0;
 ok = ok && !ub_k_futimens(fd, t);
 if (close(fd) || !ok || rename(tmp, path)) { unlink(tmp); return -1; }
 return 0;
}

/* ---- the sheet in GTK (steps 1 and 2 of the apply, both processes) ---------------------------------- */
extern void gtk_rc_parse(const char *);
extern int gtk_rc_reparse_all(void);
static int th_make_overlay(const char *stock) {
 static char rc[UB_THEME_RC_MAX];
 ssize_t got = 0;
 size_t n = 0;
 int fd;
 if (th.overlay_n) return 0;
 if ((fd = open(stock, O_RDONLY | O_CLOEXEC)) < 0) return -1;
 while (n < sizeof rc) {
  got = read(fd, rc + n, sizeof rc - n);
  if (got < 0 && errno == EINTR) continue;
  if (got <= 0) break;
  n += (size_t)got;
 }
 if (close(fd) || !n || n == sizeof rc || got < 0) return -1;   /* a read error, or a sheet larger than any stock one */
 th.overlay_n = ub_theme_overlay(rc, n, th.overlay, sizeof th.overlay);
 return th.overlay_n ? 0 : -1;
}
int ub_theme_apply(struct ub_theme *t, const char *dir, const char *stock, int dark) {
 char path[128];
 if (snprintf(path, sizeof path, "%s/active.rc", dir) >= (int)sizeof path) return -1;
 if (dark && th_make_overlay(stock)) return -1;
 if (mkdir(dir, 0700) && errno != EEXIST) return -1;
 if (!t->registered) {   /* GTK records the empty file's mtime T0; the target below is written at T0 + 1 or later */
  if (ub_theme_write(path, "", 0)) return -1;
  gtk_rc_parse(path);
  t->registered = 1;
 }
 if (ub_theme_write(path, dark ? th.overlay : "", dark ? th.overlay_n : 0)) return -1;
 if (!gtk_rc_reparse_all()) {   /* GTK took nothing: the file goes back to what GTK holds, nothing else changes */
  (void)ub_theme_write(path, t->dark ? th.overlay : "", t->dark ? th.overlay_n : 0);
  return -1;
 }
 t->dark = dark;
 return 0;
}
