/* Helper's IFO open (0xef268) and size (0xd13b8) hooks as a host shared library for
 * tests/features/audio/clip_stock_test.py. That test runs stock apl_bdv's IFO readers (the playlist loader
 * 0xdaf8c -> 0xdad30 with its BACKUP retry, the clip information loader 0xd7254 -> 0xd7010) under Unicorn and
 * calls ifo_host_open where stock calls 0xef2e4 (-> 0xef268) and ifo_host_size where stock calls 0xd13b8. Stock's
 * own side of the hooks is the disc: a host folder standing for /mnt/odd, opened, read and closed as files, and
 * sized by stat() as 0xd13b8 does (VFS stat 0x1931cc: st_size, or -1). Everything between is Helper's real code
 * (audio.c, audio_hooks.c): eligibility, composition, the name block, the clip information, the size record.
 * The same library gives the test's loader_reads case Helper's FsAvRead hook (ifo_host_h6_*, at the end). */
#define _GNU_SOURCE
#include "hosts/bdv/audio.c"
#include "hosts/bdv/audio_hooks.c"
#include "hosts/bdv/audio_io.c"
/* the output query's libraries: nothing here admits a file */
uint32_t RPC_start(uint32_t id, uint32_t server, uint32_t *session) { (void)id; (void)server; (void)session; return 1; }
void RPC_end(uint32_t session) { (void)session; }
uint32_t RPC_set_APIcall_timeout(uint32_t unused, int ms) { (void)unused; (void)ms; return 1; }
uint32_t __HDMI_TxOpen(int *fd, const char *file, int line) { (void)fd; (void)file; (void)line; return 1; }
uint32_t __HDMI_TxClose(int fd, const char *file, int line) { (void)fd; (void)file; (void)line; return 1; }
uint32_t __HDMI_TxGetSinkAudioInfo(int fd, void *table, const char *file, int line) { (void)fd; (void)table; (void)file; (void)line; return 1; }
uint32_t __HDMI_TxGetSinkStatus(int fd, void *status, const char *file, int line) { (void)fd; (void)status; (void)file; (void)line; return 1; }
uint32_t EEP_read(void *buf, uint32_t len, uint32_t at) { (void)buf; (void)len; (void)at; return 1; }
#include "hosts/bdv/audio_sink.c"
#include <fcntl.h>
#include <stdio.h>
#include <sys/stat.h>

uint32_t ub_bdv_mm_open_id(void) { return 7u; }
int ub_bdv_audio_selected(void) { return 0; }   /* the stock parse runs without selection: no hold */
void ub_bdv_audio_bootstrap(void) {}
int ub_bdv_source_started(void) { return 0; }
int ub_bdv_mm_enter(enum ub_bdv_mm_kind kind) { (void)kind; return -1; }
void ub_bdv_mm_leave(void) {}
enum ub_bdv_avl ub_bdv_avl_state(void) { return UB_BDV_AVL_IDLE; }   /* a quiet player: the rebind of the read cases is admitted */
enum ub_bdv_avl ub_bdv_avl_relaxed(void) { return UB_BDV_AVL_UNKNOWN; }
int ub_bdv_avl_running(void) { return 0; }
void ub_bdv_mm_set_wedged(int on) { (void)on; }
int ub_bdv_title_clock(uint32_t *lo, uint32_t *tick) { (void)lo; (void)tick; return -1; }
volatile uint32_t *ub_precision_pce_state;
int ub_log_line(const char *channel, const char *fmt, ...) { (void)channel; (void)fmt; return 0; }

/* the change loop's answer (audio_hooks.c) for the change_loop case, 100 ms a call */
static uint64_t change_ms = 1;
static uint64_t change_now(void) { return change_ms += 100; }
uint32_t ifo_host_change(int quick, uint32_t rc) {
 static const struct ub_aud_stock clock_only = {.now_ms = change_now};
 const struct ub_aud_stock *was = aud.stock;
 aud.stock = &clock_only;
 uint32_t answer = ub_aud_change_answer(&aud, quick, rc);
 aud.stock = was;
 return answer;
}
static char disc_root[512];
static uint8_t reader[0x10420];

/* "/mnt/odd/<rest>" as the host file <root>/<rest>: 1, or 0 for any other path */
static int host_path(const char *p, char *out, size_t cap) {
 static const char mnt[] = "/mnt/odd/";
 int n;
 if (strncmp(p, mnt, sizeof mnt - 1u)) return 0;
 n = snprintf(out, cap, "%s/%s", disc_root, p + sizeof mnt - 1u);
 return n > 0 && (size_t)n < cap;
}
static int disc_open(const char *p, uint32_t mode) {
 char h[1024];
 (void)mode;
 if (!host_path(p, h, sizeof h)) { errno = ENOENT; return -1; }
 return open(h, O_RDONLY | O_CLOEXEC);
}
static int disc_read(int fd, void *b, uint32_t n) { return (int)read(fd, b, n); }
static int disc_close(int fd) { return close(fd); }
/* 0xef268 on the disc: its success path (the reader's fields as stock stores them), or 0xd (0xef1c0's code
 * for a file that is not there) */
static int disc_ifo_open(void *r, void *path, uint32_t mode) {
 int fd = disc_open(path, mode);
 if (fd < 0) return 0xd;
 ifo_install(r, path, mode, fd);
 return 0;
}
/* 0xd13b8 on the disc: the file's st_size, or -1 */
static int64_t disc_size(const char *p) {
 char h[1024];
 struct stat s;
 if (!host_path(p, h, sizeof h) || stat(h, &s)) return -1;
 return (int64_t)s.st_size;
}

/* A fresh Helper state over the disc folder root: the process's loads empty, the names below first on the disc
 * (so the IFO open hook picks first), injection on or off. 0, or -1. */
int ifo_host_reset(const char *root, uint32_t first, int inject) {
 static uint8_t present[(UB_AUD_NAMES + 7u) / 8u];
 struct ub_bdv_audio fresh = { .mtx = PTHREAD_MUTEX_INITIALIZER, .ctl_fd = -1, .w = { .wake_fd = -1 },
                               .rd = { [0 ... UB_AUD_READERS - 1u] = { .wake_fd = -1 } } };
 uint32_t i;
 if (first < UB_CLIP_NAME_FIRST || first > UB_CLIP_NAME_LAST || snprintf(disc_root, sizeof disc_root, "%s", root) >= (int)sizeof disc_root)
  return -1;
 if (aud.ready) {
  for (i = 0; i < UB_AUD_READERS; i++) close(aud.rd[i].wake_fd);
  close(aud.w.wake_fd);
  close(aud.ctl_fd);
  free(aud.segs);
 }
 aud = fresh;
 if (ub_aud_init(&aud, &stock)) return -1;
 ub_original_aud_ifo_open = disc_ifo_open;
 ub_original_aud_ifo_size = disc_size;
 ub_aud_bind_vfs_open = disc_open;
 ub_aud_bind_vfs_read = disc_read;
 ub_aud_bind_vfs_close = disc_close;
 memset(present, 0, sizeof present);
 for (i = 0; i < first - UB_CLIP_NAME_FIRST; i++) present[i >> 3] |= (uint8_t)(1u << (i & 7u));
 ub_aud_disc_post(&aud);
 ub_aud_disc_answer(&aud, ub_aud_disc_wanted(&aud), present, 0);
 ub_aud_set_inject(&aud, inject);
 return 0;
}

/* Stock's 0xef2e4 -> the IFO open hook with path (a 0x400 buffer): its rc; on 0 the descriptor the reader holds and the path
 * at reader+0x10000 (the 0x400 bytes stock copies back before it asks for the size). */
int ifo_host_open(const char *path, uint32_t mode, int *fd, char *reader_path) {
 int rc;
 memset(reader, 0, sizeof reader);
 rc = ub_hook_aud_ifo_open(reader, (void *)path, mode);
 if (!rc) {
  *fd = *(int *)(reader + IFO_FD);
  memcpy(reader_path, reader + IFO_PATH, IFO_PATH_MAX);
 }
 return rc;
}

/* Stock's 0xd13b8 -> the size hook. */
int64_t ifo_host_size(const char *path) { return ub_hook_aud_ifo_size(path); }
/* The disc's own answer (the original), for the test's negative control. */
int64_t ifo_host_disc_size(const char *path) { return disc_size(path); }
/* Return the first clip name of the current load, or 0 if no load is active. */
uint32_t ifo_host_first(void) { return aud.cur == UB_AUD_NONE ? 0u : aud.load[aud.cur].first; }

/* FsAvRead for the loader_reads case
 * Helper's FsAvRead hook (ub_hook_aud_fs_av_read -> ub_aud_read) where stock's CacheRead (0x1460a4, run under Unicorn)
 * calls FsAvRead 0x104210. Stock's side of the read hook here: two loaders' and readers' mutexes at the firmware's strides, an
 * AVBuf id per loader, the SubPath type byte (5), and CopyFromUser recording where each chunk lands. The io worker
 * runs inside the reader's wait, so whatever the bound plan is asked for is there at once (one thread). */
static union { pthread_mutex_t m; uint8_t pad[0x1b0]; } h_loader[2] = { { PTHREAD_MUTEX_INITIALIZER }, { PTHREAD_MUTEX_INITIALIZER } };
static union { pthread_mutex_t m; uint8_t pad[0x50]; } h_reader[2] = { { PTHREAD_MUTEX_INITIALIZER }, { PTHREAD_MUTEX_INITIALIZER } };
static union { uint32_t id; uint8_t pad[0x50]; } h_avbuf[2] = { { 0x11u }, { 0x11u } };
static uint8_t h_subpath_type = 5u;
static struct ub_aud_stock h_stock;
static uint32_t h_copies[2 * 64], h_n_copies, h_lock_bad, h_seq;
static struct ub_aud_plan h_plan;
static uint32_t h_reader_fd;

_Static_assert(sizeof h_loader[0] == 0x1b0u && sizeof h_reader[0] == 0x50u && sizeof h_avbuf[0] == 0x50u, "firmware strides");
static void h_lock(void *m) { pthread_mutex_lock(m); }
static void h_unlock(void *m) { pthread_mutex_unlock(m); }
/* the calling thread holds m: a trylock of a held default mutex fails; one that succeeds is released again */
static int h_held(pthread_mutex_t *m) { if (!pthread_mutex_trylock(m)) { pthread_mutex_unlock(m); return 0; } return 1; }
/* libsdl.so's export as Helper calls it (hosts/bdv/audio_hooks.c st_copy) */
int SDL2_CopyFromUser(const void *src, uint32_t avbuf, uint32_t seq, uint32_t unit, uint64_t off, uint64_t size,
                      uint32_t mode, uint64_t *done) {
 (void)src;
 if (!h_held(&h_loader[1].m) || !h_held(&h_reader[1].m) || mode != 2u || avbuf != 0x11u || seq != h_seq || off || size >> 32) h_lock_bad++;
 if (h_n_copies < 64u) { h_copies[2u * h_n_copies] = unit; h_copies[2u * h_n_copies + 1u] = (uint32_t)size; }
 h_n_copies++;
 *done = size;
 return 0;
}
/* a CBR file of 2000 s: a unit of 768 bytes every 32 ms, its bytes a pattern of their offset; the worker for it has 20 s from the place
 * asked for on in the reserve as soon as stock's thread waits */
static uint8_t h_ring[UB_RES_BYTES + UB_AUD_CARRY_MAX];
static struct ub_aud_unit h_unit[UB_RES_UNITS];
static void h_wait(int fd, uint32_t ms) {
 struct ub_aud_reserve *v = &h_plan.res;
 (void)fd; (void)ms;
 pthread_mutex_lock(&aud.mtx);
 if (v->at != UB_RES_NONE && v->at < v->count) {
  v->from = v->to = v->hole = v->at;
  for (; v->to < v->count && v->to < v->at + 625u; v->to++) {
   h_unit[v->to & (UB_RES_UNITS - 1u)] = (struct ub_aud_unit){ v->to * 768u, 1u << 16, 768u };
   for (uint32_t k = 0; k < 768u; k++) h_ring[(v->to * 768u + k) & (UB_RES_BYTES - 1u)] = (uint8_t)((v->to * 768u + k) * 131u + 3u);
  }
 }
 pthread_mutex_unlock(&aud.mtx);
}
static const struct ub_aud_fmt h_fmt = { .prepare = 0, .desc = 0 };

/* After playlist composition, bind the stock read functions and assign the CBR file to reserve 0. Return 0 or -1. */
int ifo_host_h6_begin(void) {
 uint32_t gen;
 h_stock = stock;
 h_stock.wait = h_wait;
 aud.stock = &h_stock;
 ub_aud_bind_lock = h_lock;
 ub_aud_bind_unlock = h_unlock;
 ub_aud_bind_loader_mutex = (uint8_t *)h_loader;
 ub_aud_bind_reader_mutex = (uint8_t *)h_reader;
 ub_aud_bind_avbuf_id = (volatile uint8_t *)h_avbuf;
 ub_aud_bind_subpath_type = &h_subpath_type;
 h_reader_fd = 0;
 memset(&h_plan, 0, sizeof h_plan);
 h_plan.coding = 0x81; h_plan.presentation = 6; h_plan.fs = 1;
 h_plan.size = 768ull * 62500u;
 h_plan.st = (struct ub_clip_stream){ 0x81, 0xbd, 0, 0, { 0 } };
 h_plan.fmt = &h_fmt;
 h_plan.ticks = 2880;
 h_plan.res = (struct ub_aud_reserve){ .mem = h_ring, .unit = h_unit, .from = UB_RES_NONE, .to = UB_RES_NONE, .hole = UB_RES_NONE, .at = UB_RES_NONE, .count = 62500 };
 if (aud.cur == UB_AUD_NONE) return -1;
 return ub_aud_rebind(&aud, 0, UB_AUD_NONE, &h_plan, 0, &gen);
}

/* Loader 1's reader of reserve 0's clip k in the current load (the previous one closed), after stock's start call
 * for that reserve (stream attribute getter): it serves the bound file. Its handle (FsAvOpen's fd), or 0. */
uint32_t ifo_host_h6_open(uint32_t k) {
 uint8_t f[3];
 uint32_t h = 0;
 if (h_reader_fd) ub_aud_close(&aud, h_reader_fd);
 h_reader_fd = 0;
 if (aud.cur == UB_AUD_NONE || !ub_aud_getter(&aud, aud.load[aud.cur].n_d, 1, f) || ub_aud_open(&aud, aud.cur, 0, k, &h) ||
     !aud.rd[h - UB_AUD_HANDLE_BASE].serve)
  return 0;
 return h_reader_fd = h;
}

/* Stock's FsAvRead (0x104210) of fd as CacheRead calls it (loader n's mutex held across the call when held == 1):
 * The read hook's rc and *ret; copies[2 i], copies[2 i + 1] the unit and size of the i-th copy (at most cap), *n_copies how many;
 * *protocol_bad counts copies made without both stock mutexes or with other arguments, and a return without the
 * loader mutex held again. */
int ifo_host_h6_read(int n, uint32_t fd, uint32_t size, uint32_t size_hi, uint32_t seq, uint32_t unit, int held, uint64_t *ret,
                     uint32_t *copies, uint32_t cap, uint32_t *n_copies, uint32_t *protocol_bad) {
 int rc;
 h_n_copies = h_lock_bad = 0;
 h_seq = seq;
 if (held == 1) pthread_mutex_lock(&h_loader[n & 1].m);
 rc = ub_hook_aud_fs_av_read(n, fd, size, size_hi, seq, unit, ret, held);
 if (held == 1) {
  if (!h_held(&h_loader[n & 1].m)) h_lock_bad++;
  else pthread_mutex_unlock(&h_loader[n & 1].m);
 }
 if (h_held(&h_reader[n & 1].m)) { h_lock_bad++; pthread_mutex_unlock(&h_reader[n & 1].m); }
 if (cap > 64u) cap = 64u;
 memcpy(copies, h_copies, sizeof(uint32_t) * 2u * (h_n_copies < cap ? h_n_copies : cap));
 *n_copies = h_n_copies;
 *protocol_bad = h_lock_bad;
 return rc;
}
