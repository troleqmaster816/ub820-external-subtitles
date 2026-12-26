/* premain_loader_test's probe of features/subtitles/present/davex_x_late.h inside apl_meda_dvdv under qemu, with
 * the player's own libraries and the player's start-up environment (LD_BIND_NOW=1 from startrc): preloaded, its
 * constructor fills the late X table exactly as the DVD engine's presenter does at set-up, prints whether every entry
 * is the library's own symbol (dladdr names the library) or the closed table's, then opens the presenter's display
 * (":0.9") through the table against the test's stand-in server (tests/fixtures/x_mock_server.py) and prints the
 * root window libX11 reports for it (the closed table never connects). Then it exits before the program's main. */
#define _GNU_SOURCE
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
int ub_log_line(const char *channel, const char *fmt, ...) {
 va_list a;
 va_start(a, fmt); printf("XLATE log %s: ", channel); vprintf(fmt, a); printf("\n"); va_end(a);
 return 0;
}
#include "features/subtitles/present/davex_x_late.h"
static int from(const void *f, const char *lib) {
 Dl_info i;
 return f && dladdr(f, &i) && i.dli_fname && strstr(i.dli_fname, lib);
}
__attribute__((constructor)) static void xlate_probe(void) {
 const struct ub_dvx_x *x = &ub_dvx_x_firmware;
 const void *x11[] = {(const void *)x->x_open, (const void *)x->x_root, (const void *)x->x_create, (const void *)x->x_map,
                      (const void *)x->x_unmap, (const void *)x->x_destroy, (const void *)x->x_sync, (const void *)x->x_close,
                      (const void *)x->x_handler, (const void *)x->x_flush};
 const void *dx[] = {(const void *)x->x_layer, (const void *)x->x_buffer, (const void *)x->x_update};
 unsigned i, bad = 0;
 for (i = 0; i < sizeof x11 / sizeof *x11; i++) bad += !from(x11[i], "libX11");
 for (i = 0; i < sizeof dx / sizeof *dx; i++) bad += !from(dx[i], "libXdavex");
 bad += !from((const void *)x->ucdd_map, "libucdd") + !from((const void *)x->ucdd_info, "libucdd") + !from((const void *)x->ucdd_unmap, "libucdd");
 bad += x->buffer(0x80001000u) != (uint8_t *)(uintptr_t)0x80001000u || x->buffer(0x1000u) != 0;
 printf("XLATE %s (%u entries not the library's)\n", bad ? "FAIL" : "PASS", bad);
 {
  /* the presenter's own call (davex_screen.h ub_dvx_win_open): screen 9 of display 0; the stand-in server's root
   * window of screen 9 is 0x109 */
  void *d = x->x_open(":0.9");
  unsigned long root = d ? x->x_root(d) : 0;
  printf("XOPEN %s root=0x%lx\n", d && root == 0x109 ? "PASS" : "FAIL", root);
  bad += !d || root != 0x109;
  if (d) x->x_close(d);
 }
 fflush(stdout);
 _exit(bad ? 3 : 0);
}
