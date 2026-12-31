/* One walk: a viewer picks, jumps, pauses and pulls the stick, and the product's own chain plays. Real here: the reader (audio.c), the
 * I/O worker (audio_io.c), the controller and its loop, engage (engage.c), the page's bus client (page.c), the decoder child (decoder.c).
 * Modelled: the stick (one request at a time, bandwidth, stalls) and stock 1.82's side as its code has it: WALK_SEGS segments of 0.154 s,
 * a writer that feeds the audio decoder up to the limit + 2.0 s and goes on at + 1.0 s, a start at the whole second before film + 2.0 s.
 * All of it runs in virtual time (sched.c). It prints what the viewer did, saw and heard, one line each; walk.py judges it. */
#define _GNU_SOURCE
#include <sys/socket.h>
#include <sys/wait.h>
#include <stdarg.h>
#include <stdio.h>
#include <time.h>
#include <poll.h>
#include <fcntl.h>
#include "platform/bus/audio_stream.h"
#include "hosts/bdv/audio.c"
#include "hosts/bdv/audio_apts.h"
#define E(n, d) (getenv(n) ? atof(getenv(n)) : (d))
extern double fib_now(void);
extern int fib_start(const char *, void *(*)(void *), void *, size_t);
extern void fib_pause(int, int), fib_hang(int, int);
extern int fib_children(int *, int, int *);
double walk_t0;
static double T0;
static uint32_t MM = 7;
static double sec(void) {
 struct timespec t;
 clock_gettime(CLOCK_MONOTONIC, &t);
 return t.tv_sec + t.tv_nsec / 1e9;
}
static double T(void) { return sec() - T0; }
extern void fib_rt(void);
extern void fib_refuse(int);
static void slp(double s) {
 if (s > 0) {
  struct timespec t = {(time_t)s, (long)((s - (time_t)s) * 1e9)};
  nanosleep(&t, 0);
 }
}
static pthread_mutex_t outm = PTHREAD_MUTEX_INITIALIZER;
#define SAY(...)                                                                                                                                     \
 do {                                                                                                                                                \
  pthread_mutex_lock(&outm);                                                                                                                         \
  printf("%8.3f ", T());                                                                                                                             \
  printf(__VA_ARGS__);                                                                                                                               \
  putchar('\n');                                                                                                                                     \
  fflush(stdout);                                                                                                                                    \
  pthread_mutex_unlock(&outm);                                                                                                                       \
 } while (0)
int ub_log_line(const char *c, const char *f, ...) {
 char b[300];
 va_list a;
 (void)c;
 va_start(a, f);
 vsnprintf(b, sizeof b, f, a);
 va_end(a);
 SAY("LOG %s", b);
 return 0;
}
/* ---- the stick: one request at a time; base + bytes/bandwidth; every read of a stalled stick waits for its end */
static pthread_mutex_t stickm = PTHREAD_MUTEX_INITIALIZER;
static double bw, base_s;
static struct {
 double at, len;
} stall[16];
static int nstall;
static double sel_at = 1e9;
static uint64_t rd_bytes;
static ssize_t stick_pread(int fd, void *b, size_t n, off64_t o) {
 pthread_mutex_lock(&stickm);
 double s = T(), d = base_s + n / bw;
 for (int i = 0; i < nstall; i++) {
  double a = sel_at + stall[i].at;
  if (s >= a && s < a + stall[i].len) d += a + stall[i].len - s;
 }
 ssize_t r = pread64(fd, b, n, o);
 slp(d - (T() - s));
 rd_bytes += n;
 (void)T();
 pthread_mutex_unlock(&stickm);
 return r;
}
#define pread64 stick_pread

#include "hosts/bdv/audio_io.c"
#undef pread64
static struct ub_bdv_audio aud = {
    .mtx = PTHREAD_MUTEX_INITIALIZER, .ctl_fd = -1, .w = {.wake_fd = -1}, .rd = {[0 ... UB_AUD_READERS - 1u] = {.wake_fd = -1}}};
/* the outputs: a TV that takes everything but TrueHD (WALK_THD: that too) */
void ub_aud_sink_ask(struct ub_aud_sink *s) {
 s->state = UB_SINK_VALID;
 s->word = 0x0001a103;
 s->ddp = 7;
 s->ports = 1;
}
unsigned ub_aud_sink_form(const struct ub_aud_sink *s) {
 (void)s;
 return UB_FORM_STEREO | UB_FORM_TV;
}
int ub_aud_sink_takes(const struct ub_aud_sink *s, const struct ub_aud_stock *k, unsigned c, unsigned f, const char **w) {
 (void)s;
 (void)k;
 (void)f;
 *w = "sink table";
 return c != 0x83 || getenv("WALK_THD") != 0;
}
struct ub_bdv_audio *ub_bdv_audio(void) { return &aud; }
uint32_t ub_bdv_mm_open_id(void) { return MM; }
uint8_t *ub_aud_bind_pts_entry1;
int ub_aud_feed_follows(struct ub_bdv_audio *a, uint32_t g, uint32_t d, uint8_t t, uint32_t to, uint32_t *f) {
 (void)a;
 (void)g;
 (void)d;
 (void)t;
 (void)to;
 (void)f;
 return 0;
}
static volatile double film0;
static volatile int paused;
static double film_at;
static double rate = 1, rate_at;
static double movie(void) { return paused ? film_at : film0 + T() + (rate - 1) * (T() - rate_at); }
static int offs(void) { return paused || rate != 1; }
static uint32_t gate = 1;
static struct ub_ac_sample film_sample(struct ub_ac_life, int64_t);
uint32_t ub_bdv_apts_gate(void) { return gate; }
int ub_bdv_apts_status(struct ub_apts_status *o) {
 *o = (struct ub_apts_status){.generation = gate, .primary = 1, .primary_epoch = gate};
 return 1;
}
struct ub_ac_sample ub_bdv_apts_read(struct ub_ac_life l, int64_t a, int t) {
 struct ub_ac_sample s=film_sample(l,a);
 s.trick=!!t;
 return s;
}
volatile uint32_t *ub_precision_pce_state;
static uint32_t pce_now(void) { return paused ? 7 : 6; }
static int clock45(uint32_t *lo, uint32_t *tick) {
 double m = movie();
 *tick = (uint32_t)(m * 24) + 1;
 *lo = (uint32_t)((*tick - 1) / 24. * 45000);
 return 0;
}
static volatile int changing;
static enum ub_bdv_avl avl2(void) { return changing ? (enum ub_bdv_avl)(UB_BDV_AVL_IDLE + 1) : UB_BDV_AVL_IDLE; }
static int runs(void) { return changing; }
static int sel2(uint32_t, const struct ub_aud_fence *, uint32_t *);
static volatile int l1 = 4;
static uint32_t lst2(uint32_t n) {
 (void)n;
 return l1;
}
/* ---- stock */

/* the film's PlayItems (WALK_PI "600_0.7n_7200": seconds, n: not seamless), each on its own time axis, as stock's loader walks them:
 * its thread reads one element at a time, opens two ahead and keeps two behind (0x145828), goes on to the next at the end of one */
static int PN, silent_item;
static double PF[300], PD[300];
static struct ub_clip_geom PG[UB_CLIP_PI_MAX];
static int item_at(double f) {
 int k = 0;
 while (k < PN - 1 && f >= PF[k] + PD[k]) k++;
 return k;
}
/* the place of a start: the whole second before film + 2.0 s in its PlayItem; in the last 2 s the next one's beginning (0x0fec90) */
static void place(double film, int *k, uint32_t *u) {
 int i = item_at(film);
 double x = film - PF[i] + 2.0;
 if (x >= PD[i] && i < PN - 1) {
  *k = i + 1;
  *u = 0;
  return;
 }
 *k = i;
 uint32_t s = (uint32_t)x;
 if (s >= PG[i].segs) s = PG[i].segs - 1;
 *u = ub_clip_ep_unit(&PG[i], s) & ~127u;
}
static double unit_time(int k, uint32_t u) {
 double t = (double)u * (6768. / 125) / 45000;
 return PF[k] + (t < PD[k] ? t : PD[k]);
}
static pthread_mutex_t m1 = PTHREAD_MUTEX_INITIALIZER, m2 = PTHREAD_MUTEX_INITIALIZER;
static void lk(void *m) { pthread_mutex_lock(m); }
static void ul(void *m) { pthread_mutex_unlock(m); }
static void *lm(uint32_t n) {
 (void)n;
 return &m1;
}
static void *rm(uint32_t n) {
 (void)n;
 return &m2;
}
static uint32_t avb(uint32_t n) {
 (void)n;
 return 0x11;
}
static double asked, chunk_worst;
static struct {
 double due0, first, t_start, lim0;
 volatile double fed;
 volatile unsigned put, got;
 double end[4096], from[4096];
 int item[4096];
 volatile char real[4096];
 int chunks, tag;
 double lim;
} st;
static int RK;
#define HLATE (aud.staged->later || (RR < 2 && aud.bind[RR].plan && aud.bind[RR].plan->res.broken))
#define HTOK(r) ((r)->lane ? ub_bus_get32((r)->lane->options + 4) : 0)

static int segs;
static volatile int writing;
/* stock's writer: one segment at a time to the decoder, 24.7 ms each; an empty buffer is looked at again after 120 ms */
static void *writer(void *x) {
 int hold = 0;
 (void)x;
 fib_rt();
 for (;;) {
  if (!writing || paused) {
   hold = 0;
   slp(.005);
   continue;
  }
  /* the feed limit: the film's time in the item with the limit's tag; at an item's first block that item's beginning */
  if (st.got != st.put && st.item[st.got & 4095] != st.tag) {
   st.tag = st.item[st.got & 4095];
   st.lim = PF[st.tag];
  }
  {
   double m = movie();
   if (item_at(m) == st.tag && m > st.lim) st.lim = m;
  }
  double L = st.lim;
  if (hold && st.fed <= L + 1.0) hold = 0;
  if (!hold && st.fed >= L + 2.0) hold = 1;
  if (hold) {
   slp(.01);
   continue;
  }
  if (st.got == st.put) {
   slp(.12);
   continue;
  }
  slp(.0247);
  st.fed = st.end[st.got & 4095];
  __atomic_add_fetch(&st.got, 1, __ATOMIC_SEQ_CST);
 }
 return 0;
}
/* ---- stock's channel 1: the film's second video layer (WALK_LAYER) and the second audio decoder. Stock starts that decoder with
 * a TrueHD track unless it mixes (0x10b8c4, 0x10ca08). It takes the track's AC-3 core and nothing else. libavd watches the channel
 * (0x29181414): not while the decoder waits after a mere change, but from a START or the end of a pause on. Nothing for 5 s is a fault, and
 * apl_bdv keeps the word of one fault (0x11a548), so that later "nothing for 2 s" is one too. Without a layer a fault means nothing
 * (0x116384); with one stock stops the layer, and the picture stands.
 * LAYER lines count the cases that are hard: a START or the end of a pause of our TrueHD as Original, and each return to the disc. */
static double core_at;
static void core_data(const uint8_t *s, uint32_t n) {   /* a PES of the core: stream_id 0xfd, extension 0x76 */
 for (uint32_t i = 4; i + 188 <= n; i += 192)
  if (s[i + 1] & 0x40) {
   const uint8_t *p = s + i + 4 + (s[i + 3] & 0x20 ? 1 + s[i + 4] : 0);
   if (p + 9 < s + i + 188 && !p[0] && !p[1] && p[2] == 1 && p[3] == 0xfd && p + 8 + p[8] < s + i + 188 && p[8 + p[8]] == 0x76) core_at = T();
  }
}
static uint32_t RR;
static int copy(const uint8_t *s, uint32_t a, uint32_t q, uint32_t u, uint32_t n, uint64_t *done) {
 (void)a;
 (void)q;
 if (st.put - st.got >= (unsigned)segs) {
  if (asked >= 0) {
   double d = T() - asked;
   if (d > chunk_worst) chunk_worst = d;
   asked = -1;
  }
  return UB_AUD_SDL_BUSY;
 }
 if (asked >= 0) {
  double d = T() - asked;
  if (d > chunk_worst) chunk_worst = d;
  asked = -1;
 }
 if (aud.staged && !aud.staged->blocked) {
  uint64_t h = 14695981039346656037ull;
  for (uint32_t i = 0; i < n; i++) h = (h ^ s[i]) * 1099511628211ull;
  {
   struct ub_aud_plan *hp = RR < 2 ? aud.bind[RR].plan : 0;
   struct ub_aud_raw *hr = hp && !hp->failed && !hp->muted ? hp->ctx : 0;
   SAY("H %d:%u %u %016llx %d %.*s:%d%d%x:%d:%d", RK, u, n, (unsigned long long)h, HLATE, hr ? (int)hr->hold_len : 1, hr ? hr->hold_path : "-",
       hr ? hp->decoded : 0, hr ? hp->coded : 0, hr ? HTOK(hr) : 0, hr ? (int)ub_bus_get32(hr->edit.v) : 0, hr ? hr->edit.v[4] : 0);
  }
 }
 slp(.008);
 core_data(s, n);
 if (!st.chunks) {
  st.first = T();
  SAY("STOCK first data %.2f s after START (WTR STA)", T() - st.t_start);
  writing = 1;
 }
 st.item[st.put & 4095] = RK;
 st.real[st.put & 4095] = 0;
 st.from[st.put & 4095] = unit_time(RK, u / 32);
 st.end[st.put & 4095] = unit_time(RK, u / 32 + n / 6144);
 __atomic_add_fetch(&st.put, 1, __ATOMIC_SEQ_CST);
 st.chunks++;
 *done = n;
 return 0;
}
static int t8(void) { return l1 == 8; }
static uint64_t nowms(void) { return (uint64_t)(sec() * 1000); }
static void wt(int fd, uint32_t ms) {
 struct pollfd p = {fd, POLLIN, 0};
 poll(&p, 1, ms > 0x7fffffff ? -1 : (int)ms);
}
static uint32_t tid(void) { return 1; }
static uint32_t lst(uint32_t n) {
 (void)n;
 return 0x40;
}
static int tc(uint32_t *a, uint32_t *b) {
 (void)a;
 (void)b;
 return -1;
}
static uint32_t pce(void) { return 6; }
static int zero(void) { return 0; }
static enum ub_bdv_avl av(void) { return UB_BDV_AVL_IDLE; }
static void sw(int o) { (void)o; }
static int sel(uint32_t s, const struct ub_aud_fence *f, uint32_t *r) {
 (void)s;
 (void)f;
 *r = 0;
 return 0;
}
static int walk_return_to(uint32_t epoch, uint32_t saved) {
 uint64_t s = __atomic_load_n(&aud.host.projection,__ATOMIC_ACQUIRE);
 uint32_t pl = 1, k = item_at(movie());
 uint8_t primary = 0; /* Every voiced part has the full disc table, so no PSR fallback. */
 return ub_ah_return_to(&aud.host,s,epoch,saved,&pl,&k,&primary);
}
static const struct ub_aud_stock K = {.return_to = walk_return_to, .lock = lk,
                                      .unlock = ul,
                                      .loader_mutex = lm,
                                      .reader_mutex = rm,
                                      .avbuf_id = avb,
                                      .copy = copy,
                                      .type8 = t8,
                                      .now_ms = nowms,
                                      .wait = wt,
                                      .tid = tid,
                                      .loader_state = lst2,
                                      .title_clock = clock45,
                                      .pce_state = pce_now,
                                      .mixes = zero,
                                      .off_speed = offs,
                                      .avl_state = avl2,
                                      .avl_relaxed = avl2,
                                      .avl_running = runs,
                                      .set_wedged = sw,
                                      .select = sel2};
/* open the elements stock keeps around k (two each way), close the others */
static uint32_t HK[300];
static char HO[300];
static int around(uint32_t r, int k) {
 for (int i = 0; i < PN; i++)
  if (HO[i] && (k < 0 || i < k - 2 || i > k + 2)) {
   ub_aud_close(&aud, HK[i]);
   HO[i] = 0;
  }
 if (k >= 0)
  for (int i = k; i < PN && i <= k + 2; i++)
   if (!HO[i]) {
    if (ub_aud_open(&aud, aud.cur, r, i, &HK[i])) {
     SAY("OPEN FAILED item %d", i);
     return -1;
    }
    HO[i] = 1;
   }
 return 0;
}
/* one read of stock's cache: a segment, or the whole of an item of 1 s or less */
static uint32_t span(int k, uint32_t u) {
 uint32_t n = PG[k].units - u;
 return PD[k] <= 1.0 || n < 128 ? n : 128;
}

#include "hosts/bdv/audio_loop.c"
#include <sys/eventfd.h>
static int maxr;
static void rings(void) {
 int n = 0;
 if (aud.io)
  for (unsigned i = 0; i < UB_AUD_PLANS; i++) n += aud.io->plan[i].res.mem != 0;
 if (n > maxr) maxr = n;
}
struct ub_ufs_media media;
static volatile int stop, running;
static pthread_t LT;
static uint32_t U0;
static int K0;
static uint32_t DISC = 3, cur_idx = 1;
static volatile int ours;
static int layer, core, kept;   /* core: 0 no such decoder, 1 it waits unwatched, 2 watched */
static const char *asked_by;    /* a change stock makes by itself; else the controller's reason */
static int thd(uint32_t idx) { return idx >= DISC && idx - DISC < 2 && aud.ans[idx - DISC].f.coding == 0x83; }
static void stands(const char *why) { SAY("FILM STANDS: %s", why); }
/* The track idx starts, by a START or by a change in play. The disc's own is TrueHD with a core. */
static void core_start(uint32_t idx, int start) {
 core = (idx < DISC || thd(idx)) && !ub_aud_starts(&aud, idx) ? start ? 2 : 1 : 0;
 core_at = T();
 if (layer && start && thd(idx)) SAY("LAYER start");
}
static void core_watch(void) {
 if (!core || !ours || paused || rate != 1) {
  core_at = T();
  return;
 }
 double d = T() - core_at;
 if (!(core == 2 && d > 5) && !(kept && d > 2)) return;
 kept = 1;
 core_at = T();
 if (layer) stands("the second audio decoder gets nothing"), core = 0;
}
/* 0x115ebc, before it stops Loader 1: a track leaves its SubPath in play, and stock compares where each stream comes from. */
static void layer_left(void) {
 static const char *const why[] = {"other", "pick", "off", "end", "restore"};
 unsigned a = aud.host.core.a.action;
 SAY("LAYER return %s", asked_by ? asked_by : why[a < 5 ? a : 0]);
 if (!ub_aud_leaves(&aud, 0xffff)) stands("the layer starts anew, and its data are past");
}
static struct ub_ac_sample film_sample(struct ub_ac_life l, int64_t at) {
 static double last;
 struct ub_ac_sample s = {.life = l, .at = at, .valid = 1, .play = !paused};
 clock45(&s.title, &s.record);
 double f = movie(), p = st.chunks ? (f < st.due0 ? st.due0 : f < st.fed ? f : st.fed) : last;
 last = p;
 s.empty = st.chunks && f > st.fed;
 {
  int k = item_at(p);
  s.pts = (PG[k].in + (uint32_t)((p - PF[k]) * 45000)) & ~15u;
 }
 return s;
}
static void *loader(void *x) {
 fib_rt();
 (void)x;
 uint32_t u = U0;
 uint64_t ret;
 l1 = 0x40;
 RK = K0;
 while (!stop) {
  if (u >= PG[RK].units) {
   if (RK + 1 >= PN) break;
   RK++;
   u = 0;
   around(RR, RK);
   SAY("ITEM %d at %.2f, film %.2f", RK, PF[RK], movie());
  }
  uint32_t n = span(RK, u);
  uint32_t was = aud.host.facts.fed;
  unsigned at = st.put;
  asked = T();
  lk(&m1);
  uint32_t rc = ub_aud_read(&aud, 1, HK[RK], n * 6144, 1, u * 32, &ret, 1);
  ul(&m1);
  if (rc) {
   if (stop) break;
   if (rc == UB_AUD_ABORT) continue;
   SAY("READ rc=%x", rc);
   break;
  }
  if (aud.host.facts.fed != was)
   for (; at != st.put; at++) st.real[at & 4095] = 1;
  u += n;
 }
 return 0;
}
static void unload(void) {
 if (!running) return;
 stop = 1;
 writing = 0;
 l1 = 8;
 while (ub_aud_cancel(&aud, 1)) slp(.01);
 pthread_join(LT, 0);
 l1 = 4;
 around(RR, -1);
 running = 0;
 stop = 0;
 slp(.13);
}
/* stock carries out a change of stream (or a start of the same one after a jump): stop, close, getter, open, START.
 * It belongs to the title of session mm: a close ends the session, and stock's stop drops a change that waits (0x11428c). */
static pthread_mutex_t chm = PTHREAD_MUTEX_INITIALIZER;
static volatile int want_idx = -1;
static uint32_t want_mm;
static volatile unsigned selects;
static void change(uint32_t idx, double open_s, uint32_t mm) {
 pthread_mutex_lock(&chm);
 if (mm != MM) {
  pthread_mutex_unlock(&chm);
  SAY("CHANGE dropped with its title");
  return;
 }
 changing = 1;
 ours = 0;
 int start = !running && cur_idx == idx;   /* after a jump; else a change in play */
 if (layer && running && idx < DISC) layer_left();
 unload();
 uint8_t f[3];
 ub_ah_announce(idx + 1);
 ub_aud_getter(&aud, idx, 1, f);
 gate++;
 cur_idx = idx;
 core_start(idx, start);
 slp(open_s);
 if (idx >= DISC) {
  RR = idx - DISC;
  ub_aud_alloc_avbuf(&aud, 1, 1);
  place(movie(), &K0, &U0);
  if (!around(RR, K0)) {
   memset(&st, 0, sizeof st);
   st.t_start = T();
   st.tag = K0;
   st.lim = st.due0 = unit_time(K0, U0);
   chunk_worst = 0;
   ub_aud_start(&aud, aud.load[aud.cur].first + RR * PN + K0);
   running = 1;
   ours = 1;
   pthread_create(&LT, 0, loader, 0);
  }
 }
 changing = 0;
 pthread_mutex_unlock(&chm);
}
static void *avl(void *x) {
 fib_rt();
 (void)x;
 for (;;) {
  slp(.02);
  if (!changing) core_watch();
  int w = want_idx;
  if (w >= 0) {
   uint32_t mm = want_mm;
   want_idx = -1;
   slp(.1);
   change(w, E("WALK_SEL", .65) - .1, mm);
  }
 }
 return 0;
}
void ub_ah_announce(uint32_t stream) {
 pthread_mutex_lock(&aud.mtx);
 if (aud.host.facts.announced != stream) {
  ub_ah_changed(&aud.host);
  aud.host.facts.announced = stream;
 }
 ub_aud_wake(aud.ctl_fd);
 pthread_mutex_unlock(&aud.mtx);
}
static int sel2(uint32_t stream, const struct ub_aud_fence *f, uint32_t *rc) {
 (void)f;
 uint64_t us = 0;
 ub_payload_now_us(&us);
 if (aud.host.grant.from.binding && offs()) return UB_AUD_SEL_SPEED;
 if (!ub_ah_claim(&aud, stream, MM, (int64_t)us)) return 1;
 *rc = 0;
 changing = 1;
 want_mm = MM;
 want_idx = (int)stream - 1;
 selects++;
 SAY("SELECT stream %u", stream);
 return 0;
}

#include <signal.h>
#include <dirent.h>
#include <sys/stat.h>
/* ---- engage and the page: processes of their own; every decoder is watched */
extern int eng_main(void), ui_main(void);
extern volatile sig_atomic_t eng_gone, eng_back;
static void *eng_f(void *x) {
 (void)x;
 eng_main();
 return 0;
}
static void *ui_f(void *x) {
 (void)x;
 ui_main();
 return 0;
}
static int EP;
static void eng_start(void) { EP = fib_start("engage", eng_f, 0, 4 << 20); }
int page_fd[2];
static void page(const char *s) {
 char b[400];
 int n = snprintf(b, sizeof b, "%s\n", s);
 if (write(page_fd[1], b, n) != n) SAY("WALK FAIL page pipe");
}
static int dec[16], ndec, maxdec, maxz;
static void *watcher(void *x) {
 fib_rt();
 (void)x;
 char was[200] = "";
 double zsince = 0;
 for (;;) {
  slp(.01);
  char b[200] = "";
  int z = 0, p[16], n = fib_children(p, 16, &z);
  memcpy(dec, p, sizeof p);
  ndec = n;
  if (n > maxdec) maxdec = n;
  if (n > 2) { SAY("WALK FAIL three decoders"); }
  if (z) {
   if (!zsince) zsince = T();
   if (T() - zsince > .5 && z > maxz) {
    maxz = z;
    SAY("ZOMBIE for more than 0.5 s");
   }
  } else zsince = 0;
  snprintf(b, sizeof b, "%d", n);
  for (int i = 0; i < n; i++) snprintf(b + strlen(b), 30, " %d", p[i]);
  if (strcmp(b, was)) {
   strcpy(was, b);
   SAY("DECODERS %s", b);
  }
 }
 return 0;
}
/* ---- the viewer */
static double heard_s[3];
static void *listener(void *x) {
 fib_rt();
 char was[80] = "";
 double from = T();
 (void)x;
 for (;;) {
  slp(.01);
  rings();
  char b[80];
  double f = movie();
  int k;
  if (paused || rate != 1) continue;
  if (cur_idx < DISC && !changing && item_at(movie()) != silent_item) k = 0, snprintf(b, sizeof b, "disc");
  else {
   int real = 0;
   if (ours && st.chunks) {
    for (unsigned i = st.got; i-- > 0 && i + 400 > st.got;)
     if (st.from[i & 4095] <= f && f < st.end[i & 4095]) {
      real = st.real[i & 4095];
      break;
     }
   }
   k = real ? 1 : 2;
   snprintf(b, sizeof b, real ? "track %u" : "SILENCE", cur_idx);
  }
  heard_s[k] += .01;
  if (strcmp(b, was)) {
   if (T() - from > .045 && *was) SAY("HEARD %-10s %.2f s", was, T() - from);
   strcpy(was, b);
   from = T();
  }
 }
 return 0;
}
static int walk_c;
static char **walk_v;
static int walk(int c, char **v);
static void *walk_f(void *x) {
 (void)x;
 fib_rt();
 walk(walk_c, walk_v);
 return 0;
}
int main(int c, char **v) {
 extern void fib_seed(unsigned), fib_run(void);
 fib_seed(getenv("WALK_SEED") ? atoi(getenv("WALK_SEED")) : 1);
 walk_c = c;
 walk_v = v;
 if (pipe2(page_fd, O_NONBLOCK | O_CLOEXEC)) return 1;
 fib_start("viewer", walk_f, 0, 4 << 20);
 fib_run();
 return 0;
}
static int walk(int c, char **v) {
 T0 = walk_t0 = fib_now();
 ub_bus_stock_dir = "stock";
 bw = E("WALK_BW", 26.5) * 1e6;
 base_s = .0005;
 segs = (int)E("WALK_SEGS", 7);
 layer = (int)E("WALK_LAYER", 0);
 film0 = atof(v[2]);
 aud.host.selection = 1;
 setenv("WALK_ROOT", v[1], 1);
 if (ub_aud_init(&aud, &K)) return 1;
 static uint8_t none[(UB_AUD_NAMES + 7) / 8];
 {
  ub_aud_disc_post(&aud);
  ub_aud_disc_answer(&aud, ub_aud_disc_wanted(&aud), none, "0123456789abcdef0123456789abcdef");
  aud.host.disc_mm = 7;
  ub_aud_set_inject(&aud, 1);
 }
 static struct ub_clip_mpls mp;
 static struct ub_clip_geom mg[UB_CLIP_PI_MAX];
 memcpy(mp.version, "0300", 4);
 {
  char *q = getenv("WALK_PI");
  silent_item = (int)E("WALK_SILENT",-1);
  double f = 0;
  if (!q) q = "7200";
  while (*q) {
   double d = strtod(q, &q);
   int cc = 6;
   if (*q == 'n') cc = 1, q++;
   if (*q == ',' || *q == '_') q++;
   struct ub_clip_pi *p = &mp.pi[PN];
   p->in = PN ? 45000u * (600 + 37 * PN) + (PN % 3) * 7u : 13500;
   p->out = p->in + (uint32_t)(d * 45000);
   p->cc = PN ? cc : 1;
   p->n_audio = PN == silent_item ? 0 : DISC;
   mp.n_fill += DISC - p->n_audio;
   PF[PN] = f;
   PD[PN] = (p->out - p->in) / 45000.;
   f += PD[PN];
   PN++;
  }
  mp.n_pi = PN;
  mp.n_max = DISC;
 }
 if (ub_clip_mpls_geoms(&mp, mg) || !memcpy(PG, mg, sizeof PG) || ub_aud_load_commit(&aud, &mp, mg, ub_aud_names_find(&aud, 2), 7, 1) == UB_AUD_NONE) {
  SAY("no load");
  return 1;
 }
 if (ub_ident_sysfs(v[1], &media) != UB_IDENT_READABLE) {
  SAY("sysfs");
  return 1;
 }
 {
  static struct ub_vol_scratch S;
  struct ub_vol_found f;
  char p[200];
  snprintf(p, sizeof p, "%s/dev/sda", v[1]);
  static struct ub_aud_io tio;
  static struct ub_aud_raw r;
  static uint8_t win[IO_STORAGE];
  tio.win = (void *)(((uintptr_t)win + 4095) & ~4095ul);
  r.io = &tio;
  tio.audio = &aud;
  r.fd = open(p, O_RDONLY);
  double b = bw;
  bw = 1e12;
  r.dev = (struct ub_vol_dev){dev_read, &r, media.disk_sectors};
  if (ub_vol_locate(&r.dev, &f, &S)) {
   SAY("no volume");
   return 1;
  }
  bw = b;
  close(r.fd);
  media.flags |= UB_UFS_ID_VOLUME;
  media.fs = f.fs;
  media.vol_lba = f.lba;
  media.vbr_digest = f.vbr_digest;
 }
 char disc[200];
 snprintf(disc, sizeof disc, "%s/disc", v[1]);
 if (ub_aud_io_start(&aud, v[1], disc)) return 1;
 aud.ctl_fd = eventfd(0, EFD_NONBLOCK);
 aud.host.running = AH_STARTING;
 {
  pthread_t q;
  pthread_create(&q, 0, watcher, 0);
 }
 eng_start();
 fib_start("page", ui_f, 0, 0);
 if (!aud.edition[0]) aud.edition[0] = 1;
 sel_at = 1e9;
 {
  uint8_t f[3];
  ub_ah_announce(cur_idx + 1);
  ub_aud_getter(&aud, cur_idx, 1, f);
 }
 {
  pthread_t q;
  pthread_create(&q, 0, audio_loop, &aud);
 }
 {
  pthread_t q;
  pthread_create(&q, 0, listener, 0);
  pthread_create(&q, 0, writer, 0);
  pthread_create(&q, 0, avl, 0);
 }
 slp(1.5);
 if (!aud.host.core.live) SAY("no controller load");
 for (int i = 3; i < c; i++) {
  char n[200];
  snprintf(n, sizeof n, "%s", v[i]);
  char *at = strrchr(n, '@');
  double wait = atof(at + 1);
  *at = 0;
  SAY("VIEWER %s (stick %.1f MB)", n, rd_bytes / 1e6);
  if (*n == '+' || *n == '-') {
   pthread_mutex_lock(&chm);
   changing = 1;
   unload();
   {
    double d = atof(n);
    if (movie() + d < 1) d = 1 - movie();
    film0 += d;
   }
   pthread_mutex_unlock(&chm);
   change(cur_idx, E("WALK_JUMP", .5), MM);
  } else if (!strcmp(n, "pause")) {
   film_at = movie();
   paused = 1;
  } else if (!strcmp(n, "play")) {
   if (paused) {
    film0 = film_at - T();
    rate_at = T();
    paused = 0;
    if (core) core = 2, core_at = T();
    if (layer && ours && thd(cur_idx)) SAY("LAYER pause");
   }
  } else if (!strncmp(n, "rate:", 5)) {
   double m = movie();
   rate = atof(n + 5);
   rate_at = T();
   film0 = m - T();
  } else if (!strncmp(n, "stall:", 6)) {
   stall[nstall].at = T() - 0;
   stall[nstall].len = atof(n + 6);
   sel_at = 0;
   nstall++;
  } else if (!strncmp(n, "nomem:", 6)) fib_refuse(atoi(n + 6));
  else if (!strncmp(n, "key:", 4)) {
   uint32_t k = atoi(n + 4);
   ub_ah_announce(k);
   asked_by = "audio";
   change(k - 1, E("WALK_SEL", .65), MM);
   asked_by = 0;
  } /* stock's own change of stream */
  else if (!strcmp(n, "engstop"))
   fib_pause(EP, 1);
  else if (!strcmp(n, "engcont")) fib_pause(EP, 0);
  else if (!strcmp(n, "pull")) eng_gone = 1;
  else if (!strcmp(n, "plug")) eng_back = 1;
  else if (!strncmp(n, "hangdec:", 8)) {
   int w = atoi(n + 8);
   if (w <= ndec) {
    SAY("HANG decoder %d", dec[w - 1]);
    fib_hang(dec[w - 1], 1);
   }
  } else if (!strncmp(n, "killdec:", 8)) {
   int w = atoi(n + 8);
   if (w <= ndec) {
    SAY("KILL decoder %d", dec[w - 1]);
    kill(dec[w - 1], SIGKILL);
   } else SAY("no such decoder");
  } else if (!strcmp(n, "home") || !strcmp(n, "title")) {
   static uint32_t next = 8;
   pthread_mutex_lock(&chm);
   changing = 1;
   ours = 0;
   ub_aud_close_enter(&aud);
   unload();
   uint32_t old = MM;
   MM = 0;
   ub_aud_close_leave(&aud, old, 0);
   cur_idx = 1;
   pthread_mutex_unlock(&chm);
   SAY("CLOSED title");
   if (*n == 't') {
    slp(2);
    aud.host.disc_mm = next;
    if (ub_aud_load_commit(&aud, &mp, mg, ub_aud_names_find(&aud, 2 * PN), next, 1) == UB_AUD_NONE) SAY("no load");
    LOCK(&aud);
    aud.edition[0] = 1;
    UNLOCK(&aud);
    MM = next++;
    rate = 1;
    paused = 0;
    film0 = 20 - T();
    changing = 0;
    uint8_t f[3];
    ub_ah_announce(cur_idx + 1);
    ub_aud_getter(&aud, cur_idx, 1, f);
    gate++;
    SAY("NEW title");
   }
  } else if (!strcmp(n, "select")) {   /* until the controller asks for a change */
   unsigned was = selects;
   for (double t = T(); selects == was && T() < t + 60;) slp(.002);
   if (selects == was) SAY("WALK FAIL no select");
  } else if (strcmp(n, "wait")) page(n);
  slp(wait);
 }
 for (int i = 0; i < 50 && ndec && getenv("WALK_LAST"); i++) slp(.1);
 SAY("PROCESSES most decoders at once %d, zombies %d, left now %d", maxdec, maxz, ndec);
 SAY("STICK %.1f MB", rd_bytes / 1e6);
 SAY("END heard: ours %.1f s, disc %.1f s, silence %.1f s | longest wait of stock's thread since the last start %.2f s | rings %d", heard_s[1],
     heard_s[0], heard_s[2], chunk_worst, maxr);
 fflush(stdout);
 _exit(0);
}
