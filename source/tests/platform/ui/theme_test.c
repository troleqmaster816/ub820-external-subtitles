/* The dark-menus sheet (platform/ui/theme.c) on the host:
 *   rules     one table: a stock style in, the overlay's lines for it out (or none, or refused)
 *   write     the file's mtime is past the current file's even when that one is in the future
 *   apply     GTK's side recorded: the first apply registers an EMPTY file and only then writes the target
 *             (newer than what GTK recorded); a re-parse that takes nothing changes nothing and puts the
 *             file back; a later apply does not register again */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <errno.h>
static int inject, interrupted, last_fd;
static ssize_t sheet_read(int fd, void *p, size_t n) {
 last_fd=fd;
 if (interrupted) { interrupted=0; errno=EINTR; return -1; }
 if (inject && --inject == 0) { errno=EIO; return -1; }
 return read(fd,p,inject?12:n);
}
#define read sheet_read
#include "platform/ui/theme.c"
#undef read
#define UB_CASE_TEST "theme_test"
#include "tests/ub_test_case.h"
static int failures;
#define CHECK(x) do { if (!(x)) { failures++; printf("FAIL theme_test: case %s: %d %s\n", ub_case_now, __LINE__, #x); if (getenv("UB820_TEST_FAILFAST")) exit(1); } } while (0)

#define HEAD "# UB820 Helper dark menus: generated on the player from the stock style sheet; parsed after it\n"
static const struct { const char *in, *out; } rows[] = {   /* out: the lines after the header; 0: refused */
 { "style \"a\"\n{\n  bg[NORMAL] = \"#D0D0D0\"\n}\n", "style \"a\"\n{\n  bg[NORMAL] = \"#525252\"\n}\n" },  /* 0x28+(0xD0-0x28)/4 */
 { "style \"a\"\n{\n  bg[NORMAL] = \"#202020\"\n}\n", "" },                                       /* L <= 0x28 kept */
 { "style \"a\"\n{\n  bg[PRELIGHT] = \"#C0C0C0\"\n  base[SELECTED] = \"#C0C0C0\"\n}\n", "" },        /* focus colours kept */
 { "style \"a\"\n{\n  bg[NORMAL] = \"#FFC239\"\n}\n", "" },                                       /* coloured kept */
 { "style \"a\"\n{\n  fg[NORMAL] = \"#808080\"\n  text[INSENSITIVE] = \"#000000\"\n}\n",
   "style \"a\"\n{\n  fg[NORMAL] = \"#A2A2A2\"\n  text[INSENSITIVE] = \"#E2E2E2\"\n}\n" },          /* dark text up to L 0x80 */
 { "style \"a\"\n{\n  fg[NORMAL] = \"#909090\"\n  fg[PRELIGHT] = \"#000000\"\n}\n", "" },          /* mid grey, focus text kept */
 { "style \"a\"\n{\n  fg[NORMAL] = \"#FFFFFF\"\n}\n", "style \"a\"\n{\n  fg[NORMAL] = \"#E2E2E2\"\n}\n" },
 { "style \"a\"\n{\n  bg[NORMAL] = \"#3060C0\"\n  fg[NORMAL] = \"#000000\"\n}\n", "" },            /* text on a coloured bg kept */
 { "style \"a\"\n{\n  bg[NORMAL] = \"#FFFFFF\"\n}\nstyle \"b\"\n{\n}\nstyle \"a\"\n{\n  bg[NORMAL] = \"#A8A8A8\"\n}\n",
   "style \"a\"\n{\n  bg[NORMAL] = \"#484848\"\n}\n" },                                            /* one style, its last value */
 { "style \"a\"\r\n{\n}\n", 0 },                                                                    /* CR */
};
static void rules(void) {
 static char out[UB_THEME_OVERLAY_MAX], want[4096], line[400];
 static const char nul[] = "style \"a\"\n{\n  bg[NORMAL] = \"#D0D0D0\"\0\n}\n";
 CHECK(ub_theme_overlay(nul, sizeof nul - 1, out, sizeof out) == 0);                    /* a NUL */
 for (unsigned i = 0; i < sizeof rows / sizeof *rows; i++) {
  size_t n = ub_theme_overlay(rows[i].in, strlen(rows[i].in), out, sizeof out);
  if (!rows[i].out) { CHECK(n == 0); continue; }
  snprintf(want, sizeof want, HEAD "%s", rows[i].out);
  if (!*rows[i].out) snprintf(want, sizeof want, HEAD);
  CHECK(n == strlen(want) && !memcmp(out, want, n));
  if (n != strlen(want) || memcmp(out, want, n)) printf("row %u: %.*s\n", i, (int)n, out);
 }
 memset(line, 'x', sizeof line - 1); line[sizeof line - 1] = 0;
 CHECK(ub_theme_overlay(line, strlen(line), out, sizeof out) == 0);                     /* a line too long */
 CHECK(ub_theme_overlay(rows[0].in, strlen(rows[0].in), out, sizeof HEAD + 8) == 0);    /* the overlay does not fit */
}
static char dir[64], path[96];
static void write_case(void) {
 struct stat s; struct timespec t[2];
 CHECK(!ub_theme_write(path, "x", 1) && !stat(path, &s));
 t[0].tv_sec = t[1].tv_sec = time(0) + 100; t[0].tv_nsec = t[1].tv_nsec = 0;
 CHECK(!utimensat(AT_FDCWD, path, t, 0));
 CHECK(!ub_theme_write(path, "yz", 2) && !stat(path, &s) && s.st_size == 2 && s.st_mtime == t[0].tv_sec + 1);
}
/* GTK's side: what was parsed and re-parsed, with the file's content and mtime each time */
static struct { char what; char text[8]; time_t mtime; } calls[8];
static unsigned ncalls; static int reparse_result = 1; static time_t recorded;
static void note(char what) { struct stat s; FILE *f = fopen(path, "r"); size_t n = 0;
 if (ncalls < 8) { calls[ncalls].what = what; if (f) { n = fread(calls[ncalls].text, 1, 7, f); fclose(f); } calls[ncalls].text[n] = 0;
  calls[ncalls].mtime = stat(path, &s) ? 0 : s.st_mtime; ncalls++; } }
void gtk_rc_parse(const char *p) { CHECK(!strcmp(p, path)); note('p'); recorded = calls[ncalls - 1].mtime; }
int gtk_rc_reparse_all(void) { note('r'); return reparse_result && calls[ncalls - 1].mtime > recorded; }   /* newer than recorded */
static void unreadable(void) {
 struct ub_theme t = {0};
 CHECK(ub_theme_apply(&t, dir, dir, 1) != 0 && !t.registered && !t.dark);
}
static void partial(void) {
 char stock[96]; struct ub_theme t={0}; snprintf(stock,sizeof stock,"%s/partial.rc",dir);
 FILE *f=fopen(stock,"w");fputs(rows[0].in,f);fclose(f);th.overlay_n=0;
 inject=2;CHECK(ub_theme_apply(&t,dir,stock,1) && !th.overlay_n && !t.registered);
 CHECK(fcntl(last_fd,F_GETFD)==-1 && errno==EBADF);
 interrupted=1;CHECK(!ub_theme_apply(&t,dir,stock,1) && strstr(th.overlay,"#525252"));
}
static void apply(void) {
 static const char sheet[] = "style \"a\"\n{\n  bg[NORMAL] = \"#D0D0D0\"\n}\n";
 char stock[96]; struct ub_theme t = { 0, 0 }; FILE *f;
 snprintf(stock, sizeof stock, "%s/stock.rc", dir); f = fopen(stock, "w"); fputs(sheet, f); fclose(f);
 unlink(path); ncalls = 0; reparse_result = 1;
 CHECK(!ub_theme_apply(&t, dir, stock, 1) && t.dark == 1 && t.registered);
 CHECK(ncalls == 2 && calls[0].what == 'p' && !calls[0].text[0] && calls[1].what == 'r' && calls[1].text[0] == '#' && calls[1].mtime > calls[0].mtime);
 ncalls = 0; reparse_result = 0;
 CHECK(ub_theme_apply(&t, dir, stock, 0) && t.dark == 1 && ncalls == 1 && calls[0].what == 'r');   /* no second register */
 { char back[8] = {0}; f = fopen(path, "r"); CHECK(f && fread(back, 1, 1, f) == 1 && back[0] == '#'); if (f) fclose(f); }   /* put back */
 ncalls = 0; reparse_result = 1;
 CHECK(!ub_theme_apply(&t, dir, stock, 0) && t.dark == 0 && ncalls == 1 && !calls[0].text[0]);
}
int main(void) {
 snprintf(dir, sizeof dir, "/tmp/ub820-theme-XXXXXX"); CHECK(mkdtemp(dir) != 0);
 snprintf(path, sizeof path, "%s/active.rc", dir);
 UB_CASE(0, rules); UB_CASE(0, write_case); UB_CASE(0, unreadable); UB_CASE(0, partial); UB_CASE(0, apply);
 if (ub_case_finish() || failures) return 1;
 printf("theme_test passed (%u cases)\n", ub_case_count);
 return 0;
}
