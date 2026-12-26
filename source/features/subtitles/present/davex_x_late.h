/* The presenter's X11, Xdx and UCDD calls in a player that does not link the X stack (apl_meda_dvdv with Helper,
 * payload define UB_X_LATE): the same table davex_x.h gives apl_meda_bdplay, filled once at the presenter's set-up
 * from libraries loaded then. apl_meda_dvdv (1.82 and 1.85) imports libucdd, libmoc and librpc but no X library.
 *
 * Loading: one dlopen of the X bridge (present/x_bridge.c, which engage publishes before apl_meda_dvdv's plan
 * exists), whose DT_NEEDED is libXdavex, libXext, libX11 in apl_meda_bdplay's order. The player starts every process
 * with LD_BIND_NOW=1 (romfs/target/startrc line 7, 1.82 and 1.85), so ld-2.20 binds each dlopen at once whatever its
 * flags; libX11 needs libXdavex's org_XdxSetShmWindowBuffer and libXdavex needs libX11's xgll, neither names the
 * other, so the three loaded one by one fail in every order, and only one object that maps them together relocates.
 * Each symbol is taken from the bridge's handle: its dependency order is bdplay's, so a name resolves to the library
 * it resolves to in apl_meda_bdplay (checked inside apl_meda_dvdv under qemu with the player's own ld-2.20, libraries
 * and startrc environment, both firmware versions: premain_loader_test xlate). A failure is logged with the loader's
 * own reason and gives the table whose XOpenDisplay answers 0, so the presenter stays without a window (no subtitle
 * drawn, nothing else changes). The handle stays loaded for the process. */
#ifndef UB_DAVEX_X_LATE_H
#define UB_DAVEX_X_LATE_H
#include <dlfcn.h>
#include <pthread.h>
#include <stdint.h>
#include "features/subtitles/present/davex_screen.h"
#include "features/subtitles/engines/text_handoff.h"
#include "platform/log/log.h"
#ifdef UB_HOST_TEST
#error "davex_x_late.h binds the firmware's libraries: host tests bind fakes"
#endif
extern int UCDD_Map_Mem(uint32_t);
extern int UCDD_Get_MemInfo(uint32_t, void *);
extern int UCDD_Unmap_Mem(uint32_t);
/* Native memtrans accepts only addresses at or above 0x80000000 and maps them to themselves (davex_x.h). */
static uint8_t *ub_dvx_buffer_address(uint32_t a) { return a >= 0x80000000u ? (uint8_t *)(uintptr_t)a : 0; }
/* the closed table: no display, every other call refused */
static void *ubxl_open(const char *n) { (void)n; return 0; }
static unsigned long ubxl_root(void *d) { (void)d; return 0; }
static unsigned long ubxl_create(void *d, unsigned long p, int x, int y, unsigned w, unsigned h, unsigned b,
                                 unsigned long bc, unsigned long bg) {
 (void)d; (void)p; (void)x; (void)y; (void)w; (void)h; (void)b; (void)bc; (void)bg; return 0;
}
static int ubxl_win(void *d, unsigned long w) { (void)d; (void)w; return -1; }
static int ubxl_layer(void *d, unsigned long w, int l) { (void)d; (void)w; (void)l; return -1; }
static int ubxl_buffer(void *d, unsigned long w, int a, uint32_t b, int c, int e, int f) {
 (void)d; (void)w; (void)a; (void)b; (void)c; (void)e; (void)f; return -1;
}
static int ubxl_update(void *d, unsigned long w, void *r, int n) { (void)d; (void)w; (void)r; (void)n; return -1; }
static int ubxl_sync(void *d, int s) { (void)d; (void)s; return -1; }
static int ubxl_close(void *d) { (void)d; return -1; }
static void *ubxl_handler(void *h) { (void)h; return 0; }
static int ubxl_flush(void *d) { (void)d; return -1; }

/* The table and its one fill (the presenter's set-up, on the bootstrap). */
static struct ub_dvx_late { pthread_once_t once; struct ub_dvx_x x; } ub_dvx_late = {PTHREAD_ONCE_INIT, {0}};
static void ub_dvx_late_fill(void) {
 static const char bridge[] = UB_TEXT_DIR "/" UB_X_BRIDGE_FILE;
 static const char *const sym[13] = {"XOpenDisplay", "XDefaultRootWindow", "XCreateSimpleWindow", "XdxSetLayer",
  "XdxSetWindowBuffer", "XdxUpdateWindow", "XMapWindow", "XUnmapWindow", "XDestroyWindow", "XSync", "XCloseDisplay",
  "XSetErrorHandler", "XFlush"};
 const struct ub_dvx_x closed = {ubxl_open, ubxl_root, ubxl_create, ubxl_layer, ubxl_buffer, ubxl_update, ubxl_win,
                                 ubxl_win, ubxl_win, ubxl_sync, ubxl_close, ubxl_handler, UCDD_Map_Mem, UCDD_Get_MemInfo,
                                 UCDD_Unmap_Mem, ub_dvx_buffer_address, ubxl_flush};
 void *h, *f[13];
 const char *why;
 unsigned i;
 ub_dvx_late.x = closed;
 if (!(h = dlopen(bridge, RTLD_NOW | RTLD_GLOBAL))) {
  why = dlerror();
  ub_log_line("present", "X stack not loaded (%s: %s): no window", bridge, why ? why : "no reason given");
  return;
 }
 for (i = 0; i < 13; i++)
  if (!(f[i] = dlsym(h, sym[i]))) { ub_log_line("present", "X stack without %s: no window", sym[i]); return; }
 ub_dvx_late.x = (struct ub_dvx_x){(void *(*)(const char *))f[0], (unsigned long (*)(void *))f[1],
  (unsigned long (*)(void *, unsigned long, int, int, unsigned, unsigned, unsigned, unsigned long, unsigned long))f[2],
  (int (*)(void *, unsigned long, int))f[3], (int (*)(void *, unsigned long, int, uint32_t, int, int, int))f[4],
  (int (*)(void *, unsigned long, void *, int))f[5], (int (*)(void *, unsigned long))f[6],
  (int (*)(void *, unsigned long))f[7], (int (*)(void *, unsigned long))f[8], (int (*)(void *, int))f[9],
  (int (*)(void *))f[10], (void *(*)(void *))f[11], UCDD_Map_Mem, UCDD_Get_MemInfo, UCDD_Unmap_Mem,
  ub_dvx_buffer_address, (int (*)(void *))f[12]};
}
static const struct ub_dvx_x *ub_dvx_x_late(void) { pthread_once(&ub_dvx_late.once, ub_dvx_late_fill); return &ub_dvx_late.x; }
/* the name davex_x.h gives the table: the presenter's set-up takes its address */
#define ub_dvx_x_firmware (*ub_dvx_x_late())
#endif
