/* Dark menus: the overlay style sheet each UI process makes from its own stock sheet, the one file it
 * keeps it in, and the two steps that hand it to GTK. Linked into the UI payloads; each
 * process's UI thread only.
 *
 * GTK 1.2 (libgtk 1.82 = 1.85 code): a second sheet registered with gtk_rc_parse is re-read after the
 * first by gtk_rc_reparse_all (0x299d3a78) whenever any registered file's lstat mtime is newer than the
 * one GTK recorded, in whole seconds; a later `style "X" { ... }` amends style X field by field
 * (0x299d4a30). So the overlay names only the fields it changes, and the file's mtime is set explicitly
 * past what GTK recorded. */
#ifndef UB_UI_THEME_H
#define UB_UI_THEME_H
#include <stddef.h>
#define UB_THEME_DIR "/tmp/.ub820_theme_"
#define UB_THEME_TILES 4u
struct ub_skins { void *stock[3], *dark[2]; };
/* UI thread, no live flat widgets. Prepare before GTK, publish all slots after GTK. */
#pragma GCC visibility push(hidden)
struct ub_theme;
int ub_theme_switch(struct ub_theme *t, struct ub_skins *pool, const char *dir, const char *stock, int dark, int options);
int ub_theme_picture(const char *name);
#pragma GCC visibility pop

#define UB_THEME_RC_MAX 65536u        /* a stock sheet we read (apl_ds_style.rc 1.82: 50 KB) */
#define UB_THEME_OVERLAY_MAX 16384u   /* the overlay we write (dispsrv's 134 styles: 11 KB) */

#pragma GCC visibility push(hidden)
/* The overlay of a stock sheet: for each style, in sheet order, the neutral-grey colour fields the rule
 * changes (theme.c), as `style "name"\n{\n  bg[NORMAL] = "#RRGGBB"\n}\n`. Returns its length (a sheet
 * with nothing to change gives the header line alone), or 0 when the sheet holds a NUL or a CR, a
 * line or name longer than the parser reads, or the overlay would not fit cap. */
size_t ub_theme_overlay(const char *rc, size_t n, char *out, size_t cap);
/* Writes path (n bytes of text) through path.tmp and a rename, with its mtime set to max(now, the
 * current file's mtime + 1) from the file itself, so GTK always sees it newer than what it recorded.
 * 0, or -1 with nothing replaced. */
int ub_theme_write(const char *path, const char *text, size_t n);
/* A process's sheet: registered with GTK once (an empty dir/active.rc), dark or light as GTK holds it. */
struct ub_theme { int registered, dark; };
/* Steps 1 and 2 of the apply: dir/active.rc made the overlay of the stock sheet (dark) or empty, past
 * GTK's recorded mtime, and gtk_rc_reparse_all() (0x299d3a78) asked to take it; the first call first
 * registers an empty file with gtk_rc_parse (0x299d3488 records its mtime). 0: GTK re-parsed both sheets
 * and t->dark is dark. -1: nothing changed for GTK (the sheet unreadable or refused, a write failed, or
 * the re-parse took nothing: the file is put back) and t->dark stays. */
int ub_theme_apply(struct ub_theme *t, const char *dir, const char *stock, int dark);
#pragma GCC visibility pop
#endif
