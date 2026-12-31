/* The real engage around External Audio: engage_bus.c with its real server and its real waiting. Only the stick store is a stand-in: it
 * answers HEAD from ROOT/name.head after 60 ms, a sync file with "absent", and says which attachment is there (eng_gone: pulled,
 * eng_back: there again, as a new one). */
#define _GNU_SOURCE
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/file.h>
#include "platform/supervisor/engage_bus.h"
#include "platform/supervisor/ub.h"
#include "platform/supervisor/system.h"
#include "platform/bus/setup.h"
#include "platform/bus/sys.h"
#include "platform/store/store.h"
#include "platform/log/log.h"
#include "platform/supervisor/audmem.h"
int ub_premain_pair(int p, unsigned long long b, const char *x, const char *y) {
 (void)p;
 (void)b;
 (void)x;
 (void)y;
 return 1;
} /* the filter in apl_bdv is installed */
static struct ub_module audio = {.id="external_audio",.enabled=1};
struct ub_module *const ub_modules[] = {&audio,0};
static double sec(void) {
 struct timespec t;
 clock_gettime(CLOCK_MONOTONIC, &t);
 return t.tv_sec + t.tv_nsec / 1e9;
}
static double T0;
extern double walk_t0;
static const char *root;
static int say(const char *f, va_list a) {
 char b[600];
 int n = vsnprintf(b, sizeof b, f, a);
 printf("%8.3f ENG %s\n", sec() - T0, b);
 fflush(stdout);
 return n;
}

void ub_log(const char *m, int l, const char *f, ...) {
 (void)m;
 (void)l;
 va_list a;
 va_start(a, f);
 say(f, a);
 va_end(a);
}
extern struct ub_ufs_media media;
static struct ub_ufs_media vol;
volatile sig_atomic_t eng_gone, eng_back;
#define gone eng_gone
#define back eng_back
static uint32_t gen = 3;
static struct {
 int on;
 uint32_t id;
 void *user;
 unsigned kind;
 double at;
 uint32_t n;
 uint8_t b[65536];
} job;
static uint32_t ids;
static const struct ub_store_domain *dom;
static uint32_t viewed;
static int settings_pending;
static int due_store;
int ub_store_open(struct ub_store *s, const struct ub_store_cfg *c) {
 (void)s;
 (void)c;
 return 0;
}
void ub_store_close(struct ub_store *s) { (void)s; }
int ub_store_domain_add(struct ub_store *s, const struct ub_store_domain *d) {
 (void)s;
 if (d->id == UB_STORE_D_CONFIG) settings_pending = 1;
 else dom = d;
 return 0;
}
void ub_store_status(const struct ub_store *s, struct ub_store_state_hdr *st) {
 (void)s;
 memset(st, 0, sizeof *st);
 st->boot_lo = 11;
 st->media_gen = gone ? 0 : gen;
 st->media_state = gone ? UB_STORE_M_NONE : UB_STORE_M_VERIFIED;
}
int ub_store_volume(const struct ub_store *s, struct ub_ufs_media *v, uint32_t *g) {
 (void)s;
 if (gone) return 0;
 *v = vol;
 *g = gen;
 return 1;
}
int ub_store_write_enabled(const struct ub_store *s) {
 (void)s;
 return 0;
}
void ub_store_changed(struct ub_store *s, uint8_t d, unsigned u) {
 (void)s;
 (void)d;
 (void)u;
 due_store = 1;
}
int ub_store_read_exact(struct ub_store *s, const struct ub_bus_media_ref *r, const uint8_t *p, size_t n, unsigned k, uint64_t size, void *u,
                        uint32_t *id) {
 (void)s;
 (void)r;
 char f[1400];
 snprintf(f, sizeof f, "%s/%.*s.head", root, (int)n, p);
 job.on = 1;
 job.id = *id = ++ids;
 job.user = u;
 job.kind = k;
 job.at = sec() + (k == UB_UFS_HEAD ? .06 : .04);
 job.n = 0;
 if (k == UB_UFS_HEAD) {
  int fd = open(f, O_RDONLY);
  if (fd >= 0) {
   ssize_t g = read(fd, job.b, size < 65536 ? size : 65536);
   job.n = g > 0 ? g : 0;
   close(fd);
  }
 }
 return 0;
}
int ub_store_submit(struct ub_store *s, const struct ub_store_job_spec *j, uint32_t *i) {
 (void)s;
 (void)j;
 (void)i;
 return -1;
}
int ub_store_continue(struct ub_store *s, uint32_t j, int d, const struct ub_store_op *o, uint8_t c) {
 (void)s;
 (void)j;
 (void)d;
 (void)o;
 (void)c;
 return -1;
}
int ub_store_next(struct ub_store *s, struct ub_store_event *ev) {
 (void)s;
 memset(ev, 0, sizeof *ev);
 /* The first BDV report arrives while the settings view is pending on the virtual clock. */
 if (settings_pending && sec() - T0 >= 1.0) {
  settings_pending = 0;
  ev->kind = UB_STORE_EV_DOMAIN_VIEWED;
  ev->domain = UB_STORE_D_CONFIG;
  ev->source = UB_STORE_SRC_ABSENT;
  ev->verified = 1;
  ev->u.view.media_gen = gen;
  return 1;
 }
 if (!gone && dom && viewed != gen) {
  viewed = gen;
  ev->kind = UB_STORE_EV_DOMAIN_VIEWED;
  ev->domain = UB_STORE_D_AUDMEM;
  ev->source = UB_STORE_SRC_ABSENT;
  ev->verified = 1;
  ev->u.view.media_gen = gen;
  ev->u.view.bytes = (const uint8_t *)"";
  return 1;
 }
 if (job.on && (gone || sec() >= job.at)) {
  job.on = 0;
  ev->kind = UB_STORE_EV_JOB_DONE;
  ev->verified = !gone;
  ev->u.job.job_id = job.id;
  ev->u.job.user = job.user;
  ev->u.job.res.media_gen = gen;
  ev->u.job.res.cls = UB_STORE_C_DURABLE;
  ev->u.job.res.op_class[0][0] = job.kind == UB_UFS_HEAD ? (job.n ? UB_UFS_DONE : UB_UFS_FAILED) : UB_UFS_ABSENT;
  if (job.kind == UB_UFS_HEAD) {
   ev->u.job.bytes = job.b;
   ev->u.job.n = job.n;
  }
  return 1;
 }
 return 0;
}
static uint64_t ms(void) { return (uint64_t)(sec() * 1000); }
uint64_t ub_store_deadline(const struct ub_store *s) {
 (void)s;
 return job.on ? ms() + (sec() < job.at ? (uint64_t)((job.at - sec()) * 1000) + 1 : 0) : UINT64_MAX;
}
unsigned ub_store_watch(const struct ub_store *s, struct ub_bus_watch *w, unsigned c) {
 (void)s;
 (void)w;
 (void)c;
 return 0;
}
void ub_store_dispatch(struct ub_store *s, int f, short r) {
 (void)s;
 (void)f;
 (void)r;
}
void ub_store_tick(struct ub_store *s) { (void)s; }
void ub_store_on_request(struct ub_store *s, struct ub_bus_call *c) {
 (void)s;
 (void)c;
}
void ub_store_on_session(struct ub_store *s, uint32_t a, const struct ub_bus_peer *p, int e) {
 (void)s;
 (void)a;
 (void)p;
 (void)e;
}
uint16_t ub_store_render_state(void *s, uint16_t t, uint32_t *r, uint8_t *b, uint16_t c) {
 (void)s;
 (void)t;
 (void)r;
 (void)b;
 (void)c;
 return 0;
}
void ub_store_dump(const struct ub_store *s, struct ub_bus_json *j) {
 (void)s;
 (void)j;
}
void ub_store_engage_cfg(struct ub_store_cfg *c, unsigned f) {
 (void)f;
 memset(c, 0, sizeof *c);
}
static void buslog(void *c, const char *l) {
 (void)c;
 printf("%8.3f ENG bus: %s\n", sec() - T0, l);
 fflush(stdout);
}
int eng_main(void) {
 T0 = walk_t0;
 root = getenv("WALK_ROOT");
 vol = media;
 signal(SIGPIPE, SIG_IGN);
 ub_bus_stock_dir = "stock";
 ub_bus_engage_lock = "lock";
 {
  int l = open(ub_bus_engage_lock, O_CREAT | O_RDWR | O_CLOEXEC, 0600);
  if (flock(l, LOCK_EX | LOCK_NB)) return 6;
  ftruncate(l, 0);
  dprintf(l, "%d\n", getpid());
 }
 ub_bus_set_log(buslog, 0);
 if (ub_bus_dirs_create()) return 4;
 static struct ub_store_cfg cfg;
 int late = getenv("WALK_LATE_SETTINGS") != NULL;
 if (!late) ub_config_load();
 if (ub_engage_test_open(&cfg)) return 5;
 if (late) ub_config_load();
 for (;;) {
  if (back) {
   back = 0;
   gone = 0;
   gen++;
  }
  ub_engage_idle(50);
 }
}
