/* External audio's native core and hooks in apl_bdv (hosts/bdv/audio.c, audio_hooks.c), on the host.
 *
 * Stock is a scripted fake: its loader and reader mutexes are real mutexes whose wrappers check the lock
 * order (loader -> reader -> aud_mtx, never a stock mutex while aud_mtx is held: aud_mtx is an
 * error-checking mutex here, so a self-deadlock shows as EDEADLK); its clock is a variable; a sleep runs
 * the case's script (the interleaving under test) and then lets the time asked for pass. No sleeps, no
 * scheduler luck. The threaded cases include a decoder close during a register read.
 *
 *   audio_test            every case
 *   audio_test --threads  only the threaded cases (the TSan job) */
#define _GNU_SOURCE
#ifndef UB_FLAC_SUITE   /* the case helper bind() below is not the socket call the decoder lane's headers declare */
#include <sys/socket.h>
#define bind(...) test_bind(__VA_ARGS__)
#endif
#define UB_CASE_TEST "audio_test"
#include "tests/ub_test_case.h"
/* the silence generators as the planner calls them: a seam that records the reference of every frame built and adds
 * a marker codec (MARK_CODING) whose frames name their reference, so the reference rule shows in the packed bytes */
#define ub_aud_silence_shape t_silence_shape
#define ub_aud_silence_au t_silence_au
/* Record the extra entries the I/O worker gives the admission check. If it supplies none, use the test's
 * t_extra table to bind a coded tuple to the MARK_GEN marker generator. This lets the test inspect
 * the generator choice independently of the production silence generators. */
#define ub_aud_qual_find t_qual_find
#define ub_aud_silence_ref t_silence_ref
#include "hosts/bdv/audio.c"
static uintptr_t decoder_word(uintptr_t addr);
static void decoder_wait(void);
static int decoder_time(uint64_t *us);
static void decoder_announced(void);
static void decoder_busy(void);
static void decoder_status_loaded(void);
#define UB_APTS_STATUS_LOADED() decoder_status_loaded()
#define UB_APTS_ADDRESS(a) decoder_word(a)
#define UB_APTS_WAIT() decoder_wait()
#define UB_APTS_NOW decoder_time
#define UB_APTS_ENTER() decoder_announced()
#define UB_APTS_BUSY() decoder_busy()
static uint64_t select_at;
#define UB_AUD_SELECT_TIME(out) (*(out)=select_at,0)
/* the playlist hold's clock and 10 ms step: the test's own; a script runs at every step */
static uint64_t hold_ms;
static unsigned hold_steps;
static void (*hold_script)(void);
static int hold_now(uint64_t *us) { *us = hold_ms*1000u; return 0; }
static void hold_wait(void) { hold_ms += 10; hold_steps++; if (hold_script) hold_script(); }
#define UB_AUD_HOLD_NOW hold_now
#define UB_AUD_HOLD_WAIT() hold_wait()
#include "hosts/bdv/audio_hooks.c"
/* libsdl.so's export as the player resolves it for st_copy: every call's words recorded (the cases' stock copy is
 * f_copy; only st_copy_direct reaches this one) */
static struct { int n; const void *src; uint32_t avbuf, seq, unit, mode; uint64_t off, size; } sdl;
int SDL2_CopyFromUser(const void *src, uint32_t avbuf, uint32_t seq, uint32_t unit, uint64_t off, uint64_t size,
                      uint32_t mode, uint64_t *done) {
 sdl.n++; sdl.src = src; sdl.avbuf = avbuf; sdl.seq = seq; sdl.unit = unit; sdl.off = off; sdl.size = size; sdl.mode = mode;
 *done = size;
 return sdl.n == 2 ? UB_AUD_SDL_BUSY : 0;
}
/* librpc's, libhdmi's and libeep's exports as the output query calls them: one session, one handle, both closed on every
 * path. Each step's answer; the table is hdmi_tx's 0x15c bytes; eep holds the player's Setup bytes. */
struct outputs {
 int open, session, asked, bad, mixes, order, off_speed, during;   /* during: an event comes while the sink is asked */
 uint32_t start, limit, tx, info, unread, table[0x57];
 uint8_t both;                            /* a sink on both ports */
 struct { uint8_t dolby, multi, off, fail; uint16_t sub; } eep;
};
#define OUTPUTS_ALL { .table = { 1u << 17 | 1u << 15, [0x39] = 4, [0x4d] = 0x14 } }   /* a receiver that takes everything */
static struct outputs out = OUTPUTS_ALL;
uint32_t RPC_start(uint32_t id, uint32_t server, uint32_t *session) {
 out.bad += id || server || out.session;
 out.asked++; out.order = 1;
 if (out.start) return out.start;
 out.session = 1; *session = 77;
 return 0;
}
void RPC_end(uint32_t session) { out.bad += session != 77 || !out.session || out.open; out.session = 0; }
uint32_t RPC_set_APIcall_timeout(uint32_t unused, int ms) {
 (void)unused;
 out.bad += !out.session || out.order != 1 || ms < 500 || ms > 5000;
 out.order = 2;
 return out.limit;
}
uint32_t __HDMI_TxOpen(int *fd, const char *file, int line) {
 (void)file; (void)line;
 out.bad += !out.session || out.order != 2;
 if (out.tx) return out.tx;
 out.open = 1; *fd = 5;
 return 0;
}
uint32_t __HDMI_TxClose(int fd, const char *file, int line) { (void)file; (void)line; out.bad += fd != 5 || !out.open; out.open = 0; return 0; }
uint32_t __HDMI_TxGetSinkAudioInfo(int fd, void *table, const char *file, int line) {
 (void)file; (void)line;
 out.bad += fd != 5 || !out.open;
 if (!out.info) memcpy(table, out.table, sizeof out.table);
 if (out.during) { out.during = 0; out.table[0] ^= 1u << 17; __atomic_add_fetch(&aud.hdmi_events, 1u, __ATOMIC_RELEASE); }
 return out.info;
}
uint32_t __HDMI_TxGetSinkStatus(int fd, void *status, const char *file, int line) {
 (void)file; (void)line;
 out.bad += fd != 5 || !out.open;
 if (!out.unread) memset(status, out.both ? 3 : 1, 2);
 return out.unread;
}
uint32_t EEP_read(void *buf, uint32_t len, uint32_t at) {
 out.bad += at == 0x76e2 ? len != 2 : len != 1 || (at != 0x7397 && at != 0x7111 && at != 0x70f0);
 if (out.eep.fail) return 0x90ff0002u;
 if (at == 0x76e2) { memcpy(buf, &out.eep.sub, 2); return 0; }
 *(uint8_t *)buf = at == 0x7397 ? out.eep.dolby : at == 0x7111 ? out.eep.multi : out.eep.off;
 return 0;
}
static int f_mixes(void) { return out.mixes; }
static int f_off_speed(void) { return out.off_speed; }
#include "hosts/bdv/audio_sink.c"
static ssize_t test_pread64(int fd,void *dst,size_t n,off64_t pos);
#define pread64 test_pread64
#include "hosts/bdv/audio_io.c"
#undef pread64
static int position_at(const struct ub_aud_plan *p,const struct ub_ac_view *v) {
 struct ub_aud_host h={.film_known=v->clock_valid,.old_clock=1};
 h.core.view=*v;
 h.core.view.clock_seq=2;
 return ub_aud_position(p,&h);
}
#undef ub_aud_silence_shape
#undef ub_aud_silence_au
#undef ub_aud_qual_find
#undef ub_aud_silence_ref
int ub_aud_silence_shape(const struct ub_aud_desc *ref, struct ub_aud_sil *s);
int ub_aud_silence_au(const struct ub_aud_desc *ref, uint32_t i, uint8_t *out, uint32_t cap, uint32_t *len);
const struct ub_aud_qual *ub_aud_qual_find(const struct ub_aud_tuple *t, const struct ub_aud_qual *extra);
int ub_aud_silence_ref(uint8_t gen, const struct ub_aud_struct *s, const uint8_t *au, uint32_t len, struct ub_aud_desc *d);
/* AC-3 frames with valid CRCs (the test's own writer, tests/features/audio/audio_gen.h; its fill() renamed) */
#define fill ag_fill
#include "tests/features/audio/audio_gen.h"
#undef fill
#include "tests/platform/store/fat32_image.h"
#include "tests/platform/store/exfat_image.h"
#include <sys/stat.h>
#include "features/audio/clip/clpi.h"
#include <errno.h>
#include <poll.h>
#include <semaphore.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static sem_t host_passed, host_resume, host_exited;
#define UB_AH_AFTER_PASS() do { sem_post(&host_passed); sem_wait(&host_resume); } while (0)
#define UB_AH_EXIT() ((void)sem_post(&host_exited))
/* the report step's PROTECTED records (prot_report), kept instead of sent */
#include "platform/bus/bus.h"
static struct { unsigned n; uint32_t next, key; uint16_t op, len; uint8_t body[UB_BUS_MUTATE_BODY_MAX]; } pm;
static int prot_mutate(struct ub_bus_client *c, uint16_t op, const void *b, uint16_t n, uint32_t key, uint32_t give_up, uint32_t *ticket) {
 (void)c; (void)give_up;
 pm.n++; pm.op = op; pm.key = key; pm.len = n; memcpy(pm.body, b, n); *ticket = ++pm.next;
 return 0;
}
#define UB_AH_PROT_MUTATE prot_mutate
#include "hosts/bdv/audio_loop.c"

/* the payload units the hooks call (the hooks' own stock table; the cases drive the fake below) */
static uint32_t mm_open_id = 7;
uint32_t ub_bdv_mm_open_id(void) { return mm_open_id; }
/* the MM gate as st_select sees it: enter refuses while gate_refuse, counts, and leave must follow (aud_select_gated) */
static int gate_refuse, gate_held, gate_enters, gate_kind, gate_leaves;
static void (*gate_script)(void);              /* runs inside the gate once MMEX is held (another thread meanwhile) */
int ub_bdv_mm_enter(enum ub_bdv_mm_kind kind) {
 gate_enters++; gate_kind = (int)kind;
 if (gate_refuse) return -1;
 gate_held = 1;
 if (gate_script) { void (*s)(void) = gate_script; gate_script = 0; s(); }
 return 0;
}
void ub_bdv_mm_leave(void) { gate_held = 0; gate_leaves++; }
enum ub_bdv_avl ub_bdv_avl_state(void) { return UB_BDV_AVL_UNKNOWN; }
enum ub_bdv_avl ub_bdv_avl_relaxed(void) { return UB_BDV_AVL_UNKNOWN; }
int ub_bdv_avl_running(void) { return 0; }
void ub_bdv_mm_set_wedged(int on) { (void)on; }
volatile uint32_t *ub_precision_pce_state;
/* the payload bootstrap as the IFO open hook sees it: calls counted; source_started as the case sets it (0 none, 1 in flight, 2 up) */
static unsigned boot_calls;
static int boot_started;
void ub_bdv_audio_bootstrap(void) { boot_calls++; }
int ub_bdv_source_started(void) { return boot_started; }
/* the last line logged; the stub clobbers errno as a real write may */
static char last_log[256];
static char start_log[sizeof last_log];
static unsigned observe_lines, none_lines, start_lines, timing_lines, waited_lines, waited_lost, select_lines;
static char feed_line[256];     /* the last "audio start binding", "audio gap" or "audio end" line */
static unsigned feed_lines;
static char select_log[256], native_log[256];   /* the last "audio select", "audio native" lines */
static char log_ring[8][256];   /* the last eight lines, for a failing case to print */
static unsigned log_at;
int ub_log_line(const char *channel, const char *fmt, ...) {
 va_list ap;
 (void)channel;
 va_start(ap, fmt);
 vsnprintf(last_log, sizeof last_log, fmt, ap);
 va_end(ap);
 if (!strncmp(last_log,"audio observe ",14)) observe_lines++;
 memcpy(log_ring[log_at++&7],last_log,sizeof last_log);
 if (!strncmp(last_log,"audio start ",12)) { start_lines++; memcpy(start_log,last_log,sizeof start_log); }
 if (!strncmp(last_log,"audio coded timing changed ",27)) timing_lines++;
 if (!strncmp(last_log,"audio waited ",13)) { waited_lines++; waited_lost += strstr(last_log,"served=0") != 0; }
 if (!strncmp(last_log,"audio decision=NONE ",20)) none_lines++;
 if (!strncmp(last_log,"audio select ",13)) { select_lines++; memcpy(select_log,last_log,sizeof select_log); }
 if (!strncmp(last_log,"audio gap ",10) || !strncmp(last_log,"audio end ",10) || !strncmp(last_log,"audio start binding=",20)) { feed_lines++; memcpy(feed_line,last_log,sizeof feed_line); }
 if (!strncmp(last_log,"audio native ",13)) memcpy(native_log,last_log,sizeof native_log);
 errno = ENOSPC;
 return 0;
}

static int failures;
#define CHECK(c) do { if (!(c)) { __atomic_add_fetch(&failures, 1, __ATOMIC_SEQ_CST); \
 printf("FAIL audio_test: case %s: line %d: %s\n",ub_case_now ? ub_case_now : "setup",__LINE__,#c); \
 if (getenv("UB820_TEST_FAILFAST")) exit(1); } } while (0)

#include "tests/hosts/bdv/audio_apts_test.h"
#include "tests/hosts/bdv/audio_filter_test.h"
static const uint8_t ld_header[13]={0x7f,0xfe,0x80,1,0xfc,0x3c,0x7d,0xb2,0x37,0,1,0x38,0};

/* ---------------------------------------------------------------- the fake stock */

static pthread_mutex_t loader_m[2] = { PTHREAD_MUTEX_INITIALIZER, PTHREAD_MUTEX_INITIALIZER };
static pthread_mutex_t reader_m[2] = { PTHREAD_MUTEX_INITIALIZER, PTHREAD_MUTEX_INITIALIZER };
static __thread int held_l, held_r;
static int order_bad, threaded;
static uint64_t clk = 5000000;
static uint32_t avbuf_word = 0x11, type_byte = 5, my_tid = 42;
/* Loader 1's state word as stock's loop and LDR_Start/LDR_Request/LDR_Stop leave it: 0x10 starting, 0x40 reading, 8
 * stopping, 4 stopped (0x132558..) */
static uint32_t l1_state = 0x40;
static void (*script)(void);
static void (*relock_script)(void);   /* runs as the read takes the loader mutex again: the window before its check */
static int waits, last_wait_fd, n_wlog, wlog_fd[64];
static void (*drive)(uint32_t ms);
static uint32_t last_wait_ms, wlog_ms[64];
static int worker_stands;                       /* the worker hangs in a read of a stick that does not answer */
static int io_auto;                    /* every wait runs the io worker's passes until it is idle */

static void aud_not_held(void) {
 int rc = pthread_mutex_lock(&aud.mtx);
 if (rc == EDEADLK) __atomic_add_fetch(&order_bad, 1, __ATOMIC_SEQ_CST);
 else if (!rc) pthread_mutex_unlock(&aud.mtx);
}
static void f_lock(void *m) {
 if (m == &loader_m[1] && relock_script && !held_r && aud.rd[0].h6 == UB_AUD_H6_BUSY) { void (*s)(void) = relock_script; relock_script = 0; s(); }
 aud_not_held();
 if (m == &loader_m[1]) { if (held_r) __atomic_add_fetch(&order_bad, 1, __ATOMIC_SEQ_CST); pthread_mutex_lock(m); held_l = 1; }
 else { pthread_mutex_lock(m); held_r = 1; }
}
static void f_unlock(void *m) { if (m == &loader_m[1]) held_l = 0; else held_r = 0; pthread_mutex_unlock(m); }
static void *f_loader(uint32_t n) { return &loader_m[n & 1u]; }
static void *f_reader(uint32_t n) { return &reader_m[n & 1u]; }
static uint32_t f_avbuf(uint32_t n) { (void)n; return __atomic_load_n(&avbuf_word, __ATOMIC_SEQ_CST); }

/* every copy call (n), the last one's arguments, the first 16 in order (at[], len[]); scripted answers: busy (libsdl's
 * busy rc that many times), rc_next (that rc once), short_next (one unit short once) */
struct copy_rec { int n, rc_next, short_next, busy; uint32_t avbuf, seq, unit, size, at[16], len[16]; };
static struct copy_rec cp;
static uint8_t copied[UB_AUD_PACK_MAX];
/* the AVBuf as segments addressed by unit: what the copies leave there, from unit av_base on */
static uint8_t av_mem[UB_AUD_PACK_MAX * 48u];   /* six EPs: a replayed landing burst (flac_test.c) */
static uint32_t av_base;
static int f_copy(const uint8_t *src, uint32_t avbuf, uint32_t seq, uint32_t unit, uint32_t size, uint64_t *done) {
 /* the commit: both stock mutexes, never aud_mtx; one copy never crosses a segment of 4096 packets */
 CHECK(held_l && held_r);
 CHECK(size && size <= UB_AUD_PACK_MAX && unit >> 12 == (unit + size / 192u - 1u) >> 12);
 aud_not_held();
 if (cp.n < 16) { cp.at[cp.n] = unit; cp.len[cp.n] = size; }
 cp.n++; cp.avbuf = avbuf; cp.seq = seq; cp.unit = unit; cp.size = size;
 memcpy(copied, src, size);
 if (cp.busy) { cp.busy--; return UB_AUD_SDL_BUSY; }
 if (cp.rc_next) { int rc = cp.rc_next; cp.rc_next = 0; return rc; }
 if (unit >= av_base && (unit - av_base) / 32u * UB_CLIP_UNIT_BYTES + size <= sizeof av_mem)
  memcpy(av_mem + (unit - av_base) / 32u * UB_CLIP_UNIT_BYTES, src, size);
 *done = cp.short_next ? size - 192u : size;
 cp.short_next = 0;
 return 0;
}
static int f_type8(void) { return __atomic_load_n(&type_byte, __ATOMIC_SEQ_CST) == 8u; }
static uint64_t f_now(void) { uint64_t t = 0; if (threaded) { (void)ub_payload_now_ms(&t); return t; } return clk; }
static void f_wait(int fd, uint32_t ms) {
 __atomic_add_fetch(&waits, 1, __ATOMIC_SEQ_CST);
 if (threaded) { st_wait(fd, ms > 5 ? 5 : ms); return; }
 last_wait_fd = fd;
 last_wait_ms = ms;
 if (n_wlog < 64) { wlog_fd[n_wlog] = fd; wlog_ms[n_wlog] = ms; }
 n_wlog++;
 if (io_auto) {
  /* the worker's passes; with nothing for it to do, the time asked for passes */
  int did = 0;
  while (!worker_stands && did < 5000 && ub_aud_io_pass(&aud)) did++;
  CHECK(did < 5000);                            /* it rests */
  if (!did) clk += ms;
  return;
 }
 if (script) { void (*s)(void) = script; script = 0; s(); return; }
 if (drive) drive(ms);                          /* the title clock runs while the time passes */
 clk += ms;                                     /* nothing happens: the time asked for passes */
}
static uint32_t f_tid(void) { return my_tid; }
static uint32_t f_loader_state(uint32_t n) { return n == 1u ? __atomic_load_n(&l1_state, __ATOMIC_SEQ_CST) : 0x40u; }
/* the title clock (45 kHz low word, record count; 0: no record yet) and the PCE state */
static uint32_t tclk_lo, tclk_tick, pce = 6;
static int f_title_clock(uint32_t *lo, uint32_t *tick) {
 if (!tclk_tick) return -1;
 *lo = tclk_lo; *tick = tclk_tick;
 return 0;
}
static uint32_t f_pce(void) { return pce; }
/* the title clock each host pass hands the diagnostic tap (audio_host.c ub_bdv_title_tap, empty and weak in a public
 * build): this test's strong definition records the last one */
static struct { unsigned n; uint32_t clock45, seq; int valid, play; } tap;
void ub_bdv_title_tap(int64_t at, uint32_t clock45, uint32_t seq, int valid, int play) {
 (void)at; tap.n++; tap.clock45 = clock45; tap.seq = seq; tap.valid = valid; tap.play = play;
}
/* one clock record: the title time advances dt (45 kHz) */
static void tick45(uint32_t dt) { tclk_lo += dt; tclk_tick++; }
/* stock's AVL change state: the relaxed reading and the snapshot (counted, never with aud_mtx held), bit 28 */
static enum ub_bdv_avl avl_rel = UB_BDV_AVL_IDLE, avl_snap = UB_BDV_AVL_IDLE;
static int snaps, avl_run, wedged_now, wedged_sets;
static void avl(enum ub_bdv_avl s) { avl_rel = avl_snap = s; }
static void (*avl_script)(void);               /* runs inside the snapshot (aud_mtx not held) */
static enum ub_bdv_avl f_avl_state(void) {
 aud_not_held();
 snaps++;
 if (avl_script) { void (*s)(void) = avl_script; avl_script = 0; s(); }
 return avl_snap;
}
static enum ub_bdv_avl f_avl_relaxed(void) { return avl_rel; }
static int f_avl_running(void) { return avl_run; }
static void f_set_wedged(int on) { wedged_now = on; wedged_sets++; }
/* the gated select: refused unless the snapshot is IDLE and no latch (see mm_gate_test);
 * every call that passes is recorded, with what stock answers (sel_rc) and a script run inside it */
static int sels, sel_stream, sel_tries;
static uint32_t sel_rc;
static void (*sel_script)(void);
static int f_select(uint32_t stream, const struct ub_aud_fence *f, uint32_t *rc) {
 aud_not_held();
 sel_tries++;
 if (avl_snap != UB_BDV_AVL_IDLE || wedged_now) return -1;
 if (!ub_aud_fence_holds(&aud, f, mm_open_id)) return 1;
 sels++; sel_stream = (int)stream;
 if (sel_script) { void (*s)(void) = sel_script; sel_script = 0; s(); }
 *rc = sel_rc;
 return 0;
}
static const struct ub_aud_stock fake = { .lock = f_lock, .unlock = f_unlock, .loader_mutex = f_loader, .reader_mutex = f_reader,
                                          .avbuf_id = f_avbuf, .copy = f_copy, .type8 = f_type8, .now_ms = f_now, .wait = f_wait,
                                          .tid = f_tid, .loader_state = f_loader_state, .title_clock = f_title_clock,
                                          .pce_state = f_pce, .mixes = f_mixes, .off_speed = f_off_speed, .avl_state = f_avl_state, .avl_relaxed = f_avl_relaxed,
                                          .avl_running = f_avl_running, .set_wedged = f_set_wedged, .return_to = return_to, .select = f_select };

/* ---------------------------------------------------------------- a bound file: CBR AUs of 32 ms */

#define AU_DUR 2880                              /* 90 kHz */
#define AU_LEN 768u
static int fetches, fail_reads;
static uint8_t pattern(uint64_t off) { return (uint8_t)(off * 131u + (off >> 9) * 7u + 3u); }
static uint32_t au_len(const struct ub_aud_plan *p) { return p->ctx ? *(const uint32_t *)p->ctx : AU_LEN; }
static int fake_aus(const struct ub_aud_plan *p, int64_t lo, int64_t hi, struct ub_clip_au *au, uint64_t *off, uint32_t cap) {
 int64_t i = lo <= 0 ? 0 : (lo + AU_DUR - 1) / AU_DUR, nfile = (int64_t)(p->size / au_len(p));
 uint32_t n = 0;
 for (; i < nfile && i * AU_DUR < hi; i++) {
  if (n == cap) return -1;
  au[n] = (struct ub_clip_au){ i * AU_DUR, AU_DUR, 0, au_len(p), 1, 0 };
  off[n++] = (uint64_t)i * au_len(p);
 }
 return (int)n;
}
static int fake_read(struct ub_aud_plan *p, uint64_t off, uint32_t len, uint8_t *buf) {
 uint32_t i;
 (void)p;
 if (fail_reads) return -1;
 for (i = 0; i < len; i++) buf[i] = pattern(off + i);
 return 0;
}
/* a fake file: the format the reader sees, its units in [lo, hi) and its bytes; refill() below is the worker for it */
struct fake_fmt {
 struct ub_aud_fmt fmt;
 int (*aus)(const struct ub_aud_plan *p, int64_t lo, int64_t hi, struct ub_clip_au *au, uint64_t *off, uint32_t cap);
 int (*read)(struct ub_aud_plan *p, uint64_t off, uint32_t len, uint8_t *buf);
};
static const struct fake_fmt fmt_cbr = { .aus = fake_aus, .read = fake_read };
/* a track before its first request, count units of ticks each, with a ring of its own */
static struct { const struct ub_aud_plan *plan; uint8_t *mem; struct ub_aud_unit *unit; } rings[8];
static void track(struct ub_aud_plan *p, uint16_t ticks, uint32_t count) {
 uint32_t k = 0;
 while (k + 1u < sizeof rings / sizeof *rings && rings[k].plan && rings[k].plan != p) k++;
 if (!rings[k].mem) { rings[k].mem = malloc(UB_RES_BYTES + UB_AUD_CARRY_MAX); rings[k].unit = malloc(UB_RES_UNITS * sizeof *rings[k].unit); }
 rings[k].plan = p;
 p->ticks = ticks;
 p->res = (struct ub_aud_reserve){ .mem = rings[k].mem, .unit = rings[k].unit, .from = UB_RES_NONE, .to = UB_RES_NONE, .hole = UB_RES_NONE,
                                   .at = UB_RES_NONE, .count = count };
}
static struct ub_aud_plan plan_a, plan_b, plan_c;
static uint32_t big_au = 6400u;                   /* 35 packets: every AU's PES spans two units */
static void mkplan(struct ub_aud_plan *p, uint8_t coding) {
 memset(p, 0, sizeof *p);
 p->coding = coding; p->presentation = 6; p->fs = 1;
 p->size = (uint64_t)AU_LEN * 62500u;            /* 2000 s */
 p->st = (struct ub_clip_stream){ 0x81, 0xbd, 0, 0, { 0 } };
 p->fmt = &fmt_cbr.fmt; track(p, AU_DUR, 62500);
}

/* ---------------------------------------------------------------- the marker codec (FILL and its references) */

#define MARK_CODING 0xeeu
static struct ub_aud_desc last_sil_ref;
static uint32_t mark_dur = AU_DUR, mark_span = AU_DUR;   /* the marker's AU duration and description span */
static int sil_builds;
static uint32_t mark_len;
static int fail_silence;
int t_silence_shape(const struct ub_aud_desc *ref, struct ub_aud_sil *s) {
 if (ref && ref->coding == MARK_CODING && ref->len == 4u) { s->dur = mark_dur; s->len = mark_len; s->repeat = 1; s->span = mark_span; return 0; }
 return ub_aud_silence_shape(ref, s);
}
/* the gate seam (above): production's own table, then the case's entries; the extra production passed is kept */
#define MARK_GEN 0xeeu
static struct ub_aud_qual t_extra[3];
static const struct ub_aud_qual *t_extra_seen = (const struct ub_aud_qual *)1;
const struct ub_aud_qual *t_qual_find(const struct ub_aud_tuple *t, const struct ub_aud_qual *extra) {
 t_extra_seen = extra;
 return ub_aud_qual_find(t, extra ? extra : t_extra);
}
/* the marker generator's reference: the marker codec, the AU's first 4 bytes */
int t_silence_ref(uint8_t g, const struct ub_aud_struct *s, const uint8_t *au, uint32_t len, struct ub_aud_desc *d) {
 if (g != MARK_GEN) return ub_aud_silence_ref(g, s, au, len, d);
 if (!au || len < 4u) return -1;
 memset(d, 0, sizeof *d);
 d->coding = MARK_CODING; d->gen = MARK_GEN; d->len = 4;
 memcpy(d->d, au, 4);
 return 0;
}
/* a marker frame: "SIL", the reference's 4 bytes, zeros */
int t_silence_au(const struct ub_aud_desc *ref, uint32_t i, uint8_t *out, uint32_t cap, uint32_t *len) {
 sil_builds++;
 last_sil_ref = *ref;
 if (ref->coding == MARK_CODING && ref->len == 4u) {
  if (fail_silence || mark_len < 7 || cap < mark_len) return -1;
  memset(out, 0, mark_len);
  memcpy(out, "SIL", 3);
  memcpy(out + 3, ref->d, 4);
  *len = mark_len;
  return 0;
 }
 return ub_aud_silence_au(ref, i, out, cap, len);
}
/* A file of the marker codec: AU i (AU_DUR, AU_LEN) starts with i (32-bit LE), a pattern after it. Holes (AUs
 * missing on the timeline: a sparse container), a frontier (LATER from later_at on, file time), majors (every AU's own
 * description only on every major_every-th; independent only there when cold is set), one AU prepare rejects, damaged
 * AUs (prepare +1: cor[0..n_cor)) and how often prepare saw each of them (cor_seen). */
static struct { int64_t hole_lo, hole_hi, later_at; uint32_t major_every; uint8_t cold, bad; uint32_t bad_au, n_cor, cor[16], cor_seen[16]; } gen;
static uint32_t le32_at(const uint8_t *b) { return (uint32_t)b[0] | (uint32_t)b[1] << 8 | (uint32_t)b[2] << 16 | (uint32_t)b[3] << 24; }
static int gen_aus(const struct ub_aud_plan *p, int64_t lo, int64_t hi, struct ub_clip_au *au, uint64_t *off, uint32_t cap) {
 int64_t i = lo <= 0 ? 0 : (lo + AU_DUR - 1) / AU_DUR, nfile = (int64_t)(p->size / AU_LEN);
 uint32_t n = 0;
 if (gen.later_at >= 0 && hi > gen.later_at) return UB_AUD_AUS_LATER;
 for (; i < nfile && i * AU_DUR < hi; i++) {
  int64_t t = i * AU_DUR;
  if (t >= gen.hole_lo && t < gen.hole_hi) continue;
  if (n == cap) return -1;
  au[n] = (struct ub_clip_au){ t, AU_DUR, 0, AU_LEN, (uint8_t)(!gen.cold || !gen.major_every || i % gen.major_every == 0), 0 };
  off[n++] = (uint64_t)i * AU_LEN;
 }
 return (int)n;
}
static int gen_read(struct ub_aud_plan *p, uint64_t off, uint32_t len, uint8_t *buf) {
 uint32_t k;
 (void)p;
 if (fail_reads) return -1;
 for (k = 0; k < len; k++) {
  uint64_t o = off + k, idx = o / AU_LEN, j = o % AU_LEN;
  buf[k] = j < 4 ? (uint8_t)(idx >> (8 * j)) : pattern(o);
 }
 return 0;
}
static int gen_prepare(const struct ub_aud_plan *p, uint8_t *au, uint32_t len) {
 uint32_t k;
 (void)p;
 if (len != AU_LEN || (gen.bad && le32_at(au) == gen.bad_au)) return -1;
 for (k = 0; k < gen.n_cor; k++)
  if (le32_at(au) == gen.cor[k]) { gen.cor_seen[k]++; return 1; }
 return 0;
}
/* a major's description is its index; a minor's answer 0 (its buffer says "MMMM", never to be used) */
static int gen_desc(const struct ub_aud_plan *p, const uint8_t *au, uint32_t len, struct ub_aud_desc *d) {
 uint32_t i = le32_at(au);
 (void)p; (void)len;
 d->coding = MARK_CODING;
 d->len = 4;
 if (gen.major_every && i % gen.major_every) { memcpy(d->d, "MMMM", 4); return 0; }
 memcpy(d->d, au, 4);
 return 1;
}
static const struct fake_fmt fmt_gen = { { .prepare = gen_prepare, .desc = gen_desc }, gen_aus, gen_read };
static struct ub_aud_plan plan_m;
static void mkgen(struct ub_aud_plan *p) {
 memset(p, 0, sizeof *p);
 p->coding = MARK_CODING; p->presentation = 3; p->fs = 1;
 p->size = (uint64_t)AU_LEN * 62500u;            /* 2000 s */
 p->st = (struct ub_clip_stream){ MARK_CODING, 0xbd, 0, 0, { 0 } };
 p->ref_desc.coding = MARK_CODING; p->ref_desc.len = 4; memcpy(p->ref_desc.d, "PPPP", 4);
 p->fmt = &fmt_gen.fmt; track(p, AU_DUR, 62500);
}
/* One step of the worker for a fake file: its units from the place asked for on, 4 s of them, in its reserve. 1: something came. */
static int refill(struct ub_aud_plan *p) {
 const struct fake_fmt *f;
 struct ub_aud_reserve *s;
 uint32_t to, k;
 int came = 0;
 pthread_mutex_lock(&aud.mtx);
 s = p ? &p->res : 0;
 if (!p || p->pooled || p->failed || p->muted || s->broken || s->at == UB_RES_NONE || s->at >= s->count) goto out;
 f = (const struct fake_fmt *)(const void *)p->fmt;
 if (s->from == UB_RES_NONE || s->at < s->hole || s->at > s->to) {
  s->hole = s->from = s->to = s->at;
  while ((int64_t)s->to * p->ticks >= gen.hole_lo && (int64_t)s->to * p->ticks < gen.hole_hi) s->from = ++s->to;
 } else if (s->at > s->from) s->from = s->hole = s->at;
 to = s->at + ub_clip_div(360000, p->ticks, 0);
 if (to > s->count) to = s->count;
 if (gen.later_at >= 0 && (int64_t)to * p->ticks > gen.later_at) to = (uint32_t)ub_clip_div((uint64_t)gen.later_at, p->ticks, 0);
 if (s->to >= to) goto out;
 came = 1;
 if (fail_reads) { fetches++; s->broken = 1; goto out; }
 for (; s->to < to; s->to++) {
  static uint8_t bytes[UB_AUD_CARRY_MAX];
  struct ub_clip_au au;
  uint64_t off;
  CHECK(f->aus(p, (int64_t)s->to * p->ticks, (int64_t)s->to * p->ticks + 1, &au, &off, 1) == 1);
  if (f->read(p, off, au.len, bytes)) { s->broken = 1; break; }
  s->unit[s->to & (UB_RES_UNITS - 1u)] = (struct ub_aud_unit){ (uint32_t)off, (uint32_t)au.independent << 16 | au.lead, au.len };
  for (k = 0; k < au.len; k++) s->mem[(off + k) & (UB_RES_BYTES - 1u)] = bytes[k];
 }
 fetches++;
out:
 pthread_mutex_unlock(&aud.mtx);
 return came;
}

/* ---------------------------------------------------------------- setup */

static struct ub_clip_mpls mp;
static struct ub_clip_geom mg[UB_CLIP_PI_MAX];
static uint8_t present[(UB_AUD_NAMES + 7u) / 8u];

/* an MM open and the io worker's answer: a new disc epoch with these names present */
static void disc(const uint8_t *names) { ub_aud_disc_post(&aud); ub_aud_disc_answer(&aud, ub_aud_disc_wanted(&aud), names, 0); }

static void reset(void) {
 pthread_mutexattr_t at;
 struct ub_bdv_audio fresh = { .mtx = PTHREAD_MUTEX_INITIALIZER };
 uint32_t i;
 if (aud.ready) {
  for (i = 0; i < UB_AUD_READERS; i++) close(aud.rd[i].wake_fd);
  close(aud.w.wake_fd); close(aud.ctl_fd);
  free(aud.segs);
 }
 if (aud.io) {
  for (i = 0; i < UB_AUD_PLANS; i++) raw_close(&aud.io->raw[i]);
  free(aud.io->win_mem);
  free(aud.io);
 }
 aud = fresh;
 out = (struct outputs)OUTPUTS_ALL;
 aud.host.selection = 1; /* selection tests drive the fake dispatcher */
 pthread_mutexattr_init(&at);
 pthread_mutexattr_settype(&at, PTHREAD_MUTEX_ERRORCHECK);
 pthread_mutex_init(&aud.mtx, &at);
 CHECK(!ub_aud_init(&aud, &fake));
 memset(present, 0, sizeof present);
 disc(present);
 clk = 5000000; avbuf_word = 0x11; type_byte = 5; l1_state = 0x40; script = 0; relock_script = 0; waits = 0; fetches = fail_reads = 0; io_auto = worker_stands = 0;
 tclk_lo = 1000000; tclk_tick = 0; pce = 6; avl(UB_BDV_AVL_IDLE); snaps = avl_run = wedged_now = wedged_sets = 0; drive = 0;
 memset(&gen, 0, sizeof gen); gen.later_at = -1; sil_builds = 0; avl_script = 0; last_log[0] = 0;
 mark_len = AU_LEN; fail_silence = 0;
 memset(t_extra, 0, sizeof t_extra); t_extra_seen = (const struct ub_aud_qual *)1; mark_dur = mark_span = AU_DUR;
 sels = sel_stream = sel_tries = 0; sel_rc = 0; sel_script = 0; gate_refuse = gate_held = gate_enters = gate_kind = gate_leaves = 0;
 gate_script = 0;
 last_wait_fd = -1; last_wait_ms = 0; n_wlog = 0; av_base = 0;
 memset(&cp, 0, sizeof cp);
 mkplan(&plan_a, 0x81); mkplan(&plan_b, 0x82); mkplan(&plan_c, 0x81); plan_c.ctx = &big_au; plan_c.size = (uint64_t)big_au * 2000u; plan_c.res.count = 2000;
 mkgen(&plan_m);
}

/* a load of P parts, n_d disc streams; returns its index */
static uint32_t load(uint32_t P, uint32_t n_d) {
 uint32_t k, first;
 memset(&mp, 0, sizeof mp);
 memcpy(mp.version, "0300", 4);
 mp.n_pi = (uint16_t)P;
 mp.n_max = (uint8_t)n_d;
 for (k = 0; k < P; k++) { mp.pi[k].in = 45000u * 600u + 450000u * k; mp.pi[k].out = mp.pi[k].in + 45000u * 30u; mp.pi[k].n_audio = (uint8_t)n_d; }
 first = ub_aud_names_find(&aud, 2u * P);
 CHECK(!ub_clip_mpls_geoms(&mp, mg));
 return ub_aud_load_commit(&aud, &mp, mg, first, mm_open_id, 1);
}
static uint32_t start(uint32_t idx) { uint8_t f[3]; return (uint32_t)ub_aud_getter(&aud, idx, 1, f); }
/* A reader reads only a track stock has started: a case without a START of its own (start_el) counts one here. */
static uint32_t open_r(uint32_t r, uint32_t k) {
 uint32_t h = 0;
 CHECK(!ub_aud_open(&aud, aud.cur, r, k, &h));
 if (aud.bind[r].plan && !aud.bind[r].plan->res.starts) aud.bind[r].plan->res.starts = 1;
 return h;
}
/* a rebind takes its own snapshot: IDLE for it, whatever the case's state. A real track is bound once its reserve is begun, as
 * ub_aud_position has it. */
static uint32_t bind(uint32_t r, struct ub_aud_plan *p, int32_t delay) {
 uint32_t g = 0;
 while (p && p->pooled && !p->failed && !p->res.mem && ub_aud_io_pass(&aud)) {}
 enum ub_bdv_avl was = avl_snap;
 int n = snaps;
 avl_snap = UB_BDV_AVL_IDLE;
 CHECK(!ub_aud_rebind(&aud, r, UB_AUD_NONE, p, delay, &g));
 avl_snap = was;
 snaps = n;                                     /* the cases count the judge's snapshots */
 return g;
}
static uint32_t read_at(uint32_t h, uint32_t unit, uint32_t size, uint64_t *ret) {
 f_lock(&loader_m[1]);
 {
  uint32_t rc = ub_aud_read(&aud, 1, h, size, 7, unit, ret, 1);
  CHECK(held_l && !held_r);                     /* stock's protocol: the loader mutex is held again at return */
  f_unlock(&loader_m[1]);
  return rc;
 }
}
static int is_null_unit(const uint8_t *u) {
 uint32_t i, nul = 0, pid;
 for (i = 0; i < UB_CLIP_UNIT_PACKETS; i++) {
  const uint8_t *p = u + 192u * i + 4u;
  if (p[0] != 0x47) return 0;
  pid = (uint32_t)(p[1] & 0x1f) << 8 | p[2];
  if (pid == UB_CLIP_PID) return 0;
  nul += pid == 0x1fff;
 }
 return nul > 0;
}
/* A unit with no file byte: its audio packets carry only PES headers (with the 4-byte LPCM header) and zero samples,
 * or it has none. *pes: how many PES start in it. */
static int quiet_unit_n(const uint8_t *u, uint32_t *pes) {
 uint32_t i, k;
 *pes = 0;
 for (i = 0; i < UB_CLIP_UNIT_PACKETS; i++) {
  const uint8_t *p = u + 192u * i + 4u;
  uint32_t pid = (uint32_t)(p[1] & 0x1f) << 8 | p[2], at = 4;
  if (p[0] != 0x47) return 0;
  if (pid != UB_CLIP_PID) continue;
  if (p[3] & 0x20) at += 1u + p[4];
  if (p[1] & 0x40) { ++*pes; if (at + 8u < 188u) at += 9u + p[at + 8] + 4u; }
  for (k = at; k < 188u; k++) if (p[k]) return 0;
 }
 return 1;
}
static int quiet_unit(const uint8_t *u) { uint32_t pes; return quiet_unit_n(u, &pes); }
/* the PMT's stream_type of the unit's first PMT packet (PID 0x100), or -1 */
static int pmt_type(const uint8_t *u) {
 uint32_t i;
 for (i = 0; i < UB_CLIP_UNIT_PACKETS; i++) {
  const uint8_t *p = u + 192u * i + 4u;
  uint32_t at = 5u + p[4];
  if (((uint32_t)(p[1] & 0x1f) << 8 | p[2]) != UB_CLIP_PMT_PID || !(p[1] & 0x40)) continue;
  /* table_id 2 at at; program_info_length at at + 10; the first ES entry after it */
  return p[at + 12u + ((uint32_t)(p[at + 10] & 0x0f) << 8 | p[at + 11])];
 }
 return -1;
}
/* the units the packer makes with every AU's bytes at hand (independent of the reader's span logic) */
static uint8_t file_bytes[4u << 20];
static void expect_units(const struct ub_aud_plan *p, uint32_t l, uint32_t k, int64_t d90, uint32_t u0, uint32_t n, uint8_t *out) {
 static struct ub_clip_au au[UB_AUD_SEG_AUS];
 static uint64_t off[UB_AUD_SEG_AUS];
 static struct ub_clip_place pl[UB_AUD_SEG_AUS];
 struct ub_clip_geom g;
 uint8_t v[4];
 uint32_t u, i;
 CHECK(!ub_aud_load_geom(&aud, l, k, &g, v));
 for (u = u0; u < u0 + n; u++) {
  struct ub_clip_seg sg;
  int c;
  ub_clip_seg_of(&g, ub_clip_seg_of_unit(&g, u), d90, &sg);
  c = fake_aus(p, sg.lo, sg.hi, au, off, UB_AUD_SEG_AUS);
  CHECK(c >= 0);
  for (i = 0; i < (uint32_t)c; i++) { CHECK(off[i] + au_len(p) <= sizeof file_bytes); au[i].data = file_bytes + off[i]; }
  CHECK(ub_clip_seg_plan(&g, &sg, au, (uint32_t)c, &p->st, d90, pl) >= 0);
  ub_clip_unit(&g, &sg, u, au, pl, &p->st, d90, out + UB_CLIP_UNIT_BYTES * (u - u0));
 }
}
static void seg_units(uint32_t k, uint32_t s, uint32_t *u0, uint32_t *n);
/* the worker does whatever is owed, as its thread would */
static int step(void) {
 if (worker_stands) return 0;
 int did = aud.io ? ub_aud_io_pass(&aud) : 0;
 for (uint32_t i = 0; i < UB_AUD_READERS; i++) if (aud.rd[i].open) did |= refill(aud.rd[i].plan);
 return did;
}
static void serve(void) { while (step()) {} }
/* p's run is far from the film, as after a jump */
static void forget(struct ub_aud_plan *p) { pthread_mutex_lock(&aud.mtx); p->res.from = p->res.to = p->res.hole = UB_RES_NONE; pthread_mutex_unlock(&aud.mtx); }
/* p's source is gone and the controller has seen it (how that comes: host_run_ends) */
static void lose(struct ub_aud_plan *p) { pthread_mutex_lock(&aud.mtx); p->failed = 1; ub_ah_changed(&aud.host); pthread_mutex_unlock(&aud.mtx); }
static void serve_then(void (*next)(void)) { serve(); script = next; }
/* the worker serves whatever the reader asks for, at once (a request of several chunks asks once per chunk) */
static void serve_always(void) {
 uint32_t ms = last_wait_ms;
 int did = 0;
 while (step()) did = 1;
 if (!did) clk += ms;                           /* nothing to serve: the time asked for passes */
 script = serve_always;
}

/* ---------------------------------------------------------------- names and loads */

static void aud_name_block(void) {
 uint32_t l0, l1;
 reset();
 l0 = load(3, 2);
 CHECK(l0 == 0 && aud.load[0].first == UB_CLIP_NAME_FIRST && aud.cur == 0);
 l1 = load(2, 2);
 /* the next block follows: names are never reused in one process */
 CHECK(l1 == 1 && aud.load[1].first == UB_CLIP_NAME_FIRST + 6u);
 {
  uint32_t l, r, k;
  CHECK(ub_aud_name_lookup(&aud, UB_CLIP_NAME_FIRST + 4u, &l, &r, &k) && l == 0 && r == 1 && k == 1);
  CHECK(ub_aud_name_lookup(&aud, UB_CLIP_NAME_FIRST + 9u, &l, &r, &k) && l == 1 && r == 1 && k == 1);
  CHECK(!ub_aud_name_lookup(&aud, UB_CLIP_NAME_FIRST + 10u, &l, &r, &k));
  /* another disc: its own clip 90000 passes through */
  disc(present);
  CHECK(!ub_aud_name_lookup(&aud, UB_CLIP_NAME_FIRST, &l, &r, &k));
 }
}

static void h1_names_fragmented(void) {
 uint32_t i;
 reset();
 /* free names in runs of 5, but 6 needed: the first run of 6 is after the fragments */
 for (i = 0; i < 60; i++) if (i % 6u == 5u) present[i >> 3] |= (uint8_t)(1u << (i & 7u));
 disc(present);
 CHECK(ub_aud_names_find(&aud, 6) == UB_CLIP_NAME_FIRST + 60u);
 CHECK(ub_aud_names_find(&aud, 5) == UB_CLIP_NAME_FIRST);
 /* the whole range taken but for scattered names: no run, the playlist is not served */
 memset(present, 0xff, sizeof present);
 present[100] = 0x55;
 disc(present);
 CHECK(ub_aud_names_find(&aud, 2) == UB_AUD_NONE);
}

static void h1_names_reload_same_process(void) {
 reset();
 CHECK(load(2, 1) == 0);
 /* the disc is reloaded in the same apl_bdv: a new epoch, the same presence; the first block stays used */
 disc(present);
 CHECK(ub_aud_names_find(&aud, 4) == UB_CLIP_NAME_FIRST + 4u);
 CHECK(load(2, 1) == 1 && aud.load[1].first == UB_CLIP_NAME_FIRST + 4u);
 /* names a stale finder offered and someone took meanwhile: the commit refuses, nothing changes */
 CHECK(ub_aud_load_commit(&aud, &mp, mg, UB_CLIP_NAME_FIRST + 4u, mm_open_id, 1) == UB_AUD_NONE && aud.n_loads == 2);
}

/* ---------------------------------------------------------------- Stream attribute getter */

static void aud_index_base(void) {
 uint8_t f[3];
 reset();
 load(1, 3);
 /* the getter is 0-based: disc streams 0..2, reserves 3 and 4 (PSR1 would say 4 and 5) */
 CHECK(!ub_aud_getter(&aud, 2, 0, f));
 CHECK(ub_aud_getter(&aud, 3, 0, f));
 CHECK(ub_aud_getter(&aud, 4, 0, f));
 CHECK(!ub_aud_getter(&aud, 5, 0, f));
}

static void aud_h12_passthrough(void) {
 uint32_t out[5] = { 0, 0, 0, 0, 0 };
 uint8_t f[3] = { 9, 9, 9 };
 reset();
 load(1, 2);
 bind(0, &plan_a, 0);
 /* a disc stream is never answered; with no current load nothing is */
 CHECK(!ub_aud_getter(&aud, 1, 1, f) && f[0] == 9);
 ub_aud_load_none(&aud);
 CHECK(!ub_aud_getter(&aud, 2, 1, f) && f[0] == 9);
 (void)out;
}

static void aud_getter_answers_announced(void) {
 uint8_t f[3];
 reset();
 load(1, 2);
 CHECK(ub_aud_getter(&aud, 2, 1, f) && f[0] == 0x80 && f[1] == 3 && f[2] == 1);   /* unbound: LPCM 2.0 48 kHz */
 ub_aud_getter(&aud, 0, 1, f);                                                  /* a disc start ends r 0's start */
 bind(0, &plan_b, 0);
 /* a writer call answers what r 0 was started with; r 1, never started, what a start would answer now */
 CHECK(ub_aud_getter(&aud, 2, 0, f) && f[0] == 0x80 && f[1] == 3 && f[2] == 1);
 CHECK(ub_aud_getter(&aud, 3, 0, f) && f[0] == 0x80);
 /* the next start of r 0 answers its binding, and so does every call after it */
 CHECK(ub_aud_getter(&aud, 2, 1, f) && f[0] == 0x82 && f[1] == 6 && f[2] == 1);
 CHECK(ub_aud_getter(&aud, 2, 0, f) && f[0] == 0x82 && f[1] == 6 && f[2] == 1);
}

static void aud_h12_writer_call(void) {
 uint8_t f[3];
 reset();
 load(1, 2);
 bind(0, &plan_a, 0);
 /* the writer's call answers and marks nothing */
 CHECK(ub_aud_getter(&aud, 2, 0, f) && f[0] == 0x81);
 CHECK(aud.starting_slot == UB_AUD_NONE && aud.last_start_index == UB_AUD_NONE);
 start(2);
 CHECK(aud.starting_slot == 0);
 CHECK(ub_aud_getter(&aud, 3, 0, f));
 CHECK(aud.starting_slot == 0 && aud.last_start_index == 2);
}

static void aud_starting_slot_clears(void) {
 reset();
 load(2, 2);
 start(2);
 CHECK(aud.starting_slot == 0);
 open_r(0, 0);
 CHECK(aud.starting_slot == UB_AUD_NONE);                /* opening reserve 0 clears its starting mark */
 start(3);
 CHECK(aud.starting_slot == 1);
 start(1);
 CHECK(aud.starting_slot == UB_AUD_NONE && aud.last_start_index == 1);   /* a start for another index */
 start(3);
 clk += UB_AUD_DEADLINE_MS;
 CHECK(ub_aud_rebind(&aud, 1, UB_AUD_NONE, 0, 0, &(uint32_t){0}) == -1);  /* pinned: stock last started it */
 CHECK(aud.starting_slot == UB_AUD_NONE);                /* 2 s without an open */
}

static void aud_h5_gen_check(void) {
 struct ub_aud_reader *rd;
 reset();
 load(1, 2);
 bind(1, &plan_a, 0);
 start(3);
 /* the decoder was configured for this generation: the open serves it */
 rd = &aud.rd[open_r(1, 0) - UB_AUD_HANDLE_BASE];
 CHECK(rd->serve && rd->plan == &plan_a && aud.opened_gen[1] == aud.bgen[1]);
 /* a start of a generation that changed before the open: nulls */
 reset();
 load(1, 2);
 start(3);
 aud.start_gen = aud.bgen[1] - 1u;
 rd = &aud.rd[open_r(1, 0) - UB_AUD_HANDLE_BASE];
 CHECK(!rd->serve && !rd->plan);
}

static void aud_rebind_refused_while_starting(void) {
 uint32_t g;
 reset();
 load(1, 2);
 start(2);
 CHECK(ub_aud_rebind(&aud, 0, UB_AUD_NONE, &plan_a, 0, &g) == -1);
 CHECK(!ub_aud_rebind(&aud, 1, UB_AUD_NONE, &plan_a, 0, &g));
 CHECK(ub_aud_rebind(&aud, 1, 3, &plan_b, 0, &g) == -1);         /* announced current (getter index n_d + 1) */
}

static void aud_start_retry_refreshes(void) {
 struct ub_aud_reader *rd;
 reset();
 load(1, 2);
 bind(0, &plan_a, 0);
 start(2);
 clk += 1500;
 start(2);                                               /* stock's retry of a busy start */
 clk += 1000;
 rd = &aud.rd[open_r(0, 0) - UB_AUD_HANDLE_BASE];
 CHECK(rd->serve && rd->plan == &plan_a);
}

static void aud_return_clears_nothing(void) {
 uint32_t g, id;
 reset();
 load(1, 2);
 g = bind(0, &plan_a, 0);
 id = ub_aud_attempt_begin(&aud, 0, g, UB_AUD_NONE, 0);
 start(2);
 /* nothing but an open, another start or 2 s ends a start: the select's (possibly stale) return clears nothing */
 ub_aud_attempt_returned(&aud, id, 0);
 CHECK(aud.starting_slot == 0 && aud.start_gen == g);
 CHECK(ub_aud_rebind(&aud, 0, UB_AUD_NONE, &plan_b, 0, &g) == -1);
}

static void aud_no_rebind_pending_target(void) {
 uint32_t g, id;
 struct ub_aud_receipt o;
 uint64_t w;
 reset();
 load(1, 2);
 g = bind(1, &plan_b, 0);
 id = ub_aud_attempt_begin(&aud, 1, g, UB_AUD_NONE, 0);
 CHECK(id && aud.pending_target == 1);
 CHECK(ub_aud_rebind(&aud, 1, UB_AUD_NONE, &plan_a, 0, &g) == -1);
 ub_aud_attempt_returned(&aud, id, 1);
 CHECK(ub_aud_judge(&aud, UB_AUD_NONE, &o, &w) && o.outcome == UB_AUD_SETTLE_REFUSED && aud.pending_target == UB_AUD_NONE);
 CHECK(!ub_aud_rebind(&aud, 1, UB_AUD_NONE, &plan_a, 0, &g));
}

static void aud_retiring_pinned(void) {
 uint32_t g, h;
 reset();
 load(2, 2);
 bind(0, &plan_a, 0);
 start(2);
 h = open_r(0, 0);
 ub_aud_close(&aud, h);                                  /* a seek closes every segment of r 0 */
 CHECK(ub_aud_rebind(&aud, 0, UB_AUD_NONE, &plan_b, 0, &g) == -1);
 /* the seek's reopen still serves what r 0 served */
 h = open_r(0, 1);
 CHECK(aud.rd[h - UB_AUD_HANDLE_BASE].serve && aud.rd[h - UB_AUD_HANDLE_BASE].plan == &plan_a);
 ub_aud_close(&aud, h);
 start(0);                                               /* stock moved to a disc stream */
 CHECK(!ub_aud_rebind(&aud, 0, UB_AUD_NONE, &plan_b, 0, &g));
}

/* An open reader of r pins its binding even after the pin of the last start moved on (stock's
 * element of r may still be read while the announced value lags) */
static void aud_rebind_refused_reader_open(void) {
 uint32_t g, h;
 reset();
 load(2, 2);
 bind(0, &plan_a, 0);
 start(2);
 h = open_r(0, 0);                                       /* starting_slot clears */
 start(0);                                               /* a disc index: the last-start pin is released */
 CHECK(aud.starting_slot == UB_AUD_NONE && aud.last_start_index == 0);
 CHECK(ub_aud_rebind(&aud, 0, UB_AUD_NONE, &plan_b, 0, &g) == -1 && aud.bind[0].plan == &plan_a);
 ub_aud_close(&aud, h);
 CHECK(!ub_aud_rebind(&aud, 0, UB_AUD_NONE, &plan_b, 0, &g) && aud.bind[0].plan == &plan_b);
}

static void aud_fresh_load_marks_invalid(void) {
 uint32_t h;
 reset();
 load(1, 2);
 bind(0, &plan_a, 0);
 start(2);
 h = open_r(0, 0);
 ub_aud_close(&aud, h);
 load(1, 2);
 CHECK(aud.last_start_index == UB_AUD_NONE && aud.opened_gen[0] == UB_AUD_NONE && aud.starting_slot == UB_AUD_NONE);
 CHECK(!aud.bind[0].plan);
 /* no start in the new load: an open is not a continuation */
 h = open_r(0, 0);
 CHECK(!aud.rd[h - UB_AUD_HANDLE_BASE].serve);
}

static void aud_h5_continuation(void) {
 uint32_t h0, h1;
 reset();
 load(3, 2);
 bind(0, &plan_a, 0);
 start(2);
 h0 = open_r(0, 0);
 /* window opens and the boundary prefetch carry no start call */
 h1 = open_r(0, 1);
 CHECK(aud.rd[h0 - UB_AUD_HANDLE_BASE].serve && aud.rd[h1 - UB_AUD_HANDLE_BASE].serve);
 CHECK(aud.rd[h1 - UB_AUD_HANDLE_BASE].plan == &plan_a);
}

static void aud_h8_keeps_slot(void) {
 uint32_t h0, h;
 reset();
 load(2, 2);
 bind(0, &plan_a, 0);
 h0 = open_r(0, 0);                                      /* an element of r 0 that never started: nulls */
 CHECK(!aud.rd[h0 - UB_AUD_HANDLE_BASE].serve);
 /* a change to r 0: its start call, then stock closes r 0's old elements, then opens the target */
 start(2);
 ub_aud_close(&aud, h0);
 CHECK(aud.starting_slot == 0);
 h = open_r(0, 1);
 CHECK(aud.rd[h - UB_AUD_HANDLE_BASE].serve && aud.rd[h - UB_AUD_HANDLE_BASE].plan == &plan_a);
}

static void aud_reader_pool_5(void) {
 uint32_t i, h;
 reset();
 load(5, 2);
 for (i = 0; i < 5; i++) CHECK(!ub_aud_open(&aud, 0, 0, i, &h));
 CHECK(ub_aud_open(&aud, 0, 1, 0, &h) == UB_AUD_ERROR);
 CHECK(aud.open_count[0] == 5);
}

static void aud_ss_mode_refused(void) {
 uint32_t h, rc;
 uint64_t ret;
 reset();
 load(1, 2);
 start(2);
 h = open_r(0, 0);
 type_byte = 8;
 CHECK(ub_aud_open(&aud, 0, 0, 0, &(uint32_t){0}) == UB_AUD_ERROR);
 /* a read parks: no copy, then stock's ABORT at the deadline */
 rc = read_at(h, 0, UB_CLIP_UNIT_BYTES * 2u, &ret);
 CHECK(rc == UB_AUD_ABORT && ret == 0 && cp.n == 0 && fetches == 0);
}

/* ---------------------------------------------------------------- Selection outcomes */

static struct ub_aud_receipt rc_;
static uint64_t wake_;
/* the getter index of reserve r in the current load (stream - 1) */
static uint32_t ridx(uint32_t r) { return (aud.cur != UB_AUD_NONE ? aud.load[aud.cur].n_d : 2u) + r; }
/* the judge as the controller calls it with NotifyInfo's current stream as a getter index: 1 and rc_ (a receipt), else 0;
 * wake_ its next time */
static int judge_idx(uint32_t idx) { memset(&rc_, 0, sizeof rc_); return ub_aud_judge(&aud, idx, &rc_, &wake_); }
/* announced: reserve r, or UB_AUD_NONE for the first disc stream (getter index 0) */
static int judge(uint32_t r) { return judge_idx(r == UB_AUD_NONE ? 0u : ridx(r)); }
static int settled(uint32_t id, uint8_t outcome) { return rc_.kind == UB_AUD_RCPT_SETTLED && rc_.id == id && rc_.outcome == outcome; }
static int ctl_woken(void) { uint64_t v; return read(aud.ctl_fd, &v, sizeof v) == (ssize_t)sizeof v; }
static void ctl_drain(void) { while (ctl_woken()) {} }
/* Loader 1's START of the element (r, k) of the current load: ProcessStartRequest's FsAvSetDecryptInfo call at 0x130174 */
static int start_el(uint32_t r, uint32_t k) { return ub_aud_start(&aud, aud.load[aud.cur].first + r * aud.load[aud.cur].n_pi + k); }
/* bind r, begin the attempt asked at PlayItem k, the select accepted */
/* (stock after accepting a select: 0x8ba158 stays set until the change's notify, so the state reads PCE-PENDING) */
static uint32_t pick(uint32_t r, struct ub_aud_plan *p, uint32_t k) {
 uint32_t g = bind(r, p, 0), id = ub_aud_attempt_begin(&aud, r, g, UB_AUD_NONE, k);
 CHECK(id && aud.pending_target == r);
 ub_aud_attempt_returned(&aud, id, 0);
 avl(UB_BDV_AVL_PCE_PENDING);
 return id;
}
/* an Off to the disc stream of getter index idx, begun (not returned) */
static uint32_t off_begin(uint32_t idx) {
 uint32_t id = ub_aud_attempt_begin(&aud, UB_AUD_NONE, UB_AUD_NONE, idx, UB_AUD_NONE);
 CHECK(id && aud.pending_target == UB_AUD_NONE);
 return id;
}
static uint32_t off(void) { uint32_t id = off_begin(0); ub_aud_attempt_returned(&aud, id, 0); avl(UB_BDV_AVL_PCE_PENDING); return id; }
/* stock's LDR_Stop(1): state 8 under the loader mutex, then FsAvCancelRead(1); 1 on a hit */
static int ldr_stop(void) { l1_state = 8; return ub_aud_cancel(&aud, 1); }
/* a reserve-0 element of the current load opened after its start, and that start's START */
static uint32_t opened_r0(void) { uint32_t h; bind(0, &plan_a, 0); start(2); h = open_r(0, 0); start_el(0, 0); return h; }

/* a pick settles OK only on Loader 1's START of its reserve after its start call: not the select's return, not
 * NotifyInfo, not an open */
static void aud_settle_on_start(void) {
 uint32_t g, id;
 reset();
 load(1, 2);
 g = bind(1, &plan_a, 0);
 id = ub_aud_attempt_begin(&aud, 1, g, UB_AUD_NONE, 0);
 CHECK(id && !ub_aud_attempt_begin(&aud, 0, aud.bgen[0], UB_AUD_NONE, 0));   /* one attempt at a time */
 CHECK(!judge(1));                                               /* nothing before the return */
 ub_aud_attempt_returned(&aud, id, 0);
 avl(UB_BDV_AVL_PCE_PENDING);                                    /* stock took the select: its change is pending */
 CHECK(!judge(1) && wake_ == clk + UB_AUD_DEFER_POLL_MS);      /* accepted and announced: neither is the effect */
 start(3);
 CHECK(!judge(1));
 open_r(1, 0);
 CHECK(!judge(1));                                               /* the target's open comes before its START */
 start_el(1, 0);
 CHECK(judge(1) && settled(id, UB_AUD_SETTLE_OK) && rc_.r == 1 && rc_.gen == g && rc_.k == 0 && !rc_.next_part);
 CHECK(aud.pending_target == UB_AUD_NONE && !judge(1));         /* exactly once */
 /* refused: settled at the return */
 g = bind(0, &plan_b, 0);
 CHECK(!ub_aud_attempt_begin(&aud, 0, g - 1u, UB_AUD_NONE, 0)); /* not the binding just made */
 id = ub_aud_attempt_begin(&aud, 0, g, UB_AUD_NONE, 0);
 ub_aud_attempt_returned(&aud, id, UB_AUD_E_PAR);
 CHECK(judge(1) && settled(id, UB_AUD_SETTLE_REFUSED) && !judge(1));
}

/* no evidence: at the deadline, 2 s after the return or the target's last start call, MOVED or FAILED_START */
static void aud_settle_deadline(void) {
 uint32_t id;
 reset();
 load(1, 2);
 id = pick(0, &plan_a, 0);
 clk += 1500;
 start(2);                                                       /* stock's start of the target moves the deadline */
 clk += UB_AUD_DEADLINE_MS - 1u;
 CHECK(!judge(0) && wake_ == clk + 1u);
 clk += 1;
 /* stock announces the target and never started it: the start failed; restore the disc stream */
 CHECK(judge(0) && settled(id, UB_AUD_SETTLE_FAILED_START) && aud.pending_target == UB_AUD_NONE);
 id = pick(1, &plan_b, 0);
 CHECK(!judge(0));                                               /* no start call while the change is pending, so the attempt stays open */
 avl(UB_BDV_AVL_IDLE);                                           /* stock is idle and never started the target. Another stream won (MOVED) */
 CHECK(judge(0) && settled(id, UB_AUD_SETTLE_MOVED));   /* the user's press won */
}

/* a select within the last 2 s of PlayItem k: stock starts at k + 1, its START names it */
static void aud_select_near_out(void) {
 uint32_t id;
 reset();
 load(3, 2);
 id = pick(0, &plan_a, 1);
 start(2);
 open_r(0, 2);                                                   /* the target */
 start_el(0, 2);
 open_r(0, 1);                                                   /* the window one back */
 CHECK(judge(0) && settled(id, UB_AUD_SETTLE_OK) && rc_.k == 2 && rc_.next_part);
}

/* a select in the final PlayItem's last 2 s: stock's lookup fails, no open; the deadline ends it */
static void aud_select_final_out(void) {
 uint32_t id;
 reset();
 load(2, 2);
 id = pick(1, &plan_a, 1);
 start(3);
 clk += UB_AUD_DEADLINE_MS;
 CHECK(judge(1) && settled(id, UB_AUD_SETTLE_FAILED_START));
}

/* Neither a disc start before Off nor closing all reserve readers during a seek confirms the return to disc. */
static void aud_off_needs_disc_start(void) {
 uint32_t id, h;
 reset();
 load(2, 2);
 bind(0, &plan_a, 0);
 start(2);
 h = open_r(0, 0);
 start(0);                                                       /* the user's press to disc 0; its start fails */
 id = off();
 ub_aud_close(&aud, h);                                          /* a seek closes reserve 0's segments */
 CHECK(!judge(UB_AUD_NONE));
 h = open_r(0, 1);                                               /* its reopen still serves reserve 0 */
 CHECK(aud.rd[h - UB_AUD_HANDLE_BASE].serve);
 start(2);
 avl(UB_BDV_AVL_IDLE);                                           /* no start call of the Off's stream, so the attempt fails */
 CHECK(judge(UB_AUD_NONE) && settled(id, UB_AUD_SETTLE_FAILED_START));
}

/* a prune closes one segment of ours while another stays open and Loader 1 still reads: not done; the last close is */
static void aud_prune_not_close(void) {
 uint32_t id, h0, h1;
 reset();
 load(3, 2);
 bind(0, &plan_a, 0);
 start(2);
 h0 = open_r(0, 0);
 h1 = open_r(0, 1);
 id = off();
 start(0);
 ub_aud_close(&aud, h0);                                         /* the prune */
 CHECK(!judge(UB_AUD_NONE));
 ub_aud_close(&aud, h1);                                         /* every element of ours closed */
 CHECK(judge(UB_AUD_NONE) && settled(id, UB_AUD_SETTLE_OK));
}

/* Replacing the load prevents later starts from confirming the old attempt. */
static void aud_fresh_load_disarms_off(void) {
 uint32_t id;
 reset();
 load(1, 2);
 id = off();
 start(0);
 CHECK(aud.ev.disc_start);
 load(1, 2);
 CHECK(!aud.ev.disc_start && !judge(UB_AUD_NONE));
 start(0);                                                       /* the new playlist's own disc start */
 CHECK(!aud.ev.disc_start && !judge(UB_AUD_NONE));
 clk += UB_AUD_DEADLINE_MS;
 CHECK(judge(UB_AUD_NONE) && settled(id, UB_AUD_SETTLE_FAILED_START));
}

/* a boundary or window reopen of a settled (r, g) is not an attempt: no second receipt */
static void aud_boundary_not_attempt(void) {
 uint32_t id, h;
 reset();
 load(3, 2);
 id = pick(0, &plan_a, 0);
 start(2);
 h = open_r(0, 0);
 start_el(0, 0);
 CHECK(judge(0) && settled(id, UB_AUD_SETTLE_OK));
 open_r(0, 1);
 ub_aud_close(&aud, h);
 start(2);                                                       /* the next PlayItem's boundary start call */
 open_r(0, 2);
 start_el(0, 2);
 CHECK(!judge(0));
}

/* a load replaced while an attempt is in flight: the new load's start calls never move or settle the old attempt; it
 * ends at the last deadline of its own load, never with a restore into the new one */
static void aud_attempt_replaced_load(void) {
 uint32_t id;
 uint64_t t0;
 reset();
 load(1, 2);
 /* a pick of load A; B's start of reserve 0 is not A's pick */
 id = pick(0, &plan_a, 0);
 t0 = clk;
 load(1, 2);
 clk = t0 + 1500;
 start(2);
 open_r(0, 0);
 start_el(0, 0);
 clk = t0 + UB_AUD_DEADLINE_MS - 1u;
 CHECK(!judge(0) && wake_ == t0 + UB_AUD_DEADLINE_MS);
 clk = t0 + UB_AUD_DEADLINE_MS;
 CHECK(judge(0) && settled(id, UB_AUD_SETTLE_FAILED_START));
 /* an Off of A; B's disc start call is not its evidence */
 reset();
 load(1, 2);
 l1_state = 4;
 id = off();
 t0 = clk;
 load(1, 2);
 clk = t0 + 1500;
 start(0);
 clk = t0 + UB_AUD_DEADLINE_MS;
 CHECK(judge(UB_AUD_NONE) && settled(id, UB_AUD_SETTLE_FAILED_START));
 /* an Off of A whose select returns after B replaced A: B's disc start call settles nothing */
 reset();
 load(1, 2);
 l1_state = 4;
 id = off_begin(0);
 load(1, 2);
 ub_aud_attempt_returned(&aud, id, 0);
 t0 = clk;
 start(0);
 CHECK(!aud.ev.disc_start && !judge(UB_AUD_NONE));
 clk = t0 + UB_AUD_DEADLINE_MS;
 CHECK(judge(UB_AUD_NONE) && settled(id, UB_AUD_SETTLE_FAILED_START));
 /* an Off begun during a playlist we did not compose, returned after the next such playlist opened: the next
  * one's disc start call neither moves nor settles it */
 reset();
 load(1, 2);
 l1_state = 4;
 ub_aud_load_none(&aud);
 id = off_begin(0);
 ub_aud_load_none(&aud);
 ub_aud_attempt_returned(&aud, id, 0);
 t0 = clk;
 clk = t0 + 1500;
 start(0);
 CHECK(!judge(UB_AUD_NONE) && wake_ == t0 + UB_AUD_DEADLINE_MS);
 clk = t0 + UB_AUD_DEADLINE_MS;
 CHECK(judge(UB_AUD_NONE) && settled(id, UB_AUD_SETTLE_FAILED_START));
}

/* an attempt whose fence failed ends without a receipt; once its select returned only the judge ends it */
static void aud_attempt_drop(void) {
 uint32_t g, id;
 reset();
 load(1, 2);
 g = bind(1, &plan_a, 0);
 id = ub_aud_attempt_begin(&aud, 1, g, UB_AUD_NONE, 0);
 ub_aud_attempt_drop(&aud, id);
 CHECK(aud.pending_target == UB_AUD_NONE && !judge(1));
 CHECK(!ub_aud_rebind(&aud, 1, UB_AUD_NONE, &plan_b, 0, &g));
 id = ub_aud_attempt_begin(&aud, 1, g, UB_AUD_NONE, 0);
 ub_aud_attempt_returned(&aud, id, 0);
 ub_aud_attempt_drop(&aud, id);
 CHECK(aud.pending_target == 1);
 clk += UB_AUD_DEADLINE_MS;
 CHECK(judge(UB_AUD_NONE) && settled(id, UB_AUD_SETTLE_MOVED));
}

/* ---------------------------------------------------------------- Returning to disc audio with Off */

/* The AVL runs the Off before the select returns: that disc start counts; evidence before a refused return
 * settles nothing; an Off with no start call of its own is never OK */
static void aud_off_start_before_return(void) {
 uint32_t id;
 reset();
 load(1, 2);
 opened_r0();
 l1_state = 4;                                                   /* Loader 1 stopped, our element left open */
 id = off_begin(0);
 start(0);                                                       /* before the return */
 CHECK(!judge(UB_AUD_NONE));                                     /* judged only after the return */
 ub_aud_attempt_returned(&aud, id, 0);
 CHECK(judge(UB_AUD_NONE) && settled(id, UB_AUD_SETTLE_OK));
 /* evidence before a refused return: REFUSED */
 id = off_begin(0);
 start(0);
 ub_aud_attempt_returned(&aud, id, UB_AUD_E_PAR);
 CHECK(judge(UB_AUD_NONE) && settled(id, UB_AUD_SETTLE_REFUSED));
 /* a third Off: the stock calls of the earlier ones are not its evidence */
 id = off();
 CHECK(!judge(UB_AUD_NONE));
 avl(UB_BDV_AVL_IDLE);
 CHECK(judge(UB_AUD_NONE) && settled(id, UB_AUD_SETTLE_FAILED_START));
}

/* With Helper on 1.82 the disc starts while Loader 1 is reading (0x40) and the copy is retrying.
 * LDR_Stop cancels the read in state 8. The read returns ABORT. Loader 1 reaches state 4 with the element open. */
static void a2_in_retry(void) {
 CHECK(!judge(UB_AUD_NONE));                                     /* Loader 1 reading, our read in flight */
 CHECK(ldr_stop() == 1);
 CHECK(!judge(UB_AUD_NONE));                                     /* stopped, our read not yet unwound */
}
static void aud_off_stock_sequence(void) {
 uint32_t id, h;
 uint64_t ret;
 reset();
 load(1, 2);
 bind(0, 0, 0);                                                  /* unbound: no file read before the copy */
 start(2);
 h = open_r(0, 0);
 start_el(0, 0);
 id = off();
 start(0);
 l1_state = 0x40;
 cp.busy = 50;                                                   /* libsdl busy: the read waits in its copy retry */
 script = a2_in_retry;
 CHECK(read_at(h, 0, UB_CLIP_UNIT_BYTES * 4u, &ret) == UB_AUD_ABORT && ret == 0);
 l1_state = 4;                                                   /* the loop's STOP branch (0x1325c4) */
 CHECK(aud.open_count[0] == 1);                                  /* reader still open */
 CHECK(judge(UB_AUD_NONE) && settled(id, UB_AUD_SETTLE_OK));
}

/* With no read in flight at the stop, FsAvCancelRead still wakes the controller, which already consumed
 * the getter's wake */
static void aud_off_stop_wakes(void) {
 uint32_t id;
 reset();
 load(1, 2);
 opened_r0();
 id = off();
 start(0);
 CHECK(!judge(UB_AUD_NONE));                                     /* Loader 1 still reads (0x40), ours open */
 ctl_drain();
 CHECK(ldr_stop() == 0 && ctl_woken());
 CHECK(judge(UB_AUD_NONE) && settled(id, UB_AUD_SETTLE_OK));
}

/* SpinUpDrive, ChangeMode or a dependent-view call enter FsAvCancelRead too (state 8 accepted, not set); Loader 1 then runs
 * again: no early OK; the deadline judges on its own */
static void aud_off_cancel_not_stop(void) {
 uint32_t id;
 reset();
 load(1, 2);
 opened_r0();
 id = off();
 start(0);
 l1_state = 8;
 CHECK(ub_aud_cancel(&aud, 1) == 0);
 l1_state = 0x40;
 CHECK(!judge(UB_AUD_NONE));
 clk += UB_AUD_DEADLINE_MS;
 CHECK(judge(UB_AUD_NONE) && settled(id, UB_AUD_SETTLE_FAILED_START));
}

/* Stock started a different disc stream from the one requested by Off. Expect MOVED. */
static void aud_off_other_disc_idx(void) {
 uint32_t id;
 reset();
 load(1, 2);
 opened_r0();
 l1_state = 4;
 id = off();
 start(1);
 CHECK(!aud.ev.disc_start && !judge_idx(1));
 avl(UB_BDV_AVL_IDLE);
 CHECK(judge_idx(1) && settled(id, UB_AUD_SETTLE_MOVED));
}

/* Loader 1 stopped, but our read is still unwinding: the Off waits for its exit, which wakes the controller */
static void a6_unwinding(void) {
 CHECK(ldr_stop() == 1);
 l1_state = 4;
 ctl_drain();                                                    /* every earlier wake consumed */
 CHECK(!judge(UB_AUD_NONE));
}
static void aud_off_inflight_blocks(void) {
 uint32_t id, h;
 uint64_t ret;
 reset();
 load(1, 2);
 bind(0, 0, 0);
 start(2);
 h = open_r(0, 0);
 start_el(0, 0);
 id = off();
 start(0);
 cp.busy = 50;
 script = a6_unwinding;
 CHECK(read_at(h, 0, UB_CLIP_UNIT_BYTES * 4u, &ret) == UB_AUD_ABORT);
 CHECK(judge(UB_AUD_NONE) && settled(id, UB_AUD_SETTLE_OK));
}
static void aud_off_exit_wakes(void) {
 uint32_t h;
 uint64_t ret;
 reset();
 load(1, 2);
 bind(0, 0, 0);
 start(2);
 h = open_r(0, 0);
 start_el(0, 0);
 off();
 start(0);
 cp.busy = 50;
 script = a6_unwinding;
 CHECK(read_at(h, 0, UB_CLIP_UNIT_BYTES * 4u, &ret) == UB_AUD_ABORT);
 CHECK(ctl_woken());
}

/* The disc start, a stop, then a reserve start call and a new disc start while Loader 1 restarted (0x10) and no
 * new stop came: the old stop is not the new start's evidence */
static void aud_off_order_restart(void) {
 uint32_t id;
 reset();
 load(1, 2);
 opened_r0();
 id = off();
 start(0);
 ldr_stop();
 l1_state = 4;
 start(2);                                                       /* a reserve start call (the user's press) */
 CHECK(!aud.ev.disc_start);
 start(0);                                                       /* a new disc start */
 l1_state = 0x10;                                                /* Loader 1 started again */
 CHECK(!judge(UB_AUD_NONE));
 clk += UB_AUD_DEADLINE_MS;
 CHECK(judge(UB_AUD_NONE) && settled(id, UB_AUD_SETTLE_FAILED_START));
}

/* Loader 1 was already stopped (Off makes no cancel call): the disc start and the stopped state are the evidence */
static void aud_off_already_stopped(void) {
 uint32_t id;
 reset();
 load(1, 2);
 opened_r0();
 l1_state = 4;
 id = off();
 start(0);
 CHECK(judge(UB_AUD_NONE) && settled(id, UB_AUD_SETTLE_OK));
}

/* The disc start, no read of ours after it, but Loader 1 still in its reading state at the deadline: not done */
static void aud_off_quiet_not_stopped(void) {
 uint32_t id;
 reset();
 load(1, 2);
 opened_r0();
 id = off();
 start(0);
 CHECK(!judge(UB_AUD_NONE));
 clk += UB_AUD_DEADLINE_MS;
 CHECK(judge(UB_AUD_NONE) && settled(id, UB_AUD_SETTLE_FAILED_START));
}

/* Stock retries a busy start (0x10bdf8 == 4): each disc start call moves the deadline, never past 10 s after the
 * return; a stop within the cap is OK */
static void aud_off_rolling_cap(void) {
 uint32_t id, i;
 uint64_t t0;
 reset();
 load(1, 2);
 opened_r0();
 id = off();
 t0 = clk;
 for (i = 0; i < 6; i++) {
  clk = t0 + 1500u * (i + 1u);
  start(0);
  CHECK(!judge(UB_AUD_NONE));
 }
 clk = t0 + UB_AUD_DEADLINE_CAP_MS - 1u;                         /* 2 s after the last retry would be 12.5 s */
 CHECK(!judge(UB_AUD_NONE) && wake_ == t0 + UB_AUD_DEADLINE_CAP_MS);
 clk = t0 + UB_AUD_DEADLINE_CAP_MS;
 CHECK(judge(UB_AUD_NONE) && settled(id, UB_AUD_SETTLE_FAILED_START));
 /* the same retries, then the stop within the cap */
 id = off();
 t0 = clk;
 for (i = 0; i < 3; i++) { clk = t0 + 1500u * (i + 1u); start(0); }
 clk = t0 + 6000u;
 ldr_stop();
 CHECK(judge(UB_AUD_NONE) && settled(id, UB_AUD_SETTLE_OK));
}

/* Loader 1 starting an element of ours (a START of a reuse, or an open) voids the Off's disc start */
static void aud_off_void_on_start(void) {
 uint32_t id;
 reset();
 load(2, 2);
 opened_r0();
 id = off();
 start(0);
 start_el(0, 0);                                                 /* a restart that reuses our open element */
 l1_state = 4;                                                   /* sampled quiet, stale */
 CHECK(!judge(UB_AUD_NONE));
 start(0);
 open_r(0, 1);                                                   /* the restart opened an element of ours */
 CHECK(!judge(UB_AUD_NONE));
 clk += UB_AUD_DEADLINE_MS;
 CHECK(judge(UB_AUD_NONE) && settled(id, UB_AUD_SETTLE_FAILED_START));
}

/* A late start cannot reopen an expired attempt, even if the controller has yet to check the deadline. */
static void aud_deadline_not_reopened(void) {
 uint32_t id;
 uint64_t t0;
 reset();
 load(1, 2);
 id = pick(0, &plan_a, 0);
 t0 = clk;
 clk = t0 + UB_AUD_DEADLINE_MS + 1u;
 start(2);                                                       /* stock's late retry, before the judge's pass */
 CHECK(judge(0) && settled(id, UB_AUD_SETTLE_FAILED_START));
}

/* A change stock deferred and carried out much later, getter first: the deadline runs from that start
 * call, so the judge's pass it wakes does not expire the attempt and the START that follows settles OK. A late start
 * call with no deferral seen still fails (aud_deadline_not_reopened). The deferral is seen through the relaxed read (k 0)
 * or only through the snapshot (k 1). Not covered: a full restart (0xf5898 -> 0x1142fc) opens and starts Loader 1
 * before the getter, so no START follows it; Helper never selects while stock is paused (resume_bdj_run4_replay). */
static void aud_deadline_after_deferral(void) {
 for (int k=0; k<2; k++) {
  uint32_t id;
  reset();
  load(1, 2);
  tick45(0);
  id = pick(0, &plan_a, 0);                                     /* PCE pending: stock holds the change */
  if (k) avl_rel = UB_BDV_AVL_IDLE;
  CHECK(!judge(0) && aud.att.deferred);
  clk += 54000u;                                                /* 54 s held */
  CHECK(!judge(0));
  start(2);                                                     /* the change runs: getter START first */
  CHECK(!judge(0));                                             /* the pass the start call wakes */
  open_r(0, 0);
  start_el(0, 0);
  avl(UB_BDV_AVL_IDLE);
  CHECK(judge(0) && settled(id, UB_AUD_SETTLE_OK));
 }
}

/* An AVL state stock did not give (UNKNOWN) is no deferral: a late start call still fails. */
static void aud_deadline_unknown_no_deferral(void) {
 uint32_t id;
 reset();
 load(1, 2);
 tick45(0);
 id = pick(0, &plan_a, 0);
 avl(UB_BDV_AVL_UNKNOWN);
 CHECK(!judge(0) && !aud.att.deferred);
 clk += UB_AUD_DEADLINE_MS + 1u;
 start(2);
 CHECK(judge(0) && settled(id, UB_AUD_SETTLE_FAILED_START));
}

/* If the starting mark expires before open, the element serves no file for this attempt. Its START cannot
 * confirm the pick. */
static void aud_pick_start_needs_serving(void) {
 uint32_t id, g, h;
 reset();
 load(1, 2);
 g = bind(0, &plan_a, 0);
 id = ub_aud_attempt_begin(&aud, 0, g, UB_AUD_NONE, 0);
 start(2);                                                       /* before the return */
 clk += UB_AUD_DEADLINE_MS + 1u;                                 /* the starting mark is over */
 ub_aud_attempt_returned(&aud, id, 0);
 h = open_r(0, 0);
 CHECK(!aud.rd[h - UB_AUD_HANDLE_BASE].serve);
 start_el(0, 0);
 CHECK(!judge(0));
 clk += UB_AUD_DEADLINE_MS;
 CHECK(judge(0) && settled(id, UB_AUD_SETTLE_FAILED_START));
}

/* ---------------------------------------------------------------- Picks on START and alternating reserves */

/* Pick the reserve again after Off. Stock reuses the element (START without open); the old open of the
 * same generation is not the re-pick's evidence */
static void aud_repick_on_start(void) {
 uint32_t id, g;
 reset();
 load(1, 2);
 opened_r0();
 l1_state = 4;
 id = off();
 start(0);
 CHECK(judge(UB_AUD_NONE) && settled(id, UB_AUD_SETTLE_OK));
 g = aud.bgen[0];                                                /* the same binding: its readers are open */
 id = ub_aud_attempt_begin(&aud, 0, g, UB_AUD_NONE, 0);
 ub_aud_attempt_returned(&aud, id, 0);
 CHECK(id && !judge(UB_AUD_NONE));
 start(2);
 CHECK(!judge(UB_AUD_NONE));
 start_el(0, 0);
 CHECK(judge(UB_AUD_NONE) && settled(id, UB_AUD_SETTLE_OK) && rc_.r == 0 && rc_.k == 0);
}

/* Only a START after this attempt's start call can confirm the pick. Earlier STARTs do not count. */
static void aud_pick_stale_start(void) {
 uint32_t id, g;
 reset();
 load(2, 2);
 g = bind(0, &plan_a, 0);
 start(2);
 open_r(0, 0);
 start_el(0, 0);                                                 /* no attempt yet */
 id = ub_aud_attempt_begin(&aud, 0, g, UB_AUD_NONE, 0);
 ub_aud_attempt_returned(&aud, id, 0);
 avl(UB_BDV_AVL_PCE_PENDING);
 CHECK(!judge(0));
 start_el(0, 1);                                                 /* a boundary START, no start call since the begin */
 CHECK(!judge(0));
 avl(UB_BDV_AVL_IDLE);
 CHECK(judge(0) && settled(id, UB_AUD_SETTLE_FAILED_START));
 /* the pick's start call, then a start call of another index (the user's press): a later START of ours is not its OK */
 g = aud.bgen[0];
 id = ub_aud_attempt_begin(&aud, 0, g, UB_AUD_NONE, 0);
 ub_aud_attempt_returned(&aud, id, 0);
 start(2);
 start(0);
 start_el(0, 0);
 CHECK(!judge(0));
}

/* Three commentaries and back, by alternating the reserves: f1 -> r0, Off, f2 -> r1 (stock's close-all of r0's
 * elements), Off, f3 -> r0; a reserve whose readers are open is never rebound */
static uint32_t alt_off(void) {
 uint32_t id = off();
 start(0);
 ldr_stop();
 l1_state = 4;
 CHECK(judge(UB_AUD_NONE) && settled(id, UB_AUD_SETTLE_OK));
 avl(UB_BDV_AVL_IDLE);                                           /* the change ended */
 return id;
}
static void aud_alternate_three(void) {
 uint32_t r, g, id, h0, h1, h2;
 reset();
 load(1, 2);
 CHECK(!ub_aud_rebind_free(&aud, UB_AUD_NONE, &plan_a, 0, &r, &g) && r == 0);
 id = ub_aud_attempt_begin(&aud, 0, g, UB_AUD_NONE, 0);
 ub_aud_attempt_returned(&aud, id, 0);
 start(2);
 l1_state = 0x10;
 h0 = open_r(0, 0);
 start_el(0, 0);
 CHECK(judge(0) && settled(id, UB_AUD_SETTLE_OK));
 alt_off();
 CHECK(!ub_aud_rebind_free(&aud, UB_AUD_NONE, &plan_b, 0, &r, &g) && r == 1);      /* r0's element is still open */
 id = ub_aud_attempt_begin(&aud, 1, g, UB_AUD_NONE, 0);
 ub_aud_attempt_returned(&aud, id, 0);
 start(3);
 l1_state = 0x10;
 ub_aud_close(&aud, h0);                                         /* 0x12ff98: the target is not open -> close-all */
 h1 = open_r(1, 0);
 start_el(1, 0);
 CHECK(judge(1) && settled(id, UB_AUD_SETTLE_OK) && aud.rd[h1 - UB_AUD_HANDLE_BASE].plan == &plan_b);
 alt_off();
 CHECK(ub_aud_rebind(&aud, 1, UB_AUD_NONE, &plan_c, 0, &g) == -1 && aud.bind[1].plan == &plan_b);
 CHECK(!ub_aud_rebind_free(&aud, UB_AUD_NONE, &plan_c, 0, &r, &g) && r == 0);
 id = ub_aud_attempt_begin(&aud, 0, g, UB_AUD_NONE, 0);
 ub_aud_attempt_returned(&aud, id, 0);
 start(2);
 l1_state = 0x10;
 ub_aud_close(&aud, h1);
 h2 = open_r(0, 0);
 start_el(0, 0);
 CHECK(judge(0) && settled(id, UB_AUD_SETTLE_OK) && aud.rd[h2 - UB_AUD_HANDLE_BASE].serve &&
       aud.rd[h2 - UB_AUD_HANDLE_BASE].plan == &plan_c);
}

/* Reserve 0 is open and a failed start pinned reserve 1 before stock could close all readers. Neither
 * reserve is free, so the binding must stay unchanged. */
static void aud_free_reserve_none(void) {
 uint32_t r = 9, g = 9, b0, b1;
 reset();
 load(1, 2);
 opened_r0();
 start(3);                                                       /* stock's start toward r1 fails before 0x145ad4 */
 clk += UB_AUD_DEADLINE_MS;                                      /* its starting mark is over: only the pin stays */
 b0 = aud.bgen[0];
 b1 = aud.bgen[1];
 CHECK(ub_aud_rebind_free(&aud, UB_AUD_NONE, &plan_b, 0, &r, &g) == -1 && r == 9 && g == 9);
 CHECK(aud.bgen[0] == b0 && aud.bgen[1] == b1 && aud.bind[0].plan == &plan_a && !aud.bind[1].plan);
}

/* ---------------------------------------------------------------- FsAvRead */

/* An unbound reserve answers LPCM 2.0/48/16 at its start call and its reader carries LPCM silence under an
 * LPCM PMT (never the STN's declared TrueHD) */
static void aud_unbound_pmt_lpcm(void) {
 uint32_t h, rc, u, pes, all = 0;
 uint64_t ret;
 uint8_t f[3];
 reset();
 load(1, 2);
 bind(1, &plan_a, 0);                                    /* the other reserve is bound: never this one's source */
 CHECK(ub_aud_getter(&aud, 2, 1, f) && f[0] == 0x80 && f[1] == 3 && f[2] == 1);
 h = open_r(0, 0);
 rc = read_at(h, 0, UB_CLIP_UNIT_BYTES * 40u, &ret);
 CHECK(rc == 0 && ret == UB_CLIP_UNIT_BYTES * 40u && cp.n == 1 && cp.avbuf == 0x11 && cp.seq == 7 && cp.unit == 0);
 for (u = 0; u < 40; u++) { CHECK(quiet_unit_n(copied + UB_CLIP_UNIT_BYTES * u, &pes)); all += pes; }
 CHECK(all > 0 && pmt_type(copied) == 0x80);
 /* nothing asked of the other reserve's file */
 CHECK(fetches == 0 && plan_a.res.at == UB_RES_NONE && plan_a.ref == 1 && !plan_a.failed);
}

static void aud_h6_data(void) {
 static uint8_t want[UB_CLIP_UNIT_BYTES * 128u];
 uint32_t h, rc, i;
 uint64_t ret;
 reset();
 for (i = 0; i < sizeof file_bytes; i++) file_bytes[i] = pattern(i);
 load(2, 2);
 bind(0, &plan_a, 250);
 start(2);
 h = open_r(0, 1);
 /* a whole CacheRead request across an EP unit, at a later unit of the clip */
 script = serve;
 rc = read_at(h, 4096u * 2u, UB_CLIP_UNIT_BYTES * 128u, &ret);
 CHECK(rc == 0 && ret == UB_CLIP_UNIT_BYTES * 128u && cp.n == 1);
 expect_units(&plan_a, 0, 1, 250 * 90, 256, 128, want);
 CHECK(!memcmp(copied, want, sizeof want));
 CHECK(fetches >= 1 && plan_a.ref == 2 && !plan_a.failed);   /* binding and reader hold it; the request gave its own back */
 /* single units across a stretch of EP segments: AUs whose packets straddle a request's first or last unit */
 for (i = 0; i < 300; i++) {
  uint32_t u = 900u + i * 7u;
  script = serve;
  rc = read_at(h, u * 32u, UB_CLIP_UNIT_BYTES, &ret);
  expect_units(&plan_a, 0, 1, 250 * 90, u, 1, want);
  CHECK(rc == 0 && !memcmp(copied, want, UB_CLIP_UNIT_BYTES));
 }
 /* AUs longer than a unit: every request edge cuts a PES (a request across unit 512 is two chunks) */
 ub_aud_close(&aud, h);
 start(0);
 ub_aud_rebind(&aud, 0, UB_AUD_NONE, &plan_c, -40, &(uint32_t){0});
 start(2);
 h = open_r(0, 0);
 for (i = 0; i < 120; i++) {
  uint32_t u = 400u + i * 3u, n = 1u + (i & 3u);
  av_base = u * 32u;
  script = serve_always;
  rc = read_at(h, u * 32u, UB_CLIP_UNIT_BYTES * n, &ret);
  script = 0;
  expect_units(&plan_c, 0, 0, -40 * 90, u, n, want);
  CHECK(rc == 0 && !memcmp(av_mem, want, UB_CLIP_UNIT_BYTES * n));
 }
}

static void cancel_now(void) { CHECK(ub_aud_cancel(&aud, 1) == 1); }
static void aud_h6_cancel_wait(void) {
 uint32_t h, rc;
 uint64_t ret;
 reset();
 load(1, 2);
 bind(0, &plan_a, 0);
 start(2);
 h = open_r(0, 0);
 script = cancel_now;
 rc = read_at(h, 0, UB_CLIP_UNIT_BYTES, &ret);
 CHECK(rc == UB_AUD_ABORT && ret == 0 && cp.n == 0);
 CHECK(plan_a.res.at == UB_RES_NONE && !plan_a.res.read); /* its request withdrawn, and the ring let go */
 /* stock's cancel after the data is ready, before the read holds both mutexes again: still no copy */
 script = serve;
 relock_script = cancel_now;
 rc = read_at(h, 0, UB_CLIP_UNIT_BYTES, &ret);
 CHECK(rc == UB_AUD_ABORT && ret == 0 && cp.n == 0 && fetches == 1);
}

static void free_avbuf(void) { avbuf_word = 0xffffffffu; }
static void realloc_avbuf(void) { ub_aud_alloc_avbuf(&aud, 1, 0); }
static void aud_h6_avbuf_freed(void) {
 uint32_t h;
 uint64_t ret;
 reset();
 load(1, 2);
 bind(0, &plan_a, 0);
 start(2);
 h = open_r(0, 0);
 script = serve; relock_script = free_avbuf;
 CHECK(read_at(h, 0, UB_CLIP_UNIT_BYTES, &ret) == UB_AUD_ABORT && cp.n == 0);
 avbuf_word = 0x11;
relock_script = realloc_avbuf;                          /* freed and allocated again: same id, new buffer */
 CHECK(read_at(h, 0, UB_CLIP_UNIT_BYTES, &ret) == UB_AUD_ABORT && cp.n == 0);
 script = serve;
 CHECK(read_at(h, 0, UB_CLIP_UNIT_BYTES, &ret) == 0 && cp.n == 1);
}

static void aud_h6_deadline_nulls(void) {
 uint32_t h, rc;
 uint64_t ret;
 reset();
 load(1, 2);
 bind(0, &plan_a, 0);
 start(2);
 h = open_r(0, 0);
 /* the worker never answers and the film stands: after UB_AUD_STAND_MS this second is silent, through the same commit; the track
  * goes on, and is lost only after UB_AUD_GONE_MS of such silence in a row */
 uint64_t t0 = clk;
 rc = read_at(h, 0, UB_CLIP_UNIT_BYTES * 2u, &ret);
 CHECK(rc == 0 && ret == UB_CLIP_UNIT_BYTES * 2u && cp.n == 1 && !plan_a.failed && clk - t0 == UB_AUD_STAND_MS);
 CHECK(is_null_unit(copied) && is_null_unit(copied + UB_CLIP_UNIT_BYTES));
 for (uint32_t s = 1; s < 10; s++) {
  uint32_t u0, n;
  seg_units(0, s, &u0, &n);
  CHECK(plan_a.res.silent == s * 90000u && !plan_a.failed);
  CHECK(read_at(h, u0 * 32u, UB_CLIP_UNIT_BYTES, &ret) == 0 && plan_a.failed == (s == 9));
 }
 /* later requests: at once, and nothing is asked for */
 t0 = clk;
 CHECK(read_at(h, 0, UB_CLIP_UNIT_BYTES, &ret) == 0 && clk == t0 && fetches == 0 && is_null_unit(copied));
}

static void fail_read_serve(void) { fail_reads = 1; serve(); }
static void aud_h6_read_error(void) {
 uint32_t h;
 uint64_t ret;
 reset();
 load(1, 2);
 bind(0, &plan_a, 0);
 start(2);
 h = open_r(0, 0);
 script = fail_read_serve;
 CHECK(read_at(h, 0, UB_CLIP_UNIT_BYTES, &ret) == 0 && plan_a.res.broken && is_null_unit(copied));
 CHECK(!plan_a.failed);   /* the controller judges, when the film has come there (host_run_ends) */
}

static void aud_copy_fail(void) {
 uint32_t h;
 uint64_t ret;
 /* a short copy, or a copy rc other than libsdl's busy answer: PARTIAL (stock stops Loader 1 until its next event and
  * does not repeat it), no second copy, and the plan stays healthy: the file is not at fault */
 reset();
 load(1, 2);
 bind(0, &plan_a, 0);
 start(2);
 h = open_r(0, 0);
 script = serve;
 cp.short_next = 1;
 CHECK(read_at(h, 0, UB_CLIP_UNIT_BYTES * 2u, &ret) == UB_AUD_PARTIAL && ret == 0 && cp.n == 1 && !plan_a.failed);
 script = serve;
 cp.rc_next = -10101;                                    /* 0x142f94's own refusal of a null argument */
 CHECK(read_at(h, 0, UB_CLIP_UNIT_BYTES, &ret) == UB_AUD_PARTIAL && ret == 0 && cp.n == 2 && !plan_a.failed);
 CHECK(aud.rd[h - UB_AUD_HANDLE_BASE].h6 == UB_AUD_H6_IDLE && !plan_a.res.read && plan_a.ref == 2);
}

/* ---------------------------------------------------------------- FsAvRead across several segments */

static uint8_t want_big[UB_AUD_PACK_MAX * 4u];
static void fill_bytes(void) { uint32_t i; for (i = 0; i < sizeof file_bytes; i++) file_bytes[i] = pattern(i); }
static uint32_t bound_reader(void) {
 reset();
 fill_bytes();
 load(1, 2);
 bind(0, &plan_a, 0);
 start(2);
 return open_r(0, 0);
}
/* Three 1.4 s records cover 4.2 s of title and wall time. The busy copy must still wait for a fourth record. */
static void aud_f1_four_records(void) {
 struct f1 b = { 0 };
 uint32_t k;
 reset();
 tick45(0);
 CHECK(!f1_busy(&aud, &b));
 for (k = 0; k < 3u; k++) { tick45(63000); clk += 1400; CHECK(!f1_busy(&aud, &b)); }
 CHECK(b.ticks == 3u && b.acc == 189000u);
 tick45(45000); clk += 1000;
 CHECK(f1_busy(&aud, &b));
}

/* rc 0, *ret == size, the copies at the segment units from unit on (the first ends at the next multiple of 4096
 * packets), and in the AVBuf exactly the packer's units of the file */
static void served_whole(uint32_t h, uint32_t unit, uint32_t size) {
 uint32_t rc, j, at = unit, left = size, t0 = aud.rd[h - UB_AUD_HANDLE_BASE].ticket;
 uint64_t ret = 0;
 memset(&cp, 0, sizeof cp);
 memset(av_mem, 0, sizeof av_mem);
 av_base = unit;
 script = serve_always;
 rc = read_at(h, unit, size, &ret);
 script = 0;
 CHECK(rc == 0 && ret == size);
 for (j = 0; left && j < 16; j++) {
  uint32_t len = ((at + 4096u) & ~4095u) - at;
  if (len * 192u > left) len = left / 192u;
  CHECK(cp.at[j] == at && cp.len[j] == len * 192u);
  at += len;
  left -= len * 192u;
 }
 CHECK(!left && cp.n == (int)j && cp.seq == 7);
 CHECK(aud.rd[h - UB_AUD_HANDLE_BASE].ticket == t0 + j);    /* a ticket per chunk */
 expect_units(&plan_a, 0, 0, 0, unit >> 5, size / UB_CLIP_UNIT_BYTES, want_big);
 CHECK(!memcmp(av_mem, want_big, size));
}

static void aud_f1_multi_segment(void) {
 /* stock's first reads after a seek or at a PlayItem of 1 s or less (2 and 3 segments), at unit 0 and at a later
  * segment, and an element's last read of whole segments and a partial one */
 uint32_t h = bound_reader();
 served_whole(h, 0, 0x180000u);
 served_whole(h, 0, 0x240000u);
 served_whole(h, 0x2d000u, 0x180000u);
 served_whole(h, 0x2d000u, 0x240000u);
 served_whole(h, 0x2d000u, UB_AUD_PACK_MAX + 3u * UB_CLIP_UNIT_BYTES);
 CHECK(!plan_a.failed && plan_a.ref == 2 && aud.rd[h - UB_AUD_HANDLE_BASE].h6 == UB_AUD_H6_IDLE);
}

static void aud_f1_offgrid_unit(void) {
 /* a unit on the 32-packet grid but off the 4096 one (CacheRead starts there after a cached partial segment): chunk
  * 0 ends at the next multiple of 4096 packets, then whole segments, so no copy crosses a segment */
 uint32_t h = bound_reader();
 served_whole(h, 0x2d060u, 0x180000u);
 CHECK(cp.n == 3 && cp.at[0] == 0x2d060u && cp.len[0] == (0x2e000u - 0x2d060u) * 192u && cp.at[1] == 0x2e000u &&
       cp.len[1] == UB_AUD_PACK_MAX && cp.at[2] == 0x2f000u && cp.len[2] == 3u * UB_CLIP_UNIT_BYTES);
}

static void aud_f1_past_end(void) {
 /* a 3-segment first read near the clip's end runs past its units (stock does, 0x1460a4): the units past the clip
  * are nulls of its geometry, rc 0, and the request proves an AU of the file from its first chunk although its
  * last chunk carries none */
 struct ub_clip_geom g;
 uint8_t v[4];
 uint32_t h, gen, u, x, data;
 uint64_t ret = 0;
 reset();
 fill_bytes();
 load(1, 2);
 gen = bind(0, &plan_a, 0);
 start(2);
 h = open_r(0, 0);
 CHECK(!ub_aud_load_geom(&aud, 0, 0, &g, v) && g.units > 256u);
 u = (g.units - 256u) & ~127u;                          /* chunk 0 carries the file, chunk 2 crosses the clip's end */
 memset(av_mem, 0, sizeof av_mem);
 av_base = u << 5;
 script = serve_always;
 CHECK(read_at(h, u << 5, 0x240000u, &ret) == 0 && ret == 0x240000u && cp.n == 3 && !plan_a.failed);
 script = 0;
 expect_units(&plan_a, 0, 0, 0, u, g.units - u, want_big);
 CHECK(!memcmp(av_mem, want_big, (g.units - u) * UB_CLIP_UNIT_BYTES));
 for (x = 0, data = 0; x < 128u; x++) data += !is_null_unit(av_mem + UB_CLIP_UNIT_BYTES * x);
 CHECK(data > 0);                                       /* chunk 0 carries the file */
 for (x = g.units - u; x < 384u; x++) CHECK(is_null_unit(av_mem + UB_CLIP_UNIT_BYTES * x));
 CHECK(aud.ev.fed_gen[0] == gen);
}

static void fail_copy(void) { cp.rc_next = -10101; }
static void fail_second_copy(void) { relock_script = fail_copy; }
static void short_copy(void) { cp.short_next = 1; }
static void short_second_copy(void) { relock_script = short_copy; }
static void reused_second_copy(void) { relock_script = realloc_avbuf; }

static void committed_prefix(void) {
 uint32_t h = bound_reader();
 uint64_t ret;
 script = serve_always;
 relock_script = fail_second_copy;
 CHECK(read_at(h,4096,2*UB_AUD_PACK_MAX,&ret) == 0xa004001au);
 CHECK(ret == 0xc0000 && cp.n == 2 && cp.at[1] == 8192);
 CHECK(aud.rd[0].orphan && !aud.host.facts.fed && !plan_a.failed);
 CHECK(!read_at(h,8192,UB_AUD_PACK_MAX,&ret) && ret == UB_AUD_PACK_MAX);
 CHECK(cp.n == 3 && cp.at[2] == 8192 && !aud.rd[0].orphan);
 h = bound_reader();
 script = serve_always;
 relock_script = short_second_copy;
 CHECK(read_at(h,4096,2*UB_AUD_PACK_MAX,&ret)==UB_AUD_PARTIAL && ret==0xc0000 && cp.n==2);
 h = bound_reader();
 script = serve_always;
 relock_script = reused_second_copy;
 CHECK(read_at(h,4096,2*UB_AUD_PACK_MAX,&ret)==UB_AUD_ABORT && !ret && cp.n==1);
}

static void cancel_at_next_relock(void) { relock_script = cancel_now; }
static void serve_then_cancel(void) { serve(); script = cancel_now; }
static void aud_f1_cancel_between_chunks(void) {
 uint32_t h, rc;
 uint64_t ret = 1;
 /* unbound (nulls, no file read): only each chunk's check guards its copy. Chunk 0 commits, then stock's cancel
  * lands before chunk 1's check: ABORT, ret 0, no second copy */
 reset();
 load(1, 2);
 start(2);
 h = open_r(0, 0);
 relock_script = cancel_at_next_relock;
 rc = read_at(h, 0, 0x240000u, &ret);
 CHECK(rc == UB_AUD_ABORT && ret == 0 && cp.n == 1 && cp.at[0] == 0 && relock_script == 0);
 CHECK(aud.rd[h - UB_AUD_HANDLE_BASE].h6 == UB_AUD_H6_IDLE);
 /* bound: the cancel comes while chunk 1 waits for its units: the place is nobody's then */
 h = bound_reader();
 gen.later_at = 90000 + UB_AUD_FILL_EDGE + AU_DUR;          /* the units of the next second are not there */
 script = serve_then_cancel;
 ret = 1;
 rc = read_at(h, 704u * 32u, 0x240000u, &ret);
 CHECK(rc == UB_AUD_ABORT && ret == 0 && cp.n == 1 && cp.at[0] == 704u * 32u);
 CHECK(plan_a.res.at == UB_RES_NONE && !plan_a.res.read && !plan_a.failed && plan_a.ref == 2);
}

static int fetches_at_close;
static void api_close_whole(void) {
 ub_aud_close_enter(&aud);
 ub_aud_close_leave(&aud, mm_open_id, 0);
 fetches_at_close = fetches;
}
static void aud_f1_load_dead_between_chunks(void) {
 /* stock's API_Close runs whole between chunk 0's production and its check: chunk 0 commits, the load is DEAD for
  * chunk 1, which is nulls of the geometry without a file read; the request completes and the plan stays healthy */
 uint32_t h = bound_reader(), u;
 uint64_t ret = 0;
 memset(av_mem, 0, sizeof av_mem);
 script = serve_always;
 relock_script = api_close_whole;
 CHECK(read_at(h, 0, 0x180000u, &ret) == 0 && ret == 0x180000u && cp.n == 2 && aud.load[0].state == UB_AUD_LOAD_DEAD);
 script = 0;
 expect_units(&plan_a, 0, 0, 0, 0, 128u, want_big);
 CHECK(!memcmp(av_mem, want_big, UB_AUD_PACK_MAX));
 for (u = 128u; u < 256u; u++) CHECK(is_null_unit(av_mem + UB_CLIP_UNIT_BYTES * u));
 CHECK(fetches == fetches_at_close && !plan_a.failed);
}

static int slow_ms;
static void serve_slowly(void) { clk += (uint64_t)slow_ms; serve(); script = serve_slowly; }
static void aud_f1_deadline_chunk(void) {
 /* each chunk waits by itself: a 3-segment request whose units take 0.9 s each is served as data (one bound for the whole
  * request would silence a healthy track at its third second) */
 uint32_t h = bound_reader();
 uint64_t ret = 0;
 memset(av_mem, 0, sizeof av_mem);
 slow_ms = 900;
 script = serve_slowly;
 CHECK(read_at(h, 0, 0x240000u, &ret) == 0 && ret == 0x240000u && cp.n == 3 && !plan_a.failed);
 script = 0;
 expect_units(&plan_a, 0, 0, 0, 0, 384u, want_big);
 CHECK(!memcmp(av_mem, want_big, 0x240000u));
}

static void aud_copy_retry(void) {
 /* libsdl answers busy twice for chunk 0: the read waits on its own wake (both stock mutexes released, first 20 ms,
  * then 40 ms), copies the same chunk again and completes: no ABORT, no plan failure */
 uint32_t h = bound_reader(), i, busy_waits = 0;
 uint64_t ret = 0;
 memset(av_mem, 0, sizeof av_mem);
 script = serve_always;
 cp.busy = 2;
 CHECK(read_at(h, 0, 0x180000u, &ret) == 0 && ret == 0x180000u && !plan_a.failed);
 script = 0;
 CHECK(cp.n == 4 && cp.at[0] == 0 && cp.at[1] == 0 && cp.at[2] == 0 && cp.at[3] == 4096u);
 for (i = 0; i < (uint32_t)n_wlog && i < 64u; i++)
  if (wlog_ms[i] == 20 || wlog_ms[i] == 40) { CHECK(wlog_ms[i] == (busy_waits ? 40u : 20u)); busy_waits++; CHECK(wlog_fd[i] == aud.rd[h - UB_AUD_HANDLE_BASE].wake_fd); }
 CHECK(busy_waits == 2 && !order_bad);                  /* each wait released and retook loader, then reader */
 expect_units(&plan_a, 0, 0, 0, 0, 256u, want_big);
 CHECK(!memcmp(av_mem, want_big, 0x180000u));
}

static uint32_t close_handle;                            /* reader passed to FsAvClose, also used by aud_h8_close_pending */
static int stop_kind, stop_woke;
static void stop_in_busy_wait(void) {
 struct pollfd pf = { aud.rd[0].wake_fd, POLLIN, 0 };
 if (stop_kind == 0) cancel_now();                       /* cancel the read */
 else if (stop_kind == 1) ub_aud_close_enter(&aud);      /* begin API_Close */
 else ub_aud_close(&aud, close_handle);                  /* close the reader */
 stop_woke = poll(&pf, 1, 0) == 1;                       /* the stop woke the very descriptor the read waits on */
}
static void cancel_at_cap(void) {
 if (n_wlog < 5) script = cancel_at_cap;
 else stop_in_busy_wait();
}
static void aud_backoff_cancel(void) {
 reset(); load(1,2); start(2);
 close_handle = open_r(0,0);
 stop_kind = stop_woke = 0;
 cp.busy = 6;
 script = cancel_at_cap;
 uint64_t ret = 1;
 CHECK(read_at(close_handle,0,0x180000u,&ret) == UB_AUD_ABORT && !ret && stop_woke);
 CHECK(cp.n == 5 && n_wlog == 5 && !order_bad);
 CHECK(wlog_ms[0]==20 && wlog_ms[1]==40 && wlog_ms[2]==80 && wlog_ms[3]==100 && wlog_ms[4]==100);
}
static void aud_copy_retry_stop(void) {
 /* libsdl keeps answering busy; a stop during the wait ends it: ABORT, ret 0, no further copy */
 uint64_t ret;
 for (stop_kind = 0; stop_kind < 3; stop_kind++) {
  reset();
  load(1, 2);
  start(2);
  close_handle = open_r(0, 0);                         /* unbound (nulls): the only waits are the busy ones */
  cp.busy = 3;
  stop_woke = 0;
  script = stop_in_busy_wait;
  ret = 1;
  CHECK(read_at(close_handle, 0, 0x180000u, &ret) == UB_AUD_ABORT && ret == 0 && cp.n == 1 && stop_woke);
  CHECK(n_wlog == 1 && last_wait_fd == aud.rd[0].wake_fd && last_wait_ms == UB_AUD_COPY_RETRY_MS && !order_bad);
  if (stop_kind == 1) ub_aud_close_leave(&aud, mm_open_id, UB_AUD_E_PAR);
  CHECK(stop_kind == 2 ? !aud.rd[0].open : aud.rd[0].h6 == UB_AUD_H6_IDLE);
 }
}

static void aud_h6_param_error(void) {
 /* requests CacheRead never makes: ERROR (stock stops Loader 1 until its next event), never ABORT (stock would repeat
  * it at once); no ticket, no file read, no copy. CacheRead's own bound, 62 segments, is served */
 uint32_t h = bound_reader(), t = aud.rd[h - UB_AUD_HANDLE_BASE].ticket;
 uint64_t ret = 1;
 f_lock(&loader_m[1]);
 CHECK(ub_hook_aud_fs_av_read(1, h, UB_CLIP_UNIT_BYTES, 1, 7, 0, &ret, 1) == (int)UB_AUD_ERROR && ret == 0);   /* size_hi */
 f_unlock(&loader_m[1]);
 ret = 1;
 CHECK(ub_aud_read(&aud, 0, h, UB_CLIP_UNIT_BYTES, 7, 0, &ret, 1) == UB_AUD_ERROR && ret == 0);   /* not Loader 1 */
 ret = 1;
 CHECK(ub_aud_read(&aud, 1, h, UB_CLIP_UNIT_BYTES, 7, 0, &ret, 0) == UB_AUD_ERROR && ret == 0);   /* its mutex not held */
 CHECK(read_at(h, 0, 0, &ret) == UB_AUD_ERROR);
 CHECK(read_at(h, 0, UB_CLIP_UNIT_BYTES + 192u, &ret) == UB_AUD_ERROR);                /* not whole units */
 CHECK(read_at(h, 16, UB_CLIP_UNIT_BYTES, &ret) == UB_AUD_ERROR);                       /* off the 32-packet grid */
 CHECK(read_at(h, 0, UB_AUD_READ_MAX + UB_CLIP_UNIT_BYTES, &ret) == UB_AUD_ERROR);      /* past CacheRead's bound */
 CHECK(read_at(h + 77u, 0, UB_CLIP_UNIT_BYTES, &ret) == UB_AUD_ERROR && ret == 0);      /* no reader */
 CHECK(aud.rd[h - UB_AUD_HANDLE_BASE].ticket == t && cp.n == 0 && fetches == 0 && aud.rd[h - UB_AUD_HANDLE_BASE].h6 == UB_AUD_H6_IDLE);
 script = serve_always;
 CHECK(read_at(h, 0, UB_AUD_READ_MAX, &ret) == 0 && ret == UB_AUD_READ_MAX && cp.n == 62 && !plan_a.failed);
 script = 0;
}

static void close_now(void) { ub_aud_close(&aud, close_handle); }
static void aud_h8_close_pending(void) {
 uint64_t ret;
 reset();
 load(1, 2);
 bind(0, &plan_a, 0);
 start(2);
 close_handle = open_r(0, 0);
 script = close_now;
 /* closed while reading: no copy, the slot closes at the read's exit and gives its plan back */
 CHECK(read_at(close_handle, 0, UB_CLIP_UNIT_BYTES, &ret) == UB_AUD_ABORT && cp.n == 0);
 CHECK(!aud.rd[close_handle - UB_AUD_HANDLE_BASE].open && aud.open_count[0] == 0 && plan_a.ref == 1);
}

static int parked_cancel_seen;
static void close_enter_then_cancel(void);
static void cancel_late(void) { parked_cancel_seen = cp.n == 0; cancel_now(); }
static void close_enter_then_cancel(void) { ub_aud_close_enter(&aud); script = cancel_late; }
static void aud_close_parks_until_cancel(void) {
 uint32_t h, w0;
 uint64_t ret, t0;
 reset();
 load(1, 2);
 bind(0, &plan_a, 0);
 start(2);
 h = open_r(0, 0);
 script = close_enter_then_cancel;
 t0 = clk;
 w0 = (uint32_t)waits;
 /* API_Close begins during the read: the read neither copies nor returns until stock's cancel */
 CHECK(read_at(h, 0, UB_CLIP_UNIT_BYTES, &ret) == UB_AUD_ABORT && cp.n == 0);
 CHECK(parked_cancel_seen && waits - (int)w0 == 2 && clk == t0);
 ub_aud_close_leave(&aud, mm_open_id, 0);
}

static void aud_load_dead_nulls(void) {
 uint32_t h;
 uint64_t ret;
 reset();
 load(1, 2);
 bind(0, &plan_a, 0);
 start(2);
 h = open_r(0, 0);
 /* E_PAR: nothing was closed, the load stays */
 ub_aud_close_enter(&aud);
 ub_aud_close_leave(&aud, mm_open_id, UB_AUD_E_PAR);
 CHECK(aud.load[0].state == UB_AUD_LOAD_LIVE && aud.cur == 0 && !aud.closing);
 ub_aud_close_enter(&aud);
 ub_aud_close_leave(&aud, mm_open_id, 0);
 CHECK(aud.load[0].state == UB_AUD_LOAD_DEAD && aud.cur == UB_AUD_NONE);
 /* a playlist stock still holds reaches its clips: nulls of their geometry, no read */
 CHECK(read_at(h, 0, UB_CLIP_UNIT_BYTES, &ret) == 0 && is_null_unit(copied) && fetches == 0);
 CHECK(!plan_a.failed && plan_a.res.at == UB_RES_NONE);  /* nothing was asked of the file */
 CHECK(!ub_aud_open(&aud, 0, 1, 0, &h) && !aud.rd[h - UB_AUD_HANDLE_BASE].serve);
}

/* ---------------------------------------------------------------- the hooks */

static uint32_t orig_calls;
static uint32_t o_getter(uint32_t idx, uint32_t *out) { orig_calls++; out[0] = 2; out[1] = 0x1100; out[2] = 0x81; out[3] = 3; out[4] = 1; return idx < 32 ? 0 : 2; }
static uint32_t o_decrypt(int n, int k, uint32_t c, uint32_t d, uint32_t e, uint32_t clip) { (void)n; (void)k; (void)c; (void)d; (void)e; (void)clip; orig_calls++; return 0xb00a0003u; }
static uint32_t o_path(uint32_t clip, uint32_t b, uint8_t *is_local, char *path) { (void)clip; (void)b; (void)is_local; (void)path; orig_calls++; return 5; }

static void aud_h9_by_clip(void) {
 uint32_t h;
 reset();
 ub_original_aud_set_decrypt = o_decrypt;
 load(2, 2);
 orig_calls = 0;
 /* the next element's clip (not current, no reader yet): decided by its number alone */
 CHECK(ub_hook_aud_set_decrypt(1, 0x100, 0, 0, 0, UB_CLIP_NAME_FIRST + 3u) == 0 && orig_calls == 0);
 CHECK(ub_hook_aud_set_decrypt(0, 0x100, 0, 0, 0, UB_CLIP_NAME_FIRST + 3u) == 0xb00a0003u && orig_calls == 1);
 CHECK(ub_hook_aud_set_decrypt(1, 0x100, 0, 0, 0, 1u) == 0xb00a0003u && orig_calls == 2);
 h = open_r(0, 0);
 (void)h;
 CHECK(ub_hook_aud_set_decrypt(1, 0x100, 0, 0, 0, 800u) == 0xb00a0003u && orig_calls == 3);
}

/* START is only the FsAvSetDecryptInfo call that returns to 0x130178 (ProcessStartRequest), on Loader 1, for a clip of ours */
static void aud_hook_start_ra(void) {
 uint32_t id, clip;
 reset();
 ub_original_aud_set_decrypt = o_decrypt;
 ub_aud_bind_start_ra = (void *)1;                    /* never this function's caller: every call here is another site's */
 load(1, 2);
 id = pick(0, &plan_a, 0);
 start(2);
 open_r(0, 0);
 clip = aud.load[aud.cur].first;
 orig_calls = 0;
 CHECK(ub_hook_aud_set_decrypt(1, 0x100, 0, 0, 0, clip) == 0 && orig_calls == 0 && !aud.ev.started && !judge(0));
 CHECK(ub_hook_aud_set_decrypt(0, 0x100, 0, 0, 0, clip) == 0xb00a0003u && orig_calls == 1 && !aud.ev.started);
 CHECK(!ub_aud_start(&aud, 800u) && !aud.ev.started);              /* a disc clip */
 CHECK(ub_aud_start(&aud, clip) && judge(0) && settled(id, UB_AUD_SETTLE_OK));
}

/* stock FsAllocAVBuf 0x103c34: allocating frees the old AVBuf and calls SDL AllocAVBuf, which may return
 * the id just freed (o_alloc_same); a cache hit keeps the AVBuf and calls nothing (o_alloc_keep) */
static uint32_t sdl_calls;
static int o_sdl(uint32_t *attr, uint32_t *out) { (void)attr; (void)out; sdl_calls++; return 0; }
static uint32_t o_alloc(int loader, int is_local, uint32_t *out) {
 uint32_t attr[7] = { 0 };
 (void)loader; (void)is_local;
 avbuf_word++;
 return (uint32_t)ub_hook_aud_sdl_alloc_avbuf(attr, out);
}
static uint32_t o_alloc_same(int loader, int is_local, uint32_t *out) {
 uint32_t attr[7] = { 0 };
 (void)loader; (void)is_local;
 return (uint32_t)ub_hook_aud_sdl_alloc_avbuf(attr, out);
}
static uint32_t o_alloc_keep(int loader, int is_local, uint32_t *out) { (void)loader; (void)is_local; (void)out; return 0; }
/* Loader 1 switches between a stock SubPath and our reserve and SDL hands back the same AVBuf id: the
 * allocation still counts (the commit's ABA check) and still says whose it is (FsAvSetSegmentType) */
static void aud_alloc_same_id_reused(void) {
 char path[0x400];
 uint8_t is_local = 0;
 uint32_t out[3], g;
 reset();
 ub_original_aud_open_path_info = o_path;
 ub_original_aud_sdl_alloc_avbuf = o_sdl;
 ub_original_aud_fs_alloc_avbuf = o_alloc_same;
 sdl_calls = 0;
 load(2, 2);
 g = aud.alloc_gen;
 CHECK(ub_hook_aud_open_path_info(UB_CLIP_NAME_FIRST + 3u, 0, &is_local, path) == 0);
 CHECK(ub_hook_aud_fs_alloc_avbuf(1, 1, out) == 0 && aud.alloc_gen == g + 1u && aud.avbuf_ours == 1 && sdl_calls == 1);
 CHECK(ub_hook_aud_open_path_info(800u, 0, &is_local, path) == 5);
 CHECK(ub_hook_aud_fs_alloc_avbuf(1, 0, out) == 0 && aud.alloc_gen == g + 2u && aud.avbuf_ours == 0);
 /* a cache hit allocates nothing: nothing changes */
 ub_original_aud_fs_alloc_avbuf = o_alloc_keep;
 CHECK(ub_hook_aud_fs_alloc_avbuf(1, 0, out) == 0 && aud.alloc_gen == g + 2u && aud.avbuf_ours == 0);
 /* another loader's SDL allocation on this thread is not Loader 1's */
 { uint32_t attr[7] = { 0 }; CHECK(!ub_hook_aud_sdl_alloc_avbuf(attr, out) && aud.alloc1_ran == 0); }
}
static void aud_hooks_path(void) {
 char path[0x400];
 uint8_t is_local = 0;
 uint32_t spn = 0, fd = 0, out[3];
 reset();
 ub_original_aud_open_path_info = o_path;
 ub_original_aud_fs_alloc_avbuf = o_alloc;
 ub_original_aud_sdl_alloc_avbuf = o_sdl;
 load(2, 2);
 orig_calls = 0;
 CHECK(ub_hook_aud_open_path_info(UB_CLIP_NAME_FIRST + 3u, 0, &is_local, path) == 0);
 CHECK(is_local == 1 && !strcmp(path, UB_AUD_PATH_TAG "90003") && aud.mark_tid == my_tid && orig_calls == 0);
 /* the mark serves the one allocation that follows; a later FsAllocAVBuf(1) with no OpenPathInfo first
  * (AVL_SetTitleType's ClearCache) is stock's own */
 CHECK(ub_hook_aud_fs_alloc_avbuf(1, 1, out) == 0 && aud.avbuf_ours == 1 && aud.mark_tid == 0);
 CHECK(ub_hook_aud_fs_alloc_avbuf(1, 0, out) == 0 && aud.avbuf_ours == 0);
 CHECK(ub_hook_aud_open_path_info(UB_CLIP_NAME_FIRST + 3u, 0, &is_local, path) == 0 && aud.mark_tid == my_tid);
 CHECK(ub_hook_aud_get_spn_size(path, &spn) == 0);
 {
  struct ub_clip_geom g;
  uint8_t v[4];
  ub_aud_load_geom(&aud, 0, 1, &g, v);
  CHECK(spn == 32u * g.units);
 }
 start(3);
 /* the loader had a device (no FsAllocAVBuf): FsAvOpen ends the sequence and its mark */
 CHECK(ub_hook_aud_fs_av_open(1, path, &fd) == 0 && ub_aud_is_handle(&aud, fd) && aud.mark_tid == 0);
 CHECK(aud.rd[fd - UB_AUD_HANDLE_BASE].r == 1 && aud.rd[fd - UB_AUD_HANDLE_BASE].k == 1);
 CHECK(ub_hook_aud_fs_av_open(0, path, &fd) == UB_AUD_ERROR);
 /* a disc clip on the same thread clears the mark */
 CHECK(ub_hook_aud_open_path_info(800u, 0, &is_local, path) == 5 && aud.mark_tid == 0);
}

/* Stock 1.82/1.85 0x136f2e leaves the previous tag on CNT. Model
 * the shared PTS entry and 0x105ecc's tag and monotonicity checks. */
static struct {
 uint32_t writer[0x1f4/4], elem[0x5c/4], entry[8];
 unsigned order;
 int rc;
} wtr;

static void pts_lock(void *p) {
 aud_not_held();
 CHECK(p == wtr.entry && !wtr.order);
 wtr.order = 1;
 errno = EBUSY;
}
static int pts_set(uint32_t loader, uint32_t in) {
 CHECK(wtr.order == 1 && loader == 1 && in == 524280);
 CHECK(wtr.entry[6] == (((uint8_t *)wtr.writer)[0x1d6] ? 0xaaaaaa00 : 0xaaaaaa07));
 CHECK(wtr.entry[7] == 2378400);
 wtr.order = 12;
 return wtr.rc;
}
static void pts_unlock(void *p) {
 CHECK(p == wtr.entry && (wtr.order == 1 || wtr.order == 12));
 if (wtr.order == 12 && !wtr.rc)
  CHECK(wtr.entry[6] == (0xaaaaaa00 | ((uint8_t *)wtr.writer)[0x1d6]) && wtr.entry[7] == 524280);
 wtr.order = 10*wtr.order+3;
 errno = EIO;
}
static uint32_t dummy_original(void *p) {
 CHECK(p == wtr.writer && errno == EAGAIN);
 CHECK(!wtr.order || wtr.order == 13 || wtr.order == 123);
 wtr.order = 10*wtr.order+4;
 errno = ENOENT;
 return 0xa0040001;
}
static void dummy_setup(uint32_t kind) {
 reset();
 ub_aud_alloc_avbuf(&aud,1,1);
 memset(&wtr,0,sizeof wtr);
 wtr.writer[0] = 1;
 wtr.writer[0x1f0/4] = kind;
 wtr.writer[0x140/4] = 524280;
 const uint8_t *elem = (const uint8_t *)wtr.elem;
 memcpy((uint8_t *)wtr.writer+0x130,&elem,sizeof elem);
 wtr.elem[0x58/4] = UB_AUD_HANDLE_BASE+UB_AUD_READERS-1;
 wtr.entry[6] = 0xaaaaaa07;
 wtr.entry[7] = 2378400;
 ub_original_aud_wtr_dummy = dummy_original;
 ub_aud_bind_pts_entry1 = (uint8_t *)wtr.entry;
 ub_aud_bind_set_pts_mode = pts_set;
 ub_aud_bind_lock = pts_lock;
 ub_aud_bind_unlock = pts_unlock;
}
static void dummy_call(unsigned order) {
 errno = EAGAIN;
 uint32_t rc = ub_hook_aud_wtr_dummy(wtr.writer);
 CHECK(errno == ENOENT && rc == 0xa0040001 && wtr.order == order);
 ub_aud_bind_lock = ub_aud_bind_unlock = NULL;
 ub_aud_bind_pts_entry1 = NULL;
 ub_aud_bind_set_pts_mode = NULL;
 ub_original_aud_wtr_dummy = NULL;
}

static void wtr_seek(void) {
 /* 00415 PI 7 -> 8. The 2 s PCR stop model predicts the last
  * measured APTS inside a single 4096-packet copy. */
 struct ub_clip_geom g;
 CHECK(!ub_clip_geom_make(524280,3161289,56707897,1049352,&g));
 CHECK(ub_clip_stc27(&g,36150*32+2)/600 < 2378400+90000);
 CHECK(ub_clip_stc27(&g,36183*32+2)/600 > 2378400+90000);
 CHECK(((122222*480-56183617)&~15) == 2482928);
 for (unsigned kind=2; kind<=3; kind++) {
  dummy_setup(kind);
  if (kind == 2) wtr.elem[0x58/4] = UB_AUD_HANDLE_BASE;
  dummy_call(1234);
  CHECK(wtr.entry[6] == 0xaaaaaa00 && wtr.entry[7] == g.in);
  uint32_t accepted = 0;
  for (uint32_t j=118142; j<123636; j++) {
   uint32_t pts = (j*480 + g.in - g.f) & ~15u;
   if (!(wtr.entry[6]&7) && wtr.entry[7] < pts) { wtr.entry[7] = pts; accepted++; }
  }
  CHECK(accepted == 5494 && wtr.entry[7] == 3161168);
 }
}
static void wtr_inert(void) {
 for (unsigned i=0; i<10; i++) {
  dummy_setup(2);
  switch (i) {
   case 0: wtr.writer[0] = 0; break; /* main disc */
   case 1: wtr.writer[0x1f0/4] = 0; break; /* cc 1, including a sole item */
   case 2: wtr.writer[0x1f0/4] = 4; break; /* flush */
   case 3: ub_aud_alloc_avbuf(&aud,1,0); break;
   case 4: wtr.elem[0x58/4] = 3; break; /* stock, cached AVBuf */
   case 5: wtr.elem[0x58/4] = UB_AUD_HANDLE_BASE+UB_AUD_READERS; break;
   case 6: memset((uint8_t *)wtr.writer+0x130,0,sizeof(void *)); break;
   case 7: ub_aud_bind_pts_entry1 = NULL; break;
   case 8: ub_aud_bind_set_pts_mode = NULL; break;
   case 9: aud.ready = 0; break;
  }
  dummy_call(4);
  aud.ready = 1;
  CHECK(wtr.entry[6] == 0xaaaaaa07 && wtr.entry[7] == 2378400);
 }
}
static void wtr_commit(void) {
 dummy_setup(3);
 wtr.rc = 4;
 dummy_call(1234);
 CHECK(wtr.entry[6] == 0xaaaaaa07 && wtr.entry[7] == 2378400);
 dummy_setup(2);
 wtr.entry[6] = 0xaaaaaa00; /* SML already reset, progress must survive */
 wtr.entry[7] = 524528;
 dummy_call(134);
 CHECK(wtr.entry[6] == 0xaaaaaa00 && wtr.entry[7] == 524528);
 dummy_setup(2);
 wtr.entry[6] = 0xaaaaaa00;
 ((uint8_t *)wtr.writer)[0x1d6] = 1; /* PI 8 -> 9 */
 dummy_call(1234);
 CHECK(wtr.entry[6] == 0xaaaaaa01 && wtr.entry[7] == 524280);
}

static void aud_hook_getter(void) {
 uint32_t out[5];
 reset();
 ub_original_aud_getter = o_getter;
 ub_aud_bind_getter_start_ra = (void *)1;             /* never this function's caller: every call is a writer call */
 load(1, 2);
 bind(0, &plan_b, 0);
 CHECK(ub_hook_aud_getter(2, out) == 0 && out[0] == 2 && out[1] == 0x1100 && out[2] == 0x82 && out[3] == 6);
 CHECK(aud.starting_slot == UB_AUD_NONE);
 CHECK(ub_hook_aud_getter(1, out) == 0 && out[2] == 0x81 && out[3] == 3);
}

/* ---------------------------------------------------------------- IFO open and size hooks */

static uint8_t mpls_file[1u << 16];
static uint32_t mpls_len, vfs_closed, orig_open_rc;
static int vfs_fd = 1000;
static uint32_t vfs_pos;
static int v_open(const char *p, uint32_t mode) { (void)p; (void)mode; vfs_pos = 0; return vfs_fd; }
static int v_read(int fd, void *b, uint32_t n) { uint32_t k = mpls_len - vfs_pos < n ? mpls_len - vfs_pos : n; (void)fd; memcpy(b, mpls_file + vfs_pos, k); vfs_pos += k; return (int)k; }
static int v_close(int fd) { (void)fd; vfs_closed++; return 0; }
/* the path 0xef1c0 opened instead when the VFS open failed (0xef268 then stores that one at +0x10000), or 0 */
static const char *o_ifo_alt;
/* the errno the original found at entry; the one it leaves on success (0: untouched) */
static int orig_seen_errno, orig_ok_errno;
static int o_ifo_open(void *reader, void *path, uint32_t mode) {
 orig_seen_errno = errno;
 if (orig_open_rc) { errno = EIO; return (int)orig_open_rc; }
 if (orig_ok_errno) errno = orig_ok_errno;
 memset((uint8_t *)reader + IFO_PATH, 0, IFO_PATH_MAX);
 strncpy((char *)reader + IFO_PATH, o_ifo_alt ? o_ifo_alt : (const char *)path, IFO_PATH_MAX - 1u);
 *(int *)((uint8_t *)reader + IFO_FD) = 777;
 *(uint32_t *)((uint8_t *)reader + IFO_FD - 4u) = mode;
 return 0;
}
/* 0xd13b8 on the disc: the disc file's size (the fake disc's playlist), counted */
static int64_t o_size_answer = 184;
static int o_size_calls;
static int64_t o_ifo_size(const char *path) { (void)path; o_size_calls++; return o_size_answer; }

static uint8_t *wp;
static void w8(uint32_t v) { *wp++ = (uint8_t)v; }
static void w16(uint32_t v) { w8(v >> 8); w8(v); }
static void w32(uint32_t v) { w16(v >> 16); w16(v); }
static void wraw(const void *p, uint32_t n) { memcpy(wp, p, n); wp += n; }
static void patch16(uint8_t *at, uint32_t v) { at[0] = (uint8_t)(v >> 8); at[1] = (uint8_t)v; }
static void patch32(uint8_t *at, uint32_t v) { at[0] = (uint8_t)(v >> 24); at[1] = (uint8_t)(v >> 16); at[2] = (uint8_t)(v >> 8); at[3] = (uint8_t)v; }
static void audio_entry(uint32_t pid) { w8(9); w8(1); w16(pid); w32(0); w16(0); w8(5); w8(0x81); w8(0x61); wraw("eng", 3); }
/* a playlist of P PlayItems, n_d AC-3 streams each, no SubPath, no mark */
static uint32_t mk_parts(uint32_t P, uint32_t n_d, uint32_t first) {
 uint8_t *pl_len;
 uint32_t k, j, pl, mark;
 wp = mpls_file;
 wraw("MPLS0300", 8); w32(0); w32(0); w32(0); for (k = 0; k < 20; k++) w8(0);
 w32(14); w8(0); w8(1); w16(0); for (k = 0; k < 8; k++) w8(0); w16(0x4000);
 pl = (uint32_t)(wp - mpls_file);
 pl_len = wp; w32(0); w16(0); w16(P); w16(0);
 for (k = 0; k < P; k++) {
  uint8_t *pi_len = wp, *stn_len;
  w16(0); wraw("00001M2TS", 9); w16(1); w8(0); w32(45000u * 600u + 450000u * k); w32(45000u * 630u + 450000u * k);
  for (j = 0; j < 8; j++) w8(0);
  w8(0); w8(0); w16(0);
  stn_len = wp; w16(0); w16(0);
  uint32_t count = k ? n_d : first;
  w8(1); w8(count); w8(0); w8(0); w8(0); w8(0); w8(0); for (j = 0; j < 5; j++) w8(0);
  w8(9); w8(1); w16(0x1011); w32(0); w16(0); w8(5); w8(0x1b); w8(0x61); w8(0); w16(0);
  for (j = 0; j < count; j++) audio_entry(0x1100 + j);
  patch16(stn_len, (uint32_t)(wp - stn_len - 2));
  patch16(pi_len, (uint32_t)(wp - pi_len - 2));
 }
 patch32(pl_len, (uint32_t)(wp - pl_len - 4));
 mark = (uint32_t)(wp - mpls_file);
 w32(2); w16(0);
 patch32(mpls_file + 8, pl); patch32(mpls_file + 12, mark); patch32(mpls_file + 16, 0);
 return (uint32_t)(wp - mpls_file);
}

static uint32_t mk_mpls(uint32_t P, uint32_t n_d) { return mk_parts(P,n_d,n_d); }

static uint8_t ifo_reader[0x10420];
static uint8_t readback[1u << 20];
static uint32_t read_fd(int fd) { uint32_t n = 0; ssize_t k; while ((k = read(fd, readback + n, sizeof readback - n)) > 0) n += (uint32_t)k; return n; }

static void parts_log(void) {
 char path[0x400] = "/mnt/odd/BDMV/PLAYLIST/00800.mpls";
 reset();
 ub_original_aud_ifo_open = o_ifo_open;
 ub_aud_bind_vfs_open = v_open; ub_aud_bind_vfs_read = v_read; ub_aud_bind_vfs_close = v_close;
 mpls_len = mk_parts(2,2,0);
 orig_open_rc = 0;
 ub_aud_set_inject(&aud,1);
 unsigned first = log_at;
 CHECK(!ub_hook_aud_ifo_open(ifo_reader,path,1) && aud.n_loads == 1);
 close(*(int *)(ifo_reader + IFO_FD));
 unsigned found = 0, counts_seen = 0;
 for (; first < log_at; first++) {
  found += !!strstr(log_ring[first&7],"2 parts, up to 2 disc audio streams");
  counts_seen += !!strstr(log_ring[first&7],"pl=00800 P=2 M=0 k=0 n/cc=0/1,2/1 result=composed");
 }
 CHECK(found == 1 && counts_seen == 1 && aud.load[0].n_d == 2);
}

static void counts(void) {
 struct ub_clip_mpls m;
 uint32_t n = mk_parts(255,2,0);
 CHECK(!ub_clip_mpls_parse(mpls_file,n,&m) && m.parsed==255);
 unsigned before = log_at;
 part_log(42,&m,"composed");
 CHECK(log_at-before==16 && strstr(last_log,"pl=00042 P=255 M=0 k=240 n/cc="));
 CHECK(strstr(last_log,"n/cc=2/1,2/1,2/1,2/1,2/1,2/1,2/1,2/1,2/1,2/1,2/1,2/1,2/1,2/1,2/1 result=composed"));
 n = mk_parts(3,2,0);
 CHECK(!ub_clip_mpls_parse(mpls_file,n,&m));
 patch16(mpls_file+m.pi[1].off,65535);
 CHECK(ub_clip_mpls_parse(mpls_file,n,&m) == UB_CLIP_R_MALFORMED);
 part_log(2,&m,"malformed");
 CHECK(strstr(last_log,"P=3 M=0 k=0 n/cc=0/1,...? result=malformed"));
 CHECK(ub_clip_mpls_parse(mpls_file,4,&m) == UB_CLIP_R_MALFORMED);
 part_log(2,&m,"malformed");
 CHECK(strstr(last_log,"P=? M=? n/cc=? result=malformed"));
 char path[0x400] = "/mnt/odd/BDMV/PLAYLIST/00800.mpls";
 reset();
 ub_original_aud_ifo_open = o_ifo_open;
 ub_aud_bind_vfs_open = v_open; ub_aud_bind_vfs_read = v_read; ub_aud_bind_vfs_close = v_close;
 ub_aud_set_inject(&aud,1);
 mpls_len = mk_mpls(2,0);
 orig_open_rc = 0;
 CHECK(!ub_hook_aud_ifo_open(ifo_reader,path,1) && !aud.n_loads);
 CHECK(strstr(log_ring[(log_at-2)&7],"pl=00800 P=2 M=0 k=0 n/cc=0/1,0/1 result=no disc audio"));
 mpls_len = mk_mpls(2,2);
 orig_open_rc = 0x55;
 CHECK(ub_hook_aud_ifo_open(ifo_reader,path,1) == 0x55 && !aud.n_loads);
 CHECK(strstr(last_log,"pl=00800 P=2 M=0 k=0 n/cc=2/1,2/1 result=stock open"));
 orig_open_rc = 0;
}

static void h1_compose_and_clpi(void) {
 char path[0x400] = "/mnt/odd/BDMV/PLAYLIST/00800.mpls";
 struct ub_clip_mpls *m = malloc(sizeof *m);
 struct ub_clip_clpi c;
 uint32_t n;
 int fd;
 reset();
 ub_original_aud_ifo_open = o_ifo_open;
 ub_aud_bind_vfs_open = v_open; ub_aud_bind_vfs_read = v_read; ub_aud_bind_vfs_close = v_close;
 mpls_len = mk_mpls(3, 2);
 orig_open_rc = 0; vfs_closed = 0;
 /* injection off: stock's playlist, no load */
 CHECK(ub_hook_aud_ifo_open(ifo_reader, path, 1) == 0 && aud.n_loads == 0);
 CHECK(*(int *)(ifo_reader + IFO_FD) == 777);
 ub_aud_set_inject(&aud, 1);
 CHECK(ub_hook_aud_ifo_open(ifo_reader, path, 1) == 0 && aud.n_loads == 1 && aud.cur == 0);
 fd = *(int *)(ifo_reader + IFO_FD);
 CHECK(fd != 777 && fd >= 0 && vfs_closed == 2);        /* our separate read, then stock's descriptor */
 n = read_fd(fd);
 close(fd);
 CHECK(!ub_clip_mpls_parse(readback, n, m) && m->n_pi == 3 && m->pi[0].n_audio == 4 && m->n_sp == 2);
 /* the clip information of reserve 1, PlayItem 2 */
 strcpy(path, "/mnt/odd/BDMV/CLIPINF/90005.clpi");
 memset(ifo_reader, 0, 0x10000);
 orig_open_rc = 0x55;                                     /* the disc has no such file: the original would fail */
 CHECK(ub_hook_aud_ifo_open(ifo_reader, path, 3) == 0);
 CHECK(!strcmp((char *)ifo_reader + IFO_PATH, path) && *(uint32_t *)(ifo_reader + IFO_FD - 4u) == 3);
 CHECK(*(uint32_t *)(ifo_reader + IFO_FD - 0x10u) == (uint32_t)(uintptr_t)ifo_reader && *(uint32_t *)(ifo_reader + IFO_FD - 8u) == 0);
 fd = *(int *)(ifo_reader + IFO_FD);
 n = read_fd(fd);
 close(fd);
 memset(&c, 0, sizeof c);
 CHECK(!ub_clip_clpi_parse(readback, n, &c) && c.pres_start == 45000u * 600u + 900000u && c.pid == UB_CLIP_PID);
 /* a clip of another disc: the original */
 disc(present);
 CHECK(ub_hook_aud_ifo_open(ifo_reader, path, 3) == 0x55);
 /* the original's own failure: no load is made, the names stay free */
 disc(present);
 strcpy(path, "/mnt/odd/BDMV/PLAYLIST/00801.mpls");
 CHECK(ub_hook_aud_ifo_open(ifo_reader, path, 1) == 0x55 && aud.n_loads == 1 && aud.cur == UB_AUD_NONE);
 CHECK(ub_aud_names_find(&aud, 6) == UB_CLIP_NAME_FIRST + 6u);
 /* an ineligible playlist (31 disc streams): stock's own, no current load */
 orig_open_rc = 0;
 mpls_len = mk_mpls(1, 31);
 CHECK(ub_hook_aud_ifo_open(ifo_reader, path, 1) == 0 && *(int *)(ifo_reader + IFO_FD) == 777 && aud.n_loads == 1);
 /* No disc audio in any part: stock's own, with its own word in the log */
 mpls_len = mk_mpls(3, 0);
 last_log[0] = 0;
 CHECK(ub_hook_aud_ifo_open(ifo_reader, path, 1) == 0 && *(int *)(ifo_reader + IFO_FD) == 777 && aud.n_loads == 1);
 CHECK(aud.cur == UB_AUD_NONE && strstr(last_log, "not served (no disc audio)") != 0);
 free(m);
}

/* Closing the session makes its slots reusable. Skip the first slot while a reader
 * still holds it and reuse the next one without growing the table. */
static void loads_recycled(void) {
 uint32_t i, l;
 reset();
 for (i = 0; i < UB_AUD_LOADS; i++) CHECK(load(1, 2) == i);
 CHECK(ub_aud_loads_full(&aud));
 ub_aud_close_leave(&aud, mm_open_id, 0);   /* All loads for this session become dead. */
 CHECK(!ub_aud_loads_full(&aud));
 aud.rd[0].open = 1; aud.rd[0].load = 0;   /* a reader still holds the first dead load */
 l = load(1, 2);
 aud.rd[0].open = 0;
 CHECK(l == 1 && aud.n_loads == UB_AUD_LOADS && aud.cur == l && aud.load[l].state == UB_AUD_LOAD_LIVE);
}
/* Resume after HOME (playlist hold). The first playlist of an apl_bdv opens before the payload's thread exists: with
 * selection, the open starts it and waits (the test's clock, 10 ms steps), at most 3 s from the session's first open,
 * while the audio side is coming; never without selection. */
static volatile uint32_t *hold_pce;
static uint64_t inject_at;
static void hold_inject(void) { if (hold_ms >= inject_at) ub_aud_set_inject(&aud, 1); }
static int hold_open_case(int selected, uint8_t running, int started, uint64_t inject) {
 char path[0x400] = "/mnt/odd/BDMV/PLAYLIST/00415.mpls";
 reset();
 ub_original_aud_ifo_open = o_ifo_open;
 ub_aud_bind_vfs_open = v_open; ub_aud_bind_vfs_read = v_read; ub_aud_bind_vfs_close = v_close;
 mpls_len = mk_mpls(3, 2);
 orig_open_rc = 0;
 hold_pce = ub_precision_pce_state;
 ub_precision_pce_state = selected ? (volatile uint32_t *)(uintptr_t)0x89e594u : NULL;
 aud.host.running = running; boot_started = started; boot_calls = hold_steps = 0;
 hold_ms = 1000; inject_at = inject; hold_script = hold_inject;
 int rc = ub_hook_aud_ifo_open(ifo_reader, path, 1);
 return rc;
}
static int in_ring(const char *a, const char *b) {   /* one of the last eight lines holds both */
 for (unsigned i = 0; i < 8; i++) if (strstr(log_ring[i], a) && strstr(log_ring[i], b)) return 1;
 return 0;
}
static void hold_done(void) { ub_precision_pce_state = hold_pce; hold_script = 0; aud.host.running = AH_NEW; }
static void no_hold_without_selection(void) {
 CHECK(hold_open_case(0, AH_STARTING, 1, UINT64_MAX) == 0 && !boot_calls && !hold_steps && !aud.n_loads && !last_log[0]);
 hold_done();
}
static void first_open_waits_for_inject(void) {
 CHECK(hold_open_case(1, AH_STARTING, 2, 1200) == 0 && boot_calls == 1 && aud.n_loads == 1);
 CHECK(in_ring("playlist 00415 composed", "waited 200 ms"));
 hold_done();
}
static void first_open_bound(void) {
 CHECK(hold_open_case(1, AH_STARTING, 2, UINT64_MAX) == 0 && !aud.n_loads && *(int *)(ifo_reader + IFO_FD) == 777);
 CHECK(strstr(last_log, "playlist 00415 not served (audio side not ready: starting, waited 3000 ms)") != 0);
 hold_done();
}
static void hold_budget_per_session(void) {
 char path[0x400] = "/mnt/odd/BDMV/PLAYLIST/00415.mpls";
 hold_open_case(1, AH_STARTING, 2, UINT64_MAX);
 CHECK(hold_steps == 300);
 hold_steps = 0; last_log[0] = 0;
 CHECK(ub_hook_aud_ifo_open(ifo_reader, path, 1) == 0 && !hold_steps && !strstr(last_log, "not served"));
 mm_open_id = 8;                                /* a new MM session: a new budget */
 CHECK(ub_hook_aud_ifo_open(ifo_reader, path, 1) == 0 && hold_steps == 300);
 mm_open_id = 7;
 hold_done();
}
static void hold_ends_when_stopped(void) {
 CHECK(hold_open_case(1, AH_STOPPED, 2, UINT64_MAX) == 0 && !hold_steps && strstr(last_log, "waited 0 ms"));
 hold_done();
 CHECK(hold_open_case(1, AH_STOPPING, 2, UINT64_MAX) == 0 && !hold_steps);
 hold_done();
}
static void hold_ends_when_start_fails(void) {
 CHECK(hold_open_case(1, AH_NEW, 0, UINT64_MAX) == 0 && boot_calls == 1 && !hold_steps);   /* the thread was not created */
 hold_done();
 CHECK(hold_open_case(1, AH_NEW, 1, UINT64_MAX) == 0 && hold_steps == 300);                  /* in flight: it may still come */
 hold_done();
}
/* The not-served line once per MM session and reason; a host that will not come is "stopped", not "starting". */
static void not_served_once(void) {
 char path[0x400] = "/mnt/odd/BDMV/PLAYLIST/00415.mpls";
 CHECK(hold_open_case(1, AH_STARTING, 2, UINT64_MAX) == 0 && strstr(last_log, "starting, waited 3000 ms"));
 last_log[0] = 0;
 CHECK(ub_hook_aud_ifo_open(ifo_reader, path, 1) == 0 && !strstr(last_log, "not served"));
 hold_done();
 CHECK(hold_open_case(1, AH_STOPPED, 2, UINT64_MAX) == 0 &&
       strstr(last_log, "not served (audio side not ready: stopped, waited 0 ms)"));
 hold_done();
}
static void budget_spans_early_open(void) {
 char path[0x400] = "/mnt/odd/BDMV/PLAYLIST/00415.mpls";
 hold_open_case(1, AH_NEW, 0, UINT64_MAX);                  /* an information open before the thread is in flight: no wait */
 CHECK(!hold_steps && !aud.n_loads);
 hold_ms = 2000; boot_started = 2; aud.host.running = AH_STARTING; inject_at = 2500;
 CHECK(ub_hook_aud_ifo_open(ifo_reader, path, 1) == 0 && aud.n_loads == 1 && in_ring("composed", "waited 500 ms"));
 hold_done();
}
/* A full load table (32 live composed opens) is its own reason, not "names"; a failed original
 * keeps its errno across our log line. */
static void h1_loads_full_reason(void) {
 char path[0x400] = "/mnt/odd/BDMV/PLAYLIST/00800.mpls";
 uint32_t i;
 reset();
 ub_original_aud_ifo_open = o_ifo_open;
 ub_aud_bind_vfs_open = v_open; ub_aud_bind_vfs_read = v_read; ub_aud_bind_vfs_close = v_close;
 ub_aud_set_inject(&aud, 1);
 mpls_len = mk_mpls(1, 2);
 orig_open_rc = 0;
 for (i = 0; i < UB_AUD_LOADS; i++) CHECK(load(1, 2) == i);
 last_log[0] = 0;
 CHECK(ub_hook_aud_ifo_open(ifo_reader, path, 1) == 0 && aud.n_loads == UB_AUD_LOADS && aud.cur == UB_AUD_NONE);
 CHECK(strstr(last_log, "not served (loads)") != 0);
 CHECK(*(int *)(ifo_reader + IFO_FD) == 777);            /* stock's own playlist */
 /* the original fails: its errno reaches the caller, not the log's */
 orig_open_rc = 0x55;
 errno = 0;
 CHECK(ub_hook_aud_ifo_open(ifo_reader, path, 1) == 0x55 && errno == EIO);
 orig_open_rc = 0;
 /* the original succeeds on a playlist left to stock: it finds the caller's errno, and its own reaches the caller */
 orig_ok_errno = EIO;
 errno = EDOM;
 CHECK(ub_hook_aud_ifo_open(ifo_reader, path, 1) == 0 && orig_seen_errno == EDOM && errno == EIO);
 orig_ok_errno = 0;
}

/* Between an MM open and the io worker's CLIPINF answer the open hook composes nothing, and says why: "disc". */
static void h1_disc_not_known_reason(void) {
 char path[0x400] = "/mnt/odd/BDMV/PLAYLIST/00800.mpls";
 reset();
 ub_original_aud_ifo_open = o_ifo_open;
 ub_aud_bind_vfs_open = v_open; ub_aud_bind_vfs_read = v_read; ub_aud_bind_vfs_close = v_close;
 ub_aud_set_inject(&aud, 1);
 mpls_len = mk_mpls(1, 2);
 orig_open_rc = 0;
 ub_aud_disc_post(&aud);
 last_log[0] = 0;
 CHECK(ub_hook_aud_ifo_open(ifo_reader, path, 1) == 0 && aud.n_loads == 0 && strstr(last_log, "not served (disc)") != 0);
 ub_aud_disc_answer(&aud, ub_aud_disc_wanted(&aud), present, 0);
 CHECK(ub_hook_aud_ifo_open(ifo_reader, path, 1) == 0 && aud.n_loads == 1);
}

/* The descriptor the open hook put in the reader: its bytes counted, closed. */
static uint32_t served_len(void) { int fd = *(int *)(ifo_reader + IFO_FD); uint32_t n = read_fd(fd); close(fd); return n; }

/* Stock sizes each IFO read by path (0xd13b8), even if the open hook replaced the descriptor. The
 * size of what the open hook served answers only the same thread and the same path, once; anything else gets the disc's. */
static void h1s_size_pairing(void) {
 char path[0x400] = "/mnt/odd/BDMV/PLAYLIST/00800.mpls", other[0x400] = "/mnt/odd/BDMV/PLAYLIST/00801.mpls";
 char cpath[0x400] = "/mnt/odd/BDMV/CLIPINF/90005.clpi", disc_clpi[0x400] = "/mnt/odd/BDMV/CLIPINF/00001.clpi";
 char alt[0x400] = "/mnt/odd/BDMV/BACKUP/PLAYLIST/00800.mpls";
 uint32_t n, c;
 reset();
 ub_original_aud_ifo_open = o_ifo_open;
 ub_original_aud_ifo_size = o_ifo_size;
 ub_aud_bind_vfs_open = v_open; ub_aud_bind_vfs_read = v_read; ub_aud_bind_vfs_close = v_close;
 mpls_len = mk_mpls(3, 2);
 orig_open_rc = 0; o_ifo_alt = 0; o_size_answer = 184; o_size_calls = 0; my_tid = 42;
 /* nothing recorded, then stock's own playlist (injection off): the disc's size */
 CHECK(ub_hook_aud_ifo_size(path) == 184 && o_size_calls == 1);
 CHECK(ub_hook_aud_ifo_open(ifo_reader, path, 1) == 0 && *(int *)(ifo_reader + IFO_FD) == 777);
 CHECK(ub_hook_aud_ifo_size(path) == 184 && o_size_calls == 2);
 /* composed: the memfd's size, for this thread and this path only, once */
 ub_aud_set_inject(&aud, 1);
 CHECK(ub_hook_aud_ifo_open(ifo_reader, path, 1) == 0 && aud.n_loads == 1);
 n = served_len();
 CHECK(n > mpls_len);
 my_tid = 43;
 CHECK(ub_hook_aud_ifo_size(path) == 184);                         /* another thread */
 my_tid = 42;
 CHECK(ub_hook_aud_ifo_size(other) == 184);                        /* another path: the record stays */
 CHECK(ub_hook_aud_ifo_size(path) == (int64_t)n && o_size_calls == 4);
 CHECK(ub_hook_aud_ifo_size(path) == 184 && o_size_calls == 5);    /* once */
 /* our clip information (reserve 1, PlayItem 2): the disc has no such file, its stat fails */
 o_size_answer = -1;
 CHECK(ub_hook_aud_ifo_open(ifo_reader, cpath, 3) == 0);
 c = served_len();
 CHECK(c > 0 && ub_hook_aud_ifo_size(cpath) == (int64_t)c);
 /* a record stock never asked for ends at this thread's next open that serves nothing */
 CHECK(ub_hook_aud_ifo_open(ifo_reader, cpath, 3) == 0 && served_len() == c);
 CHECK(ub_hook_aud_ifo_open(ifo_reader, disc_clpi, 3) == 0 && *(int *)(ifo_reader + IFO_FD) == 777);
 CHECK(ub_hook_aud_ifo_size(cpath) == -1);
 /* another thread's open that serves nothing leaves this thread's record */
 CHECK(ub_hook_aud_ifo_open(ifo_reader, cpath, 3) == 0 && served_len() == c);
 my_tid = 43;
 CHECK(ub_hook_aud_ifo_open(ifo_reader, disc_clpi, 3) == 0);
 my_tid = 42;
 CHECK(ub_hook_aud_ifo_size(cpath) == (int64_t)c);
 /* one record: a later serve on another thread replaces it, and this thread gets the disc's answer */
 CHECK(ub_hook_aud_ifo_open(ifo_reader, cpath, 3) == 0 && served_len() == c);
 my_tid = 43;
 CHECK(ub_hook_aud_ifo_open(ifo_reader, cpath, 3) == 0 && served_len() == c);
 my_tid = 42;
 CHECK(ub_hook_aud_ifo_size(cpath) == -1);
 my_tid = 43;
 CHECK(ub_hook_aud_ifo_size(cpath) == (int64_t)c);
 my_tid = 42;
 /* not ready (the feature off): the original, the record unused */
 CHECK(ub_hook_aud_ifo_open(ifo_reader, cpath, 3) == 0 && served_len() == c);
 __atomic_store_n(&aud.ready, 0, __ATOMIC_RELEASE);
 CHECK(ub_hook_aud_ifo_size(cpath) == -1);
 __atomic_store_n(&aud.ready, 1, __ATOMIC_RELEASE);
 /* stock's open of the playlist failed after we composed: this thread's record ends, none is made */
 orig_open_rc = 0x55;
 CHECK(ub_hook_aud_ifo_open(ifo_reader, path, 1) == 0x55);
 CHECK(ub_hook_aud_ifo_size(cpath) == -1 && ub_hook_aud_ifo_size(path) == -1);
 orig_open_rc = 0;
 /* stock sizes the reader's path (+0x10000), which 0xef1c0 may have replaced: the record follows it */
 o_ifo_alt = alt;
 CHECK(ub_hook_aud_ifo_open(ifo_reader, path, 1) == 0 && aud.n_loads == 2);
 n = served_len();
 CHECK(ub_hook_aud_ifo_size(path) == -1 && ub_hook_aud_ifo_size(alt) == (int64_t)n);
 o_ifo_alt = 0;
 o_size_answer = 184;
}

/* ---------------------------------------------------------------- the io worker on a stick image */

/* A stick of the test's own making: root/sys/block/sda (device link, size, 512-byte blocks), root/dev/sda
 * (a FAT32 image written by tests/platform/store/fat32_image.h), the disc's mount at root/disc. The io
 * worker reads it through its real path (sysfs identity, the pinned volume, lookup, runs, windows). */
#define STICK_SECTORS 76000u
static char troot[64], tdisc[96];
static struct img im;
static struct fat fv;
static struct ub_ufs_media tmedia;
static uint8_t content[5u << 20];               /* the stick's files, one after another */
static uint8_t bd_bytes[5u << 20];              /* the same as the decoder takes them (LPCM transformed) */
static uint32_t content_n, n_files;
static uint32_t stick_sectors = STICK_SECTORS, stick_spc = 1;   /* a large stick: flac_test.c big_file */

static void tpath(char *p, size_t cap, const char *rel) { snprintf(p, cap, "%s%s", troot, rel); }
static void put_text(const char *rel, const char *text) {
 char p[160];
 FILE *f;
 tpath(p, sizeof p, rel);
 f = fopen(p, "w");
 CHECK(f != 0);
 if (f) { fputs(text, f); fclose(f); }
}
static void mk(const char *rel) { char p[160]; tpath(p, sizeof p, rel); mkdir(p, 0700); }
static void stick_begin(void) {
 char p[160], t[32];
 if (!troot[0]) {
  strcpy(troot, "/tmp/ub820-audio-XXXXXX");
  CHECK(mkdtemp(troot) != 0);
  snprintf(tdisc, sizeof tdisc, "%s/disc", troot);
 }
 mk("/sys"); mk("/sys/block"); mk("/sys/block/sda"); mk("/sys/block/sda/queue"); mk("/dev"); mk("/disc"); mk("/disc/BDMV");
 tpath(p, sizeof p, "/sys/block/sda/device");
 unlink(p);
 CHECK(!symlink("../../../0:0:0:0", p));
 put_text("/sys/block/sda/queue/logical_block_size", "512\n");
 snprintf(t, sizeof t, "%u\n", stick_sectors);
 put_text("/sys/block/sda/size", t);
 img_free(&im);
 img_init(&im, stick_sectors);
 img_mbr(&im, 0, 0x0c, 2048, stick_sectors - 2048);
 fat_mkfs(&fv, &im, 2048, stick_sectors - 2048, stick_spc, "UB820      ");
 content_n = 0;
}
/* a file in the root (fragment: one free cluster between its clusters, a run each); its bytes in content */
static uint8_t *stick_file(const char *name, const uint8_t *data, uint32_t n, int fragment) {
 uint8_t *at = content + content_n;
 char n11[12];
 if (data != at) memmove(at, data, n);
 memcpy(bd_bytes + content_n, at, n);
 content_n += n;
 snprintf(n11, sizeof n11, "F%07uDAT", ++n_files);
 fat_file(&fv, fv.root, n11, name, at, n, fragment);
 return at;
}
static void stick_ready(unsigned fs) {
 static struct ub_vol_scratch S;
 struct ub_vol_dev d = img_dev(&im);
 struct ub_vol_found f;
 char p[160];
 tpath(p, sizeof p, "/dev/sda");
 /* Only the metadata and the short fixtures occupy real sectors.
  * The virtual data extent can exceed the host ABI's off_t. */
 uint64_t sectors=im.sectors;
 if (fs==UB_UFS_FS_EXFAT) im.sectors=8192;
 CHECK(!img_save(&im, p));
 im.sectors=sectors;
 CHECK(ub_ident_sysfs(troot, &tmedia) == UB_IDENT_READABLE);
 CHECK(!ub_vol_locate(&d, &f, &S) && f.fs == fs);
 tmedia.flags |= UB_UFS_ID_VOLUME;
 tmedia.fs = f.fs; tmedia.vol_lba = f.lba; tmedia.vbr_digest = f.vbr_digest;
 CHECK(!ub_aud_io_init(&aud, troot, tdisc));
}
static void stick_end(void) { stick_ready(UB_UFS_FS_FAT32); }
/* A WAV of LPCM 2.0, 48 kHz, 16 bit: n5 AUs of 5 ms (960 bytes) of patterned samples (seed); its size. */
static uint32_t mk_wav(uint8_t *p, uint32_t n5, uint32_t seed) {
 uint32_t data = n5 * 960u, i;
 memset(p, 0, 44);
 memcpy(p, "RIFF", 4); memcpy(p + 8, "WAVE", 4); memcpy(p + 12, "fmt ", 4);
 p[4] = (uint8_t)(36u + data); p[5] = (uint8_t)((36u + data) >> 8); p[6] = (uint8_t)((36u + data) >> 16);
 p[16] = 16; p[20] = 1; p[22] = 2; p[24] = 0x80; p[25] = 0xbb;                /* PCM, 2 ch, 48000 */
 p[28] = 0x00; p[29] = 0xee; p[30] = 0x02; p[32] = 4; p[34] = 16;              /* 192000 B/s, align 4, 16 bit */
 memcpy(p + 36, "data", 4); p[40] = (uint8_t)data; p[41] = (uint8_t)(data >> 8); p[42] = (uint8_t)(data >> 16);
 for (i = 0; i < data; i++) p[44 + i] = pattern(i * 3u + seed);
 return 44 + data;
}
/* a WAV of mk_wav on the stick, with the decoder's view (big-endian samples) at its place in bd_bytes */
static uint32_t stick_wav(const char *name, uint32_t n5, uint32_t seed, int fragment) {
 static uint8_t w[2400000];
 uint32_t n = mk_wav(w, n5, seed), at = content_n, i;
 stick_file(name, w, n, fragment);
 for (i = 44; i + 1u < n; i += 2u) { bd_bytes[at + i] = w[i + 1u]; bd_bytes[at + i + 1u] = w[i]; }
 return n;
}
/* n AC-3 frames (A/52 header: 48 kHz, frmsizecod code from frame `from` on, bsid 8, 3/2, lfeon 1; valid CRC1 and CRC2) at p */
static uint32_t mk_ac3(uint8_t *p, uint32_t frames, uint32_t code, uint32_t from, uint32_t code2) {
 static const uint32_t kb[19] = { 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 384, 448, 512, 576, 640 };
 uint32_t i, k, n = 0;
 for (i = 0; i < frames; i++) {
  uint32_t c = i >= from ? code2 : code, b = kb[c >> 1] * 4u;
  for (k = 0; k < b; k++) p[n + k] = pattern(n + k);
  p[n] = 0x0b; p[n + 1] = 0x77; p[n + 4] = (uint8_t)c; p[n + 5] = 8u << 3; p[n + 6] = (uint8_t)(7u << 5 | (p[n + 6] & 0x1eu) | 1u);
  ac3_crcs(p + n, b);                           /* its own CRCs hold: the per-AU check sees an intact frame */
  n += b;
 }
 return n;
}
static void sha_of(const uint8_t *d, uint32_t n, uint8_t out[32]) {
 struct ub_sha256 h;
 char hex[65];
 uint32_t i;
 ub_sha256_init(&h); ub_sha256_feed(&h, d, n); ub_sha256_end(&h, hex);
 for (i = 0; i < 32; i++) { unsigned v; sscanf(hex + 2 * i, "%2x", &v); out[i] = (uint8_t)v; }
}
static uint32_t ticket;
static int admit_sha(const char *path, uint64_t size, const uint8_t *sha, struct ub_aud_plan **plan, uint8_t got[32]) {
 struct ub_aud_want w;
 uint8_t sh[32];
 int why = -9, rc = 0, i;
 memset(&w, 0, sizeof w);
 w.media = tmedia; w.media_gen = 3; w.size = size;
 w.path_len = (uint16_t)strlen(path);
 memcpy(w.path, path, w.path_len);
 if (sha) { w.sha_known = 1; memcpy(w.sha, sha, 32); }
 ticket = ub_aud_plan_post(&aud, &w);
 *plan = 0;
 for (i = 0; i < 12 && !(rc = ub_aud_plan_take(&aud, ticket, plan, &why, sh)); i++) ub_aud_io_pass(&aud);
 CHECK(rc == 1);
 if (got) memcpy(got, sh, 32);
 return why;
}
static int admit(const char *path, uint64_t size, struct ub_aud_plan **plan) { return admit_sha(path, size, 0, plan, 0); }
static void put_plan(struct ub_aud_plan *p) { pthread_mutex_lock(&aud.mtx); ub_aud_plan_put_locked(&aud, p); pthread_mutex_unlock(&aud.mtx); }
/* the units the packer makes with every AU's bytes (as the decoder takes them) at hand */
/* (gaps: the timeline's FILL, through the production's fill() with zero-sample frames of the plan's own LPCM shape;
 * fill itself is checked by the aud_fill_* cases) */
static void expect_plan(const struct ub_aud_plan *p, const uint8_t *src, uint32_t k, uint32_t u0, uint32_t n, uint8_t *out) {
 static struct ub_clip_au fa[UB_AUD_SEG_AUS], au[UB_AUD_SEG_AUS];
 static uint64_t foff[UB_AUD_SEG_AUS], off[UB_AUD_SEG_AUS];
 static uint8_t sil[UB_AUD_SEG_AUS], zero[UB_AUD_SIL_BUF];
 static struct ub_clip_place pl[UB_AUD_SEG_AUS];
 struct ub_clip_geom g;
 struct ub_aud_sil sh;
 uint8_t v[4];
 uint32_t u, i;
 if (ub_aud_silence_shape(&p->ref_desc, &sh)) sh.dur = 0;
 CHECK(!ub_aud_load_geom(&aud, aud.cur, k, &g, v));
 for (u = u0; u < u0 + n; u++) {
  struct ub_clip_seg sg;
  int c;
  ub_clip_seg_of(&g, ub_clip_seg_of_unit(&g, u), 0, &sg);
  c = ub_aud_cbr_aus(&((const struct ub_aud_raw *)p->ctx)->cbr, sg.lo - UB_AUD_FILL_EDGE, sg.hi + UB_AUD_FILL_EDGE, fa, foff, UB_AUD_SEG_AUS);
  CHECK(c >= 0);
  c = fill(fa, foff, (uint32_t)c, sg.lo, sg.hi, 0, &sh, au, off, sil, UB_AUD_SEG_AUS);
  CHECK(c >= 0);
  for (i = 0; i < (uint32_t)c; i++) au[i].data = sil[i] ? zero : src + off[i];
  CHECK(ub_clip_seg_plan(&g, &sg, au, (uint32_t)c, &p->st, 0, pl) >= 0);
  ub_clip_unit(&g, &sg, u, au, pl, &p->st, 0, out + UB_CLIP_UNIT_BYTES * (u - u0));
 }
}
/* reads of reserve 0 bound to p across the file's first seconds, each compared with the packer's units */
static void read_and_compare(struct ub_aud_plan *p, const uint8_t *src) {
 static uint8_t want[UB_CLIP_UNIT_BYTES * 4u];
 uint32_t h, i, j, rc, data = 0;
 uint64_t ret;
 load(1, 2);
 bind(0, p, 0);
 start(2);
 h = open_r(0, 0);
 io_auto = 1;
 for (i = 0; i < 240; i++) {
  /* a second of the clip in requests of 4 units, then requests of 1..4 units spread over the file */
  uint32_t u = i < 200u ? 300u + i * 4u : 150u + (i - 200u) * 197u, n = i < 200u ? 4u : 1u + (i & 3u);
  rc = read_at(h, u * 32u, UB_CLIP_UNIT_BYTES * n, &ret);
  expect_plan(p, src, 0, u, n, want);
  CHECK(rc == 0 && ret == UB_CLIP_UNIT_BYTES * n && !memcmp(copied, want, UB_CLIP_UNIT_BYTES * n));
  for (j = 0; j < n; j++) data += !is_null_unit(copied + UB_CLIP_UNIT_BYTES * j);
 }
 io_auto = 0;
 CHECK(!p->failed && data > 20);
 ub_aud_close(&aud, h);
}

static void aud_io_admit_read(void) {
 struct ub_aud_plan *p;
 uint8_t sha[32], want[32];
 uint32_t n;
 reset();
 stick_begin();
 n = stick_wav("Film audio.wav", 1920, 1, 1);           /* 9.6 s */
 stick_end();
 CHECK(admit_sha("Film audio.wav", n, 0, &p, sha) == UB_AUD_ADM_OK && p != 0);
 if (!p) return;
 sha_of(content, 65536, want);
 CHECK(!memcmp(sha, want, 32));
 CHECK(p->coding == 0x80 && p->presentation == 3 && p->fs == 1 && p->media_gen == 3 && p->size == n && p->pooled && p->ref == 1);
 CHECK(p->objects == UB_AI_PCM);   /* the route plays PCM: the page sends settings to the decoder unasked */
 CHECK(p->st.sid == 0xbd && ((struct ub_aud_raw *)p->ctx)->n_ext > 1000u);    /* a run per cluster */
 CHECK(p->ref_desc.coding == 0x80 && p->ref_desc.len == 4 && !memcmp(p->ref_desc.d, p->st.priv, 4));
 read_and_compare(p, bd_bytes);
 put_plan(p);
}

/* Lower rates have the same AC-3 silence generator. */
static void aud_io_no_generator(void) {
 static uint8_t f[200000];
 struct ub_aud_plan *p;
 uint32_t n;
 reset();
 stick_begin();
 n = mk_ac3(f, 100, 18, 100, 18);
 stick_file("Good.ac3", f, n, 0);
 stick_end();
 CHECK(!admit("Good.ac3", n, &p) && p && ((struct ub_aud_raw *)p->ctx)->index);
 if (p) put_plan(p);
}

/* The one admission gate (qual.h): the tuple's qualified entry decides, not whether the silence layer has a generator
 * for the coding; production asks with no extra; the plan's reference is built by exactly that entry's generator */
static void aud_io_qual_gate(void) {
 static uint8_t f[200000], w24[200000];
 struct ub_aud_plan *p;
 uint32_t n16, n24, nac3;
 reset();
 stick_begin();
 n16 = stick_wav("Film 16.wav", 400, 1, 0);
 n24 = wav(w24, 2, 48000, 24, 0, 0, 1440u * 100u, 1440u * 100u);   /* LPCM 2.0/48/24: the LPCM generator builds it */
 stick_file("Film 24.wav", w24, n24, 0);
 nac3 = mk_ac3(f, 100, 30, 100, 30);
 stick_file("Film.ac3", f, nac3, 0);
 /* A valid chain inside JUNK must not move the start of an RF64 file. */
 unsigned off=rf64_head(w24,2,1920);
 memmove(w24+56+384,w24+60,off-60); off+=380;
 CHECK(mk_ac3(w24+56,3,0,3,0)==384);
 le32(w24+52,384); le64(w24+20,off+1920-8); memset(w24+off,0,1920);
 stick_file("Large.wav",w24,off+1920,0);
 stick_end();
 CHECK(admit("Large.wav",off+1920,&p)==UB_AUD_ADM_OK && p && p->coding==0x80);
 if (p) put_plan(p);
 CHECK(admit("Film 16.wav", n16, &p) == UB_AUD_ADM_OK && p && t_extra_seen == 0);
 if (p) { CHECK(p->ref_desc.gen == UB_AUD_GEN_LPCM && p->ref_desc.coding == 0x80 && !memcmp(p->ref_desc.d, p->st.priv, 4)); put_plan(p); }
 CHECK(admit("Film 24.wav", n24, &p)==UB_AUD_ADM_OK && p);
 if (p) put_plan(p);
 CHECK(admit("Film.ac3", nac3, &p)==UB_AUD_ADM_OK && p);
 if (p) put_plan(p);
}

static void aud_io_lpcm_read(void) {
 static const uint8_t bd6[6] = { 0, 1, 2, 4, 5, 3 };
 static uint8_t f[1500000];
 struct ub_aud_plan *p;
 uint32_t n, i, fr, c, b, data = 1440000u;
 reset();
 stick_begin();
 memset(f, 0, 64);
 memcpy(f, "RIFF", 4); memcpy(f + 8, "WAVE", 4); memcpy(f + 12, "fmt ", 4);
 f[16] = 16; f[20] = 1; f[22] = 6; f[24] = 0x80; f[25] = 0xbb;                  /* PCM, 6 ch, 48000 */
 f[28] = 0x00; f[29] = 0x2f; f[30] = 0x0d; f[32] = 18; f[34] = 24;              /* 864000 B/s, align 18, 24 bit */
 memcpy(f + 36, "data", 4); f[40] = (uint8_t)data; f[41] = (uint8_t)(data >> 8); f[42] = (uint8_t)(data >> 16);
 for (i = 0; i < data; i++) f[44 + i] = pattern(i * 7u);
 n = 44 + data;
 stick_file("5.1.wav", f, n, 0);
 /* the decoder's view of every 5 ms AU */
 for (i = 0; i + 4320u <= data; i += 4320u)
  for (fr = 0; fr < 240u; fr++)
   for (c = 0; c < 6u; c++)
    for (b = 0; b < 3u; b++) bd_bytes[44 + i + fr * 18u + c * 3u + b] = f[44 + i + fr * 18u + bd6[c] * 3u + (2u - b)];
 stick_end();
 CHECK(admit("5.1.wav", n, &p) == UB_AUD_ADM_OK && p != 0);
 if (!p) return;
 CHECK(p->coding == 0x80 && p->presentation == 6 && p->fs == 1 && p->st.priv_len == 4);
 read_and_compare(p, bd_bytes);
 put_plan(p);
}

static void aud_io_refusals(void) {
 static uint8_t f[2400000];
 struct ub_aud_plan *p, *held[UB_AUD_PLANS];
 uint8_t sha[32];
 uint32_t good, vbr, frag, i;
 char longp[UB_AUD_PATH_MAX + 2];
 reset();
 stick_begin();
 good = stick_wav("Good.wav", 400, 2, 0);
 vbr = mk_ac3(f, 120, 30, 60, 28);                       /* 448 kb/s, then 384 kb/s past the probe */
 stick_file("Vbr.ac3", f, vbr, 0);
 frag = mk_ac3(f, 1200, 30, 1200, 30);                    /* 2,150,400 B in 512-byte clusters, each its own run */
 stick_file("Frag.ac3", f, frag, 1);
 fat_mkdir(&fv, fv.root, "DIR        ", "Dir");
 stick_end();
 CHECK(admit("Good.wav", good + 1u, &p) == UB_AUD_ADM_CHANGED && !p);
 CHECK(admit("Nope.wav", good, &p) == UB_AUD_ADM_MISSING && admit("Dir", 0, &p) == UB_AUD_ADM_MISSING);
 memset(longp, 'a', sizeof longp); longp[UB_AUD_PATH_MAX + 1] = 0;
 CHECK(admit(longp, good, &p) == UB_AUD_ADM_MISSING);
 sha_of(content, 65536, sha);
 sha[5] ^= 1;
 CHECK(admit_sha("Good.wav", good, sha, &p, 0) == UB_AUD_ADM_CHANGED);
 sha[5] ^= 1;
 CHECK(admit_sha("Good.wav", good, sha, &p, 0) == UB_AUD_ADM_OK && p);
 put_plan(p);
 CHECK(!admit("Vbr.ac3",vbr,&p) && p && ((struct ub_aud_raw *)p->ctx)->index);
 while (ub_aud_io_pass(&aud)) {}
 CHECK(p && !p->failed && p->end==120*2880);
 if (p) put_plan(p);
 CHECK(admit("Frag.ac3", frag, &p) == UB_AUD_ADM_LAYOUT);
 /* another stick, or no raw view */
 put_text("/sys/block/sda/queue/logical_block_size", "4096\n");
 CHECK(admit("Good.wav", good, &p) == UB_AUD_ADM_STICK);
 put_text("/sys/block/sda/queue/logical_block_size", "512\n");
 put_text("/sys/block/sda/size", "76001\n");
 CHECK(admit("Good.wav", good, &p) == UB_AUD_ADM_STICK);
 put_text("/sys/block/sda/size", "76000\n");
 tmedia.flags &= (uint8_t)~UB_UFS_ID_VOLUME;
 CHECK(admit("Good.wav", good, &p) == UB_AUD_ADM_STICK);
 tmedia.flags |= UB_UFS_ID_VOLUME;
 /* the pool: 16 plans held, the 17th waits for one to go */
 for (i = 0; i < UB_AUD_PLANS; i++) CHECK(admit("Good.wav", good, &held[i]) == UB_AUD_ADM_OK);
 CHECK(admit("Good.wav", good, &p) == UB_AUD_ADM_BUSY);
 for (i = 0; i < UB_AUD_PLANS; i++) put_plan(held[i]);
 while (ub_aud_io_pass(&aud)) {}
 CHECK(admit("Good.wav", good, &p) == UB_AUD_ADM_OK);
 put_plan(p);
}

static void set_size(void) { put_text("/sys/block/sda/size", "76001\n"); io_auto = 1; while (ub_aud_io_pass(&aud)) {} }
static void aud_io_read_checks(void) {
 struct ub_aud_plan *p;
 uint32_t n, h, i;
 uint64_t ret;
 int fd, k;
 char dev[160];
 for (k = 0; k < 2; k++) {
  reset();
  stick_begin();
  n = stick_wav("Good.wav", 400, 2, 0);
  stick_end();
  CHECK(admit("Good.wav", n, &p) == UB_AUD_ADM_OK && p);
  if (!p) return;
  if (k == 0) set_size();   /* the stick's sysfs identity changed between admission and the first read: silence, nothing of the file */
  else {
   /* the volume's boot sector changed (a label byte): the digest differs */
   tpath(dev, sizeof dev, "/dev/sda");
   fd = open(dev, O_WRONLY);
   CHECK(fd >= 0 && pwrite(fd, "X", 1, 2048u * 512u + 71u) == 1);
   close(fd);
  }
  load(1, 2); bind(0, p, 0); put_plan(p); start(2);
  h = open_r(0, 0);
  io_auto = 1;
  CHECK(read_at(h, 400u * 32u, UB_CLIP_UNIT_BYTES * 64u, &ret) == 0 && p->failed && p->res.to == p->res.from);
  for (i = 0; i < 64u; i++) CHECK(quiet_unit(copied + UB_CLIP_UNIT_BYTES * i));
  io_auto = 0;
  put_text("/sys/block/sda/size", "76000\n");
 }
 /* A swap after mapping must reject the admission itself, including its head digest. */
 reset(); stick_begin(); n=stick_wav("Good.wav",400,2,0);
 stick_file("Bad.wav",(const uint8_t *)"RIFFxxxxWAVEjunk",16,0);
 stick_end();
 /* Even the format refusal depends on bytes from this volume. */
 CHECK(admit("Bad.wav",16,&p)==UB_AUD_ADM_FORMAT && !p);
 struct ub_aud_want files[]={{.media=tmedia,.size=n,.path_len=8,.path="Good.wav"},
                             {.media=tmedia,.size=16,.path_len=7,.path="Bad.wav"}};
 for (k=0;k<2;k++) {
  uint32_t id=ub_aud_plan_post(&aud,&files[k]);
  for (i=0;i<3;i++) CHECK(plan_step(&aud));
  aud.io->r->vol.digest^=1;
  int why;
  uint8_t sha[32];
  CHECK(plan_step(&aud) && ub_aud_plan_take(&aud,id,&p,&why,sha)==1 && !p && why==UB_AUD_ADM_STICK);
  CHECK(!memcmp(sha,(uint8_t[32]){0},32));
 }
 CHECK(!admit("Good.wav",n,&p) && p);
 if (p) put_plan(p);
}

static void aud_io_supersede_reclaim(void) {
 struct ub_aud_plan *p;
 struct ub_aud_want w;
 uint32_t n, t1, i, used;
 int why;
 uint8_t sh[32];
 reset();
 stick_begin();
 n = stick_wav("Good.wav", 400, 2, 0);
 stick_end();
 memset(&w, 0, sizeof w);
 w.media = tmedia; w.size = n; w.path_len = 8; memcpy(w.path, "Good.wav", 8);
 t1 = ub_aud_plan_post(&aud, &w);
 CHECK(ub_aud_io_pass(&aud) && aud.io->r != 0);          /* OPEN done: a slot and a descriptor */
 /* a newer request replaces it: the old ticket never answers, its slot comes back */
 CHECK(admit("Good.wav", n, &p) == UB_AUD_ADM_OK && p);
 CHECK(ub_aud_plan_take(&aud, t1, &p, &why, sh) == -1);
 for (i = used = 0; i < UB_AUD_PLANS; i++) used += aud.io->raw[i].used;
 CHECK(used == 1);
 /* an answer nobody takes is dropped by the next request, then reclaimed */
 t1 = ub_aud_plan_post(&aud, &w);
 while (ub_aud_io_pass(&aud)) {}
 t1 = ub_aud_plan_post(&aud, &w);
 while (ub_aud_io_pass(&aud)) {}
 CHECK(ub_aud_plan_take(&aud, t1, &p, &why, sh) == 1 && why == UB_AUD_ADM_OK);
 for (i = used = 0; i < UB_AUD_PLANS; i++) used += aud.io->raw[i].used;
 CHECK(used == 2);                                       /* the first admission's plan and this one */
 /* the last reference: RECLAIM closes the descriptor and frees the slot */
 i = (uint32_t)((struct ub_aud_raw *)p->ctx - aud.io->raw);
 put_plan(p);
 while (ub_aud_io_pass(&aud)) {}
 CHECK(!aud.io->raw[i].used && aud.io->raw[i].fd == -1 && !aud.io->raw[i].ext);
}

/* A slot's hold names its file (the exact path looked up) and attachment from the take to each of the three
 * frees (a cancelled admission, a refused one, RECLAIM), and the take wakes the loop before the device is read. */
static void prot_holds(void) {
 struct ub_aud_plan *p; struct ub_aud_want w; struct ub_aud_hold hd[UB_AUD_PLANS]; uint8_t path[UB_AUD_PATH_MAX];
 uint32_t n, t1, i, seq; int why; uint8_t sh[32];
 reset();
 stick_begin();
 n = stick_wav("Good.wav", 400, 2, 0);
 stick_end();
 memset(&w, 0, sizeof w);
 w.media = tmedia; w.media_gen = 7; w.size = n; w.path_len = 8; memcpy(w.path, "Good.wav", 8);
 t1 = ub_aud_plan_post(&aud, &w);
 ctl_drain();
 CHECK(ub_aud_io_pass(&aud) && aud.io->r && ctl_woken());          /* OPEN: held, the loop woken */
 i = (uint32_t)(aud.io->r - aud.io->raw);
 ub_aud_holds(&aud, hd);
 CHECK(hd[i].held && hd[i].media_gen == 7 && ub_aud_hold_path(&aud, i, hd[i].seq, path) == 8 && !memcmp(path, "Good.wav", 8));
 CHECK(ub_aud_hold_path(&aud, i, hd[i].seq + 1, path) == -1);       /* another hold */
 seq = hd[i].seq;
 CHECK(ub_aud_plan_take(&aud, t1, NULL, &why, sh) == -1);           /* cancelled: the next pass frees the slot */
 ub_aud_io_pass(&aud);
 ub_aud_holds(&aud, hd);
 CHECK(!hd[i].held && hd[i].seq != seq && !hd[i].media_gen && ub_aud_hold_path(&aud, i, hd[i].seq, path) == 0);
 CHECK(admit("None.wav", n, &p) == UB_AUD_ADM_MISSING && !p);   /* refused: freed */
 ub_aud_holds(&aud, hd);
 for (uint32_t k = 0; k < UB_AUD_PLANS; k++) CHECK(!hd[k].held && ub_aud_hold_path(&aud, k, hd[k].seq, path) == 0);
 CHECK(admit("Good.wav", n, &p) == UB_AUD_ADM_OK && p);
 i = (uint32_t)((struct ub_aud_raw *)p->ctx - aud.io->raw);
 ub_aud_holds(&aud, hd);
 CHECK(hd[i].held && hd[i].media_gen == 3 && ub_aud_hold_path(&aud, i, hd[i].seq, path) == 8);
 seq = hd[i].seq;
 put_plan(p);                                                         /* the last reference: RECLAIM frees it */
 while (ub_aud_io_pass(&aud)) {}
 ub_aud_holds(&aud, hd);
 CHECK(!hd[i].held && hd[i].seq != seq && ub_aud_hold_path(&aud, i, hd[i].seq, path) == 0);
}

/* The report step states the lowest slot whose hold engage has not acknowledged, with the other such slots
 * as unacked, one record in flight; DONE alone records it (REFUSED pauses, LOST resends); a slot that changes while its
 * record is in flight is stated again; every link change states every slot again; nothing without boot or a connected
 * link. */
static struct ub_aud_prot pr;
static int prot_sent(void) {   /* the last record decoded into pr */
 return pm.op == UB_AUD_PROTECTED && !pm.key && !ub_aud_prot_get(pm.body, pm.len, &pr);
}
static void prot_answer(unsigned state) {
 struct ub_bus_client_event ev = {.kind=UB_BUS_CEV_MUTATION,.u.mut={.ticket=pm.next,.state=state}};
 audio_receive(&aud, &ev, 4, 5, 6);
}
static void prot_report_step(void) {
 struct ub_ai_scope scope = {.boot=9,.pid=4,.birth=5};
 struct ub_aud_want w;
 struct ub_bus_client_event link = {.kind=UB_BUS_CEV_LINK,.u.link={.state=UB_BUS_LINK_READY,.server={.birth=6}}};
 unsigned k, before;
 reset();
 stick_begin(); (void)stick_wav("Good.wav", 400, 2, 0); stick_end();   /* the io context */
 memset(&pm, 0, sizeof pm);
 audio_receive(&aud, &link, 4, 5, 0);                                  /* connected */
 scope.boot = 0; prot_report(&aud, 0, scope, 1); CHECK(pm.n == 0);     /* no boot yet */
 scope.boot = 9;
 for (k = 0; k < UB_AUD_PLANS; k++) {                                  /* every slot once, the others unacked */
  prot_report(&aud, 0, scope, 1);
  CHECK(pm.n == k + 1 && prot_sent() && pr.slot == k && !pr.held && pr.boot == 9 && pr.pid == 4 && pr.birth == 5 &&
        pr.unacked == (uint16_t)(0xffffu << (k + 1)));
  prot_report(&aud, 0, scope, 1); CHECK(pm.n == k + 1);                /* one in flight */
  prot_answer(UB_BUS_M_DONE);
 }
 prot_report(&aud, 0, scope, 1); CHECK(pm.n == UB_AUD_PLANS);          /* all acknowledged */
 memset(&w, 0, sizeof w); w.media_gen = 3; w.path_len = 5; memcpy(w.path, "a.wav", 5);
 pthread_mutex_lock(&aud.mtx); slot_take_locked(&aud.io->raw[2], &w); slot_take_locked(&aud.io->raw[5], &w); pthread_mutex_unlock(&aud.mtx);
 prot_report(&aud, 0, scope, 1);
 CHECK(prot_sent() && pr.slot == 2 && pr.held && pr.media_gen == 3 && pr.path_len == 5 && !memcmp(pr.path, "a.wav", 5) && pr.unacked == 1u << 5);
 prot_answer(UB_BUS_M_REFUSED);                                        /* not recorded; paused 1 s */
 before = pm.n;
 prot_report(&aud, 0, scope, 2); prot_report(&aud, 0, scope, 1000001); CHECK(pm.n == before);
 prot_report(&aud, 0, scope, 1000002); CHECK(pm.n == before + 1 && prot_sent() && pr.slot == 2 && pr.unacked == 1u << 5);
 prot_answer(UB_BUS_M_LOST);                                           /* not recorded; at once */
 prot_report(&aud, 0, scope, 1000003); CHECK(pm.n == before + 2 && prot_sent() && pr.slot == 2);
 pthread_mutex_lock(&aud.mtx); slot_free_locked(&aud.io->raw[2]); pthread_mutex_unlock(&aud.mtx);   /* freed in flight */
 prot_answer(UB_BUS_M_DONE);                                           /* records the hold sent, not the free */
 prot_report(&aud, 0, scope, 1000004); CHECK(prot_sent() && pr.slot == 2 && !pr.held && pr.unacked == 1u << 5);
 prot_answer(UB_BUS_M_DONE);
 prot_report(&aud, 0, scope, 1000005); CHECK(prot_sent() && pr.slot == 5 && pr.held && !pr.unacked);
 prot_answer(UB_BUS_M_DONE);
 before = pm.n;
 prot_report(&aud, 0, scope, 1000006); CHECK(pm.n == before);
 link.u.link.resumed = 1;                                              /* a link change: every slot again */
 audio_receive(&aud, &link, 4, 5, 6);
 prot_report(&aud, 0, scope, 1000007); CHECK(pm.n == before + 1 && prot_sent() && pr.slot == 0 && pr.unacked == 0xfffeu);
 prot_answer(UB_BUS_M_DONE);
 link.u.link.state = UB_BUS_LINK_DOWN;                                 /* not connected: nothing */
 audio_receive(&aud, &link, 4, 5, 6);
 prot_report(&aud, 0, scope, 1000008); CHECK(pm.n == before + 1);
 pthread_mutex_lock(&aud.mtx); slot_free_locked(&aud.io->raw[5]); pthread_mutex_unlock(&aud.mtx);
}

/* With Helper on 1.82 the plan holds the file while bound to a reserve. Stock may reopen the element,
 * and bdv serves it from the binding (audio.c reader open). The hold survives Off, STOP and EOF.
 * It ends when another pick replaces the binding on that reserve, when no load remains or when
 * the playback session closes. */
static uint32_t held_slot(const struct ub_aud_plan *p) { return (uint32_t)((const struct ub_aud_raw *)p->ctx - aud.io->raw); }
static int is_held(uint32_t slot) { struct ub_aud_hold hd[UB_AUD_PLANS]; ub_aud_holds(&aud, hd); return hd[slot].held; }
static void settle_io(void) { while (ub_aud_io_pass(&aud)) {} }
static void prot_bound_lifetime(void) {
 struct ub_aud_plan *p = 0, *q = 0;
 uint32_t n, m, sp, sq, h;
 uint64_t ret;
 reset();
 stick_begin();
 n = stick_wav("Good.wav", 400, 2, 0);
 m = stick_wav("Next.wav", 400, 3, 0);
 stick_end();
 load(1, 2);
 CHECK(admit("Good.wav", n, &p) == UB_AUD_ADM_OK && p);
 sp = held_slot(p);
 bind(0, p, 0);
 put_plan(p);                                                    /* the binding is its one reference now */
 start(2); h = open_r(0, 0); start_el(0, 0);                     /* it plays */
 CHECK(is_held(sp));
 (void)off(); start(0);                                          /* Off: the disc stream again */
 ub_aud_close(&aud, h); settle_io();
 CHECK(is_held(sp) && aud.bind[0].plan == p);                    /* still bound: stock may reopen it */
 CHECK(ldr_stop() >= 0); l1_state = 4; settle_io();              /* STOP */
 CHECK(is_held(sp));
 start(2); h = open_r(0, 0); start_el(0, 0);                     /* resumed from the binding (no admission) */
 (void)read_at(h, (uint64_t)UB_CLIP_UNIT_BYTES * 4096u, UB_CLIP_UNIT_BYTES, &ret);   /* past the file's end */
 ub_aud_close(&aud, h); start(0); settle_io();
 CHECK(is_held(sp));                                             /* its end: still bound */
 CHECK(admit("Next.wav", m, &q) == UB_AUD_ADM_OK && q);
 sq = held_slot(q);
 bind(0, q, 0); put_plan(q); settle_io();                       /* another pick on the same reserve */
 CHECK(!is_held(sp) && is_held(sq));
 ub_aud_load_none(&aud); settle_io();                            /* no load */
 CHECK(!is_held(sq));
 load(1, 2);
 CHECK(admit("Good.wav", n, &p) == UB_AUD_ADM_OK && p);
 sp = held_slot(p);
 bind(1, p, 0); put_plan(p); settle_io();
 CHECK(is_held(sp));
 ub_aud_close_enter(&aud); ub_aud_close_leave(&aud, mm_open_id, 0); settle_io();   /* the session's close (HOME) */
 CHECK(!is_held(sp));
}

static void aud_io_disc_names(void) {
 static const char *const names[] = { "90001.clpi", "90003.clpi", "99999.clpi", "00001.clpi", "9000.clpi", "90005x", "90007.CLPI" };
 uint32_t i, e;
 char p[160];
 reset();
 stick_begin();
 stick_end();
 mk("/disc/BDMV/CLIPINF");
 for (i = 0; i < sizeof names / sizeof *names; i++) { snprintf(p, sizeof p, "/disc/BDMV/CLIPINF/%s", names[i]); put_text(p, "x"); }
 ub_aud_disc_post(&aud);
 CHECK(!aud.disc_known && ub_aud_names_find(&aud, 2) == UB_AUD_NONE);   /* nothing composes until the disc is read */
 CHECK(ub_aud_io_pass(&aud) && aud.disc_known);
 CHECK(bit(aud.present, 1) && bit(aud.present, 3) && bit(aud.present, 9999) && bit(aud.present, 7) && !bit(aud.present, 0) && !bit(aud.present, 5));
 CHECK(ub_aud_names_find(&aud, 2) == UB_CLIP_NAME_FIRST + 4u);   /* 90004, 90005: the first run of two free */
 /* an answer for an earlier MM open is not this disc's */
 e = ub_aud_disc_wanted(&aud);
 CHECK(e == 0);
 ub_aud_disc_post(&aud);
 e = ub_aud_disc_wanted(&aud);
 ub_aud_disc_post(&aud);
 ub_aud_disc_answer(&aud, e, aud.io->present, 0);
 CHECK(!aud.disc_known && ub_aud_disc_wanted(&aud) == e + 1u);
 /* a disc without a readable CLIPINF: nothing composes */
 snprintf(p, sizeof p, "%s/disc/BDMV/CLIPINF", troot);
 for (i = 0; i < sizeof names / sizeof *names; i++) { char q[200]; snprintf(q, sizeof q, "%s/%s", p, names[i]); unlink(q); }
 rmdir(p);
 CHECK(ub_aud_io_pass(&aud) && !aud.disc_known && !ub_aud_disc_wanted(&aud));
}

/* the MM open's job also takes the disc's identifier (engage's ub_disc_id, the same code), bound to that open */
static void aud_io_disc_id(void) {
 char want[33], got[33], p[160];
 reset();
 stick_begin();
 stick_end();
 mk("/disc/BDMV/CLIPINF"); mk("/disc/BDMV/PLAYLIST"); mk("/disc/BDMV/STREAM");
 put_text("/disc/BDMV/index.bdmv", "INDX0300");
 put_text("/disc/BDMV/PLAYLIST/00800.mpls", "MPLS0300");
 put_text("/disc/BDMV/CLIPINF/90002.clpi", "HDMV0300");
 CHECK(!ub_disc_id(tdisc, want) && strlen(want) == 32u);
 ub_aud_disc_post(&aud);
 CHECK(!ub_aud_disc_id(&aud, got));                              /* not answered yet */
 CHECK(ub_aud_io_pass(&aud) && aud.disc_known && bit(aud.present, 2));
 CHECK(ub_aud_disc_id(&aud, got) && !strcmp(got, want));
 /* a newer MM open: the earlier answer's id is not this disc's */
 ub_aud_disc_post(&aud);
 CHECK(!ub_aud_disc_id(&aud, got));
 /* no index.bdmv: the names still count, only the identity is unknown */
 tpath(p, sizeof p, "/disc/BDMV/index.bdmv");
 unlink(p);
 CHECK(ub_aud_io_pass(&aud) && aud.disc_known && bit(aud.present, 2) && !ub_aud_disc_id(&aud, got));
 tpath(p, sizeof p, "/disc/BDMV/CLIPINF/90002.clpi");
 unlink(p);
}

/* ---------------------------------------------------------------- threads (TSan) */

static volatile int stop_threads;
static void *worker_thread(void *u) { (void)u; while (!__atomic_load_n(&stop_threads, __ATOMIC_SEQ_CST)) if (!step()) usleep(200); return 0; }
static void *cancel_thread(void *u) {
 uint32_t i;
 (void)u;
 for (i = 0; !__atomic_load_n(&stop_threads, __ATOMIC_SEQ_CST); i++) {
  f_lock(&loader_m[1]);
  ub_aud_cancel(&aud, 1);
  f_unlock(&loader_m[1]);
  if (i % 3u == 0) { ub_aud_close_enter(&aud); ub_aud_close_leave(&aud, 99, UB_AUD_E_PAR); }
  usleep(300);
 }
 return 0;
}
static void *getter_thread(void *u) {
 uint8_t f[3];
 (void)u;
 while (!__atomic_load_n(&stop_threads, __ATOMIC_SEQ_CST)) { ub_aud_getter(&aud, 2, 0, f); usleep(100); }
 return 0;
}
static void aud_lock_order(void) {
 pthread_t w, c, g;
 uint32_t h, i, ok = 0;
 uint64_t ret;
 reset();
 threaded = 1;
 load(2, 2);
 bind(0, &plan_a, 0);
 start(2);
 h = open_r(0, 0);
 stop_threads = 0;
 pthread_create(&w, 0, worker_thread, 0);
 pthread_create(&c, 0, cancel_thread, 0);
 pthread_create(&g, 0, getter_thread, 0);
 for (i = 0; i < 300; i++) {
  uint32_t size = i % 3u ? UB_CLIP_UNIT_BYTES * 8u : 0x180000u;   /* every third: two segments, two chunks */
  uint32_t rc = read_at(h, (i & 7u) * 4096u, size, &ret);
  CHECK(rc == 0 ? ret == size : ret == 0);
  ok += rc == 0;
 }
 __atomic_store_n(&stop_threads, 1, __ATOMIC_SEQ_CST);
 pthread_join(w, 0); pthread_join(c, 0); pthread_join(g, 0);
 threaded = 0;
 CHECK(!order_bad && aud.rd[h - UB_AUD_HANDLE_BASE].h6 == UB_AUD_H6_IDLE);
 printf("aud_lock_order: %u of 300 reads committed\n", (unsigned)ok);
}

/* The io thread for real (its loop), a reader reading a stick file through it, and a controller posting
 * admissions, taking and dropping their plans and posting MM opens: TSan sees every shared access. */
static volatile int io_stop;
static struct ub_aud_want io_want;
static void *io_loop_thread(void *u) { (void)u; ub_aud_io_loop(&aud, &io_stop); return 0; }
static void *io_poster_thread(void *u) {
 struct ub_aud_plan *p;
 uint8_t sh[32];
 int why;
 (void)u;
 while (!__atomic_load_n(&io_stop, __ATOMIC_SEQ_CST)) {
  uint32_t t = ub_aud_plan_post(&aud, &io_want);
  int rc;
  while (!(rc = ub_aud_plan_take(&aud, t, &p, &why, sh)) && !__atomic_load_n(&io_stop, __ATOMIC_SEQ_CST)) usleep(200);
  if (rc == 1 && p) put_plan(p);
  ub_aud_disc_post(&aud);
 }
 return 0;
}
static void aud_io_threads(void) {
 struct ub_aud_plan *p;
 pthread_t io, poster;
 uint32_t n, h, i, ok = 0;
 uint64_t ret;
 reset();
 stick_begin();
 n = stick_wav("Film.wav", 1920, 4, 1);
 stick_end();
 mk("/disc/BDMV/CLIPINF");
 CHECK(admit("Film.wav", n, &p) == UB_AUD_ADM_OK && p);
 if (!p) return;
 memset(&io_want, 0, sizeof io_want);
 io_want.media = tmedia; io_want.size = n; io_want.path_len = 8; memcpy(io_want.path, "Film.wav", 8);
 load(1, 2);
 bind(0, p, 0);
 put_plan(p);
 start(2);
 h = open_r(0, 0);
 threaded = 1;
 io_stop = 0;
 pthread_create(&io, 0, io_loop_thread, 0);
 pthread_create(&poster, 0, io_poster_thread, 0);
 for (i = 0; i < 200; i++) {
  uint32_t rc = read_at(h, (300u + i * 4u) * 32u, UB_CLIP_UNIT_BYTES * 4u, &ret);
  CHECK(rc == 0 && ret == UB_CLIP_UNIT_BYTES * 4u);
  ok += rc == 0;
 }
 __atomic_store_n(&io_stop, 1, __ATOMIC_SEQ_CST);
 pthread_join(poster, 0); pthread_join(io, 0);
 threaded = 0;
 CHECK(!order_bad && !p->failed && ok == 200);
 printf("aud_io_threads: %u of 200 reads committed\n", (unsigned)ok);
}

/* ---------------------------------------------------------------- Busy copy timeout (UB_AUD_F1_* limits) */

/* the title clock while the busy wait passes: records at these wall offsets (ms from the read's start) advancing these
 * amounts (45 kHz, signed) */
static uint32_t sch_at[2048], sch_n, sch_i, sch_ms;
static int32_t sch_adv[2048];
static void drive_sched(uint32_t ms) {
 sch_ms += ms;
 while (sch_i < sch_n && sch_at[sch_i] <= sch_ms) { tick45((uint32_t)sch_adv[sch_i]); sch_i++; }
}
static void sched_every(uint32_t from, uint32_t period, uint32_t count, int32_t adv) {
 uint32_t i;
 for (i = 0; i < count && sch_n < 2048u; i++) { sch_at[sch_n] = from + period * i; sch_adv[sch_n++] = adv; }
}
/* one read of one unit of a data reader whose copy libsdl answers busy `busy` times (with capped backoff): its rc; *took the
 * wall time of the read; the clock had one record before it */
static uint32_t busy_read(uint32_t busy, uint64_t *took) {
 uint32_t h, rc;
 uint64_t ret, t0;
 load(1, 2);
 bind(0, &plan_a, 0);
 start(2);
 h = open_r(0, 0);
 sch_i = sch_ms = 0;
 drive = drive_sched;
 cp.busy = (int)busy;
 script = serve;                                 /* the file read; every later wait is the busy wait's */
 ctl_drain();
 t0 = clk;
 rc = read_at(h, 400u * 32u, UB_CLIP_UNIT_BYTES, &ret);
 *took = clk - t0;
 drive = 0;
 return rc;
}
static void busy_reset(void) { reset(); sch_n = 0; tick45(0); }

/* the bound: 4 s of normal play (records each second) with no successful copy ends the wait with ERROR (never ABORT)
 * after 4 accepted records, the plan fails and the controller is woken */
static void aud_copy_busy_bound(void) {
 uint64_t took;
 uint32_t rc;
 busy_reset();
 sched_every(1000, 1000, 60, 45000);
 rc = busy_read(3000, &took);
 CHECK(rc == UB_AUD_PARTIAL && took >= 4000u && took <= 4100u && plan_a.failed && ctl_woken());
}
/* a standing clock (pause, still) never ends the wait: 60 s */
static void aud_copy_busy_pause(void) {
 uint64_t took;
 busy_reset();
 sched_every(1000, 1000, 60, 0);
 CHECK(busy_read(3000, &took) == 0 && took >= 59000u && !plan_a.failed);
}
/* a backward step (modulo 2^32: a huge advance) resets the anchor each time */
static void aud_copy_busy_backjump(void) {
 uint64_t took;
 busy_reset();
 sched_every(1000, 1000, 30, -45000);
 CHECK(busy_read(1500, &took) == 0 && !plan_a.failed);
}
/* A title clock jump before cancellation (records stall 3 s, then +3 s): a reset, not 3 s of progress */
static void aud_copy_busy_fwdjump(void) {
 uint64_t took;
 busy_reset();
 sched_every(1000, 1000, 2, 45000);
 sched_every(5000, 1000, 1, 135000);
 sched_every(6000, 1000, 1, 45000);
 CHECK(busy_read(330, &took) == 0 && !plan_a.failed);   /* Cancellation would come next; here the copy succeeds */
}
/* trick play drains nothing: x2, x3 and x16 never reach the bound */
static void aud_copy_busy_ff2(void) {
 uint64_t took;
 busy_reset();
 sched_every(1000, 1000, 30, 90000);
 CHECK(busy_read(1500, &took) == 0 && !plan_a.failed);
}
static void aud_copy_busy_ff3(void) {
 uint64_t took;
 busy_reset();
 sched_every(1000, 1000, 30, 135000);
 CHECK(busy_read(1500, &took) == 0 && !plan_a.failed);
}
static void aud_copy_busy_ff16(void) {
 uint64_t took;
 busy_reset();
 sched_every(1000, 1000, 30, 720000);
 CHECK(busy_read(1500, &took) == 0 && !plan_a.failed);
}
/* Records coming faster than wall time (every 700 ms, 1.1 s each: within the rate bound) reach 4 s over 4 records
 * at 2.8 s; the wall term holds the bound until 3 s */
static void aud_copy_busy_burst(void) {
 uint64_t took;
 busy_reset();
 sched_every(700, 700, 30, 49500);
 CHECK(busy_read(31, &took) == 0 && took >= 2800 && took < 3000 && sch_i == 4 && !plan_a.failed);
}
/* the PCE not playing (state 7): no record counts */
static void aud_copy_busy_not_pce6(void) {
 uint64_t took;
 busy_reset();
 pce = 7;
 sched_every(1000, 1000, 30, 45000);
 CHECK(busy_read(1500, &took) == 0 && !plan_a.failed);
}
/* no record ever seen: the bound never fires (a stop still ends the wait) */
static void aud_copy_busy_no_clock(void) {
 uint64_t took;
 reset();
 sch_n = 0;
 CHECK(busy_read(1500, &took) == 0 && took >= 29000u && !plan_a.failed);
}

/* ---------------------------------------------------------------- Selection, deferral, refusal and recovery */

/* the select: through the gated select, the stream of the target (1-based), its return recorded */
static void aud_select_through_gate(void) {
 uint32_t g, id;
 reset();
 load(1, 2);
 g = bind(1, &plan_a, 0);
 id = ub_aud_attempt_begin(&aud, 1, g, 0, 0);
 CHECK(ub_aud_select(&aud, id) == UB_AUD_SEL_DONE && sels == 1 && sel_stream == (int)ridx(1) + 1 && aud.att.returned == UB_AUD_RET_ACCEPTED);
 CHECK(ub_aud_select(&aud, id) == UB_AUD_SEL_ENDED && sels == 1);   /* once */
}
/* A pick the gate keeps out (a deferred change) is asked again and ends FAILED_START BUSY 2 s after its begin,
 * without a restore */
static void aud_select_busy_pick(void) {
 uint32_t g, id;
 reset();
 load(1, 2);
 g = bind(1, &plan_a, 0);
 id = ub_aud_attempt_begin(&aud, 1, g, 0, 0);
 avl(UB_BDV_AVL_DEFERRED);
 CHECK(ub_aud_select(&aud, id) == UB_AUD_SEL_BUSY && !sels && sel_tries == 1 && !aud.att.returned);
 CHECK(!judge(1) && wake_ == clk + UB_AUD_SEL_RETRY_MS);
 clk += UB_AUD_SEL_RETRY_MS-1;
 CHECK(ub_aud_select(&aud,id)==UB_AUD_SEL_BUSY && sel_tries==1);
 clk++;
 CHECK(ub_aud_select(&aud, id) == UB_AUD_SEL_BUSY && sel_tries==2 && !sels);
 clk += UB_AUD_DEADLINE_MS - UB_AUD_SEL_RETRY_MS - 1u;
 CHECK(!judge(1));
 clk += 1;
 CHECK(judge(1) && settled(id, UB_AUD_SETTLE_FAILED_START) && rc_.reason == UB_AUD_RSN_BUSY);
 CHECK(ub_aud_select(&aud, id) == UB_AUD_SEL_ENDED && !sels && aud.pending_target == UB_AUD_NONE);
}
/* Retry Off until the gate opens. A busy gate alone cannot end it. */
static void aud_select_retry_off(void) {
 uint32_t id;
 reset();
 load(1, 2);
 avl(UB_BDV_AVL_PCE_PENDING);
 id = off_begin(0);
 CHECK(ub_aud_select(&aud, id) == UB_AUD_SEL_BUSY);
 clk += 30000;
 CHECK(!judge(UB_AUD_NONE) && wake_ <= clk);
 avl(UB_BDV_AVL_IDLE);
 CHECK(ub_aud_select(&aud, id) == UB_AUD_SEL_DONE && sels == 1 && sel_stream == 1 && aud.att.returned == UB_AUD_RET_ACCEPTED);
}

/* A pick stock defers (0xb3a590 bit 25) settles nothing while deferred, also when the relaxed sample misses it and
 * the snapshot sees it; OK at its START */
static void aud_settle_deferred_b25(void) {
 uint32_t id, i;
 reset();
 load(1, 2);
 id = pick(1, &plan_a, 0);
 avl(UB_BDV_AVL_DEFERRED);
 for (i = 0; i < 6; i++) { CHECK(!judge(1) && wake_ == clk + UB_AUD_DEFER_POLL_MS); clk += 1000; tick45(45000); }
 CHECK(!snaps);                                          /* a relaxed non-idle reading needs no snapshot */
 avl_rel = UB_BDV_AVL_IDLE;                              /* the relaxed sample misses bit 25; the snapshot has it */
 CHECK(!judge(1) && snaps == 1);
 start(3);
 open_r(1, 0);
 start_el(1, 0);
 CHECK(judge(1) && settled(id, UB_AUD_SETTLE_OK));
}
/* A deferral across a 60-s pause does not expire (title time stands); 30 s of play does: FAILED_START
 * DEFERRED_TOO_LONG, the reserve held until a rebind's snapshot reads IDLE; a later START of the pick is logged (no
 * second settlement) */
static void aud_settle_defer_pause(void) {
 uint32_t id, i, g;
 reset();
 load(1, 2);
 tick45(0);
 id = pick(1, &plan_a, 0);
 g = aud.bgen[1];
 avl(UB_BDV_AVL_DEFERRED);
 for (i = 0; i < 60; i++) { CHECK(!judge(1)); clk += 1000; tick45(0); }
 for (i = 0; i < 29; i++) { CHECK(!judge(1)); clk += 1000; tick45(45000); }
 CHECK(!judge(1));
 clk += 1000; tick45(45000);
 CHECK(judge(1) && settled(id, UB_AUD_SETTLE_FAILED_START) && rc_.reason == UB_AUD_RSN_DEFERRED_TOO_LONG);
 CHECK(ub_aud_rebind(&aud, 1, UB_AUD_NONE, &plan_b, 0, &g) == -1 && aud.bind[1].plan == &plan_a);   /* held */
 start(3);
 open_r(1, 0);
 start_el(1, 0);
 CHECK(!judge(1) && strstr(last_log, "expired deferred"));
 avl(UB_BDV_AVL_IDLE);
 start(0);
 g = 0;
 CHECK(!ub_aud_rebind(&aud, 1, UB_AUD_NONE, &plan_b, 0, &g) || aud.open_count[1]);    /* (r 1 still has its reader) */
 CHECK(!aud.held.on);
}
/* An apparent refusal (relaxed idle) settles only on an IDLE snapshot: UNKNOWN and REQUESTED settle nothing */
static void aud_settle_refused_needs_idle(void) {
 uint32_t id;
 reset();
 load(1, 2);
 id = pick(1, &plan_a, 0);
 avl_rel = UB_BDV_AVL_IDLE;
 avl_snap = UB_BDV_AVL_UNKNOWN;
 CHECK(!judge(1) && snaps == 1 && wake_ == clk + UB_AUD_DEFER_POLL_MS);
 avl_snap = UB_BDV_AVL_REQUESTED;
 CHECK(!judge(1) && snaps == 2);
 avl_snap = UB_BDV_AVL_IDLE;
 CHECK(judge(1) && settled(id, UB_AUD_SETTLE_FAILED_START) && rc_.reason == UB_AUD_RSN_NONE && snaps == 3);
}
/* the snapshot runs outside aud_mtx: a start call of the target that lands meanwhile keeps the attempt */
static void start_target(void) { start(3); }
static void aud_settle_sref_raced(void) {
 uint32_t id;
 reset();
 load(1, 2);
 id = pick(1, &plan_a, 0);
 avl(UB_BDV_AVL_IDLE);
 avl_script = start_target;
 CHECK(!judge(1) && snaps == 1 && aud.att.called);
 CHECK(!judge(1) && snaps == 1 && wake_ == clk + UB_AUD_DEADLINE_MS);
 (void)id;
}
/* Take a snapshot only when a decision requires it. */
static void aud_snap_decision_only(void) {
 uint32_t i;
 reset();
 load(1, 2);
 for (i = 0; i < 5; i++) CHECK(!judge(1));               /* no attempt */
 pick(1, &plan_a, 0);
 for (i = 0; i < 5; i++) CHECK(!judge(1));               /* relaxed non-idle */
 CHECK(!snaps);
 avl_rel = UB_BDV_AVL_IDLE; avl_snap = UB_BDV_AVL_PCE_PENDING;
 CHECK(!judge(1) && snaps == 1);                         /* one per candidate pass */
 start(3);
 CHECK(!judge(1) && snaps == 1);                         /* no snapshot after the start call */
}
/* No rebind while the snapshot is not IDLE (a deferred change could still make that reserve current) */
static void aud_rebind_not_idle(void) {
 uint32_t g, r;
 reset();
 load(1, 2);
 avl_snap = UB_BDV_AVL_DEFERRED;
 CHECK(ub_aud_rebind(&aud, 1, UB_AUD_NONE, &plan_a, 0, &g) == -1 && !aud.bind[1].plan);
 CHECK(ub_aud_rebind_free(&aud, UB_AUD_NONE, &plan_a, 0, &r, &g) == -1 && snaps == 2);
 avl_snap = UB_BDV_AVL_UNKNOWN;
 CHECK(ub_aud_rebind(&aud, 1, UB_AUD_NONE, &plan_a, 0, &g) == -1);
 avl_snap = UB_BDV_AVL_IDLE;
 CHECK(!ub_aud_rebind(&aud, 1, UB_AUD_NONE, &plan_a, 0, &g) && aud.bind[1].plan == &plan_a);
}

/* The current pick's plan fails while stock plays its reserve: one RESTORE receipt naming the recorded disc
 * stream; the controller's Off to it selects through the gate */
static uint32_t picked_current(uint32_t back) {
 uint32_t g = bind(0, &plan_a, 0), id = ub_aud_attempt_begin(&aud, 0, g, back, 0);
 CHECK(ub_aud_select(&aud, id) == UB_AUD_SEL_DONE);
 start(2);
 open_r(0, 0);
 start_el(0, 0);
 CHECK(judge(0) && settled(id, UB_AUD_SETTLE_OK));
 return id;
}

/* Start calls of one index for 3 s with the change loop running: no latch */
static void calls_for(uint32_t idx, uint32_t ms) { uint32_t t; for (t = 0; t < ms; t += 200) { start(idx); clk += 200; } }
static void aud_wedged_transient(void) {
 reset();
 load(1, 2);
 avl_run = 1;
 calls_for(3, 3000);
 CHECK(!judge(1) && !wedged_sets && !aud.wedge.latched);
}
/* 12 s of start calls with bit 28 set: latched (the gate holds every Helper MM request, a log line); cleared when bit
 * 28 reads clear, and by a fresh load; a START of ours ends a run */
static void aud_wedged_latch_clears(void) {
 reset();
 load(1, 2);
 avl_run = 1;
 calls_for(3, 9000);
 start_el(1, 0);                                         /* a START: not a wedge */
 calls_for(3, 3000);
 CHECK(!judge(1) && !aud.wedge.latched);
 calls_for(3, 10200);
 CHECK(!judge(1) && aud.wedge.latched && wedged_now == 1 && strstr(last_log, "WEDGED") && wake_ <= clk + UB_AUD_WEDGE_POLL_MS);
 clk += 5000;
 CHECK(!judge(1) && aud.wedge.latched);                  /* still running: stays */
 avl_run = 0;
 CHECK(!judge(1) && !aud.wedge.latched && wedged_now == 0 && strstr(last_log, "cleared"));
 avl_run = 1;
 calls_for(3, 10200);
 CHECK(!judge(1) && aud.wedge.latched && wedged_now == 1);
 load(1, 2);                                             /* a fresh load */
 CHECK(!aud.wedge.latched && wedged_now == 0);
}
/* an Off while WEDGED: a terminal FAILED_START BUSY_WEDGED at once, no select, no retry */
static void aud_wedged_off_receipt(void) {
 uint32_t id;
 reset();
 load(1, 2);
 avl_run = 1;
 calls_for(3, 10200);
 CHECK(!judge(1) && aud.wedge.latched);
 id = off_begin(0);
 CHECK(ub_aud_select(&aud, id) == UB_AUD_SEL_ENDED && !sel_tries && ctl_woken());
 CHECK(judge(1) && settled(id, UB_AUD_SETTLE_FAILED_START) && rc_.reason == UB_AUD_RSN_BUSY_WEDGED);
}

/* the hooks' select: only behind the MM gate (mm_gate.h), the AUDIO key's press of the stream, the leave on every path */
static uint32_t pue_calls, pue_id, pue_ev, pue_key, pue_data[2], pue_held, pue_rc = 0x91000001u;
static uint32_t f_pue(uint32_t id, uint32_t ev, uint32_t key, uint32_t *data) {
 CHECK((uint8_t)aud.host.call == data[0] && (aud.host.call>>32) == aud.cur_epoch);
 pue_calls++; pue_id = id; pue_ev = ev; pue_key = key; pue_data[0] = data[0]; pue_data[1] = data[1]; pue_held = (uint32_t)gate_held;
 return pue_rc;
}
static uint32_t deferred_pue(uint32_t id, uint32_t ev, uint32_t key, uint32_t *data) {
 uint32_t rc = f_pue(id,ev,key,data);
 __atomic_fetch_or(&aud.host.call,AUD_DEFERRED,__ATOMIC_RELEASE);
 return rc;
}
static void aud_select_gated(void) {
 uint32_t rc = 0;
 struct ub_aud_fence fence0;
 reset();
 fence0 = (struct ub_aud_fence){ aud.cur_epoch, 0 };
 pue_calls = 0;
 ub_original_aud_user_event = 0;
 CHECK(st_select(4, &fence0, &rc) == -1 && !gate_enters);         /* unbound: nothing */
 ub_original_aud_user_event = f_pue;
 gate_refuse = 1;
 CHECK(st_select(4, &fence0, &rc) == -1 && gate_enters == 1 && !pue_calls && !gate_held);
 gate_refuse = 0;
 CHECK(!st_select(4, &fence0, &rc) && rc == 0x91000001u && pue_calls == 1 && pue_held && gate_kind == UB_BDV_MM_SELECT);
 CHECK(pue_id == 7 && pue_ev == 0x10 && pue_key == 1 && pue_data[0] == 4 && !pue_data[1] && !gate_held && gate_leaves == 1);
 pue_rc = 0x910000ffu;                                   /* BDROM_MM_E_VK: success, as stock's wrapper 0x877a4 answers */
 CHECK(!st_select(4, &fence0, &rc) && rc == 0);
 pue_rc = 0x91000122u;                                   /* any other error stays */
 CHECK(!st_select(4, &fence0, &rc) && rc == 0x91000122u);
 pue_rc = 0x91000001u;
 mm_open_id = 0;                                         /* the session closed meanwhile: no request, the leave */
 CHECK(st_select(4, &fence0, &rc) == -1 && pue_calls == 3 && gate_leaves == 4 && !gate_held);
 mm_open_id = 7;
 ub_original_aud_user_event = deferred_pue;
 CHECK(st_select(4,&fence0,&rc)==-1 && !aud.host.call && !gate_held && pue_calls==4);
 ub_original_aud_user_event = 0;
}

/* ---------------------------------------------------------------- Stale requests, invalid targets and timing limits */

/* A playlist change invalidates a queued Off or pick. Retrying it with the old stream index must end
 * in FAILED_START STALE without a restore or any selection in the new load. */
static void rv_off_select_after_reload(void) {
 uint32_t id, g;
 reset();
 load(1, 2);
 avl(UB_BDV_AVL_PCE_PENDING);
 id = off_begin(0);
 CHECK(ub_aud_select(&aud, id) == UB_AUD_SEL_BUSY);
 load(1, 2);                                             /* the title changes: a fresh load */
 avl(UB_BDV_AVL_IDLE);
 clk += UB_AUD_SEL_RETRY_MS;
 CHECK(ub_aud_select(&aud, id) == UB_AUD_SEL_ENDED && !sels && ctl_woken());
 CHECK(judge_idx(0) && settled(id, UB_AUD_SETTLE_FAILED_START) && rc_.reason == UB_AUD_RSN_STALE);
 g = bind(1, &plan_a, 0);
 avl(UB_BDV_AVL_DEFERRED);
 id = ub_aud_attempt_begin(&aud, 1, g, 0, 0);
 CHECK(id && ub_aud_select(&aud, id) == UB_AUD_SEL_BUSY);
 ub_aud_load_none(&aud);                                 /* a playlist we did not compose */
 avl(UB_BDV_AVL_IDLE);
 CHECK(ub_aud_select(&aud, id) == UB_AUD_SEL_ENDED && !sels);
 CHECK(judge_idx(0) && settled(id, UB_AUD_SETTLE_FAILED_START) && rc_.reason == UB_AUD_RSN_STALE);
}

/* A pick that recorded no disc stream gets no RESTORE when its plan fails; an attempt that names no stream never
 * begins (it could neither be selected nor settled, and would refuse every later one) */
static void rv_restore_no_back(void) {
 uint32_t id, g;
 reset();
 load(1, 2);
 id = pick(1, &plan_b, 0);                               /* back UB_AUD_NONE */
 start(3); open_r(1, 0); start_el(1, 0);
 CHECK(judge(1) && settled(id, UB_AUD_SETTLE_OK));
 plan_b.failed = 1;
 CHECK(!judge(1));
 CHECK(!ub_aud_attempt_begin(&aud, UB_AUD_NONE, UB_AUD_NONE, UB_AUD_NONE, UB_AUD_NONE));   /* an Off to no stream */
 ub_aud_load_none(&aud);
 g = aud.bgen[0];
 CHECK(!ub_aud_attempt_begin(&aud, 0, g, 1, 0));         /* a pick with no current load */
 load(1, 2);
 g = bind(0, &plan_a, 0);
 CHECK(ub_aud_attempt_begin(&aud, 0, g, 1, 0) != 0);      /* nothing left blocking */
}

/* The select's fence at the native serialization point: the hooks' own gated select (st_select) with stock's request
 * counted; a reload committed inside the gate (MMEX held, after the controller's check under aud_mtx) ends the attempt
 * STALE with no request; so does another MM session; a pick the same way. */
static struct ub_aud_stock gated;
static void reload_now(void) { load(1, 2); }
static void session_now(void) { mm_open_id = 8; }
static void aud_select_reload_in_gate(void) {
 uint32_t id, g;
 reset();
 gated = fake;
 gated.select = st_select;
 aud.stock = &gated;
 ub_original_aud_user_event = f_pue;
 pue_calls = 0;
 load(1, 2);
 id = off_begin(0);
 gate_script = reload_now;
 CHECK(ub_aud_select(&aud, id) == UB_AUD_SEL_ENDED && !pue_calls && gate_enters == 1 && !gate_held && ctl_woken());
 CHECK(judge_idx(0) && settled(id, UB_AUD_SETTLE_FAILED_START) && rc_.reason == UB_AUD_RSN_STALE);
 id = off_begin(0);
 gate_script = session_now;
 CHECK(ub_aud_select(&aud, id) == UB_AUD_SEL_ENDED && !pue_calls && !gate_held);
 mm_open_id = 7;
 CHECK(judge_idx(0) && settled(id, UB_AUD_SETTLE_FAILED_START) && rc_.reason == UB_AUD_RSN_STALE);
 g = bind(1, &plan_a, 0);
 id = ub_aud_attempt_begin(&aud, 1, g, 0, 0);
 gate_script = reload_now;
 CHECK(id && ub_aud_select(&aud, id) == UB_AUD_SEL_ENDED && !pue_calls);
 CHECK(judge_idx(0) && settled(id, UB_AUD_SETTLE_FAILED_START) && rc_.reason == UB_AUD_RSN_STALE);
 id = off_begin(0);                                      /* an unchanged fence: the request goes out */
 CHECK(ub_aud_select(&aud, id) == UB_AUD_SEL_DONE && pue_calls == 1 && pue_data[0] == 1u);
 ub_original_aud_user_event = 0;
}

/* A restore queued behind the gate keeps its pick's reserve, generation and start_seq: a native selection (another
 * index started) before its retry, or inside the gate, ends it SUPERSEDED with no request; untouched it selects */
static void start_disc1(void) { start(1); }

/* During deferral the title clock counts a jump as at most 2 s and never a backward step */
static void aud_settle_defer_jumps(void) {
 uint32_t id, i;
 reset();
 load(1, 2);
 tick45(0);
 id = pick(1, &plan_a, 0);
 avl(UB_BDV_AVL_DEFERRED);
 for (i = 0; i < 60; i++) { CHECK(!judge(1)); clk += 1000; tick45((uint32_t)-45000); }   /* backward steps: nothing */
 for (i = 0; i < 14; i++) { CHECK(!judge(1)); clk += 1000; tick45(450000); }             /* +10 s jumps: 2 s each */
 CHECK(!judge(1));                                                                        /* 28 s counted */
 clk += 1000; tick45(450000);
 CHECK(judge(1) && settled(id, UB_AUD_SETTLE_FAILED_START) && rc_.reason == UB_AUD_RSN_DEFERRED_TOO_LONG);
}

/* WEDGED needs the run's last start call under 1 s ago: a run that stopped (the loop ended) latches nothing */
static void aud_wedged_stale_run(void) {
 reset();
 load(1, 2);
 avl_run = 1;
 calls_for(3, 12000);
 clk += 1500;
 CHECK(!judge(1) && !aud.wedge.latched && !wedged_sets);
}

/* ---------------------------------------------------------------- FILL and the effective format */

/* units [u0, u0 + n) of reader h read as stock's CacheRead does (chunks within 4096-packet segments), into av_mem */
static void read_units(uint32_t h, uint32_t u0, uint32_t n) {
 uint32_t u = u0, ce, rc;
 uint64_t ret;
 CHECK((size_t)n * UB_CLIP_UNIT_BYTES <= sizeof av_mem);
 memset(av_mem, 0, (size_t)n * UB_CLIP_UNIT_BYTES);
 av_base = u0 * 32u;
 script = serve_always;
 while (u < u0 + n) {
  ce = (u + UB_AUD_SEG_UNITS) & ~(UB_AUD_SEG_UNITS - 1u);
  if (ce > u0 + n) ce = u0 + n;
  rc = read_at(h, u * 32u, (ce - u) * UB_CLIP_UNIT_BYTES, &ret);
  CHECK(rc == 0 && ret == (ce - u) * UB_CLIP_UNIT_BYTES);
  u = ce;
 }
 script = 0;
}
/* EP segment s of clip k (current load): its units */
static void seg_units(uint32_t k, uint32_t s, uint32_t *u0, uint32_t *n) {
 struct ub_clip_geom g;
 uint8_t v[4];
 CHECK(!ub_aud_load_geom(&aud, aud.cur, k, &g, v));
 *u0 = ub_clip_ep_unit(&g, s);
 *n = ub_clip_ep_unit(&g, s + 1u) - *u0;
}
/* the PES in av_mem (n units of clip k): each one's timeline time (90 kHz: file time + delay) and ES bytes */
struct pes { int64_t t; const uint8_t *es; uint32_t len; uint8_t sid, ext, tp; };
static struct pes pes_v[4096];
static uint8_t es_mem[UB_AUD_PACK_MAX * 4u];
static uint32_t n_pes;
static void parse_pes(uint32_t n, uint32_t k, uint32_t priv) {
 const struct ub_aud_seg *sk = &aud.load[aud.cur].seg[k];
 uint32_t i, used = 0;
 int cur = -1;
 n_pes = 0;
 for (i = 0; i < n * 32u; i++) {
  const uint8_t *p = av_mem + 192u * i + 4u;
  uint32_t at = 4;
  if (p[0] != 0x47 || ((uint32_t)(p[1] & 0x1f) << 8 | p[2]) != UB_CLIP_PID) continue;
  if (p[3] & 0x20) at += 1u + p[4];
  if (!(p[3] & 0x10) || at >= 188u) continue;
  if (p[1] & 0x40) {
   const uint8_t *h = p + at;
   int64_t pts = (int64_t)((h[9] >> 1) & 7) << 30 | (int64_t)h[10] << 22 | (int64_t)(h[11] >> 1) << 15 | (int64_t)h[12] << 7 | h[13] >> 1;
   if (n_pes == 4096u) break;
   pes_v[n_pes] = (struct pes){ pts - 2 * (int64_t)sk->in + 2 * (int64_t)sk->f, es_mem + used, 0, h[3], h[8]==8 ? h[16] : 0, p[1]&0x20 };
   cur = (int)n_pes++;
   at += 9u + h[8] + priv;
  }
  if (cur < 0 || at >= 188u || used + (188u - at) > sizeof es_mem) continue;
  CHECK((p[1]&0x20)==pes_v[cur].tp);
  memcpy(es_mem + used, p + at, 188u - at);
  used += 188u - at;
  pes_v[cur].len += 188u - at;
 }
}
static int is_sil(const struct pes *e, const char *marker) { return e->len == AU_LEN && !memcmp(e->es, "SIL", 3) && (!marker || !memcmp(e->es + 3, marker, 4)); }

/* A 6400-byte file AU. Depending on the split the first unit ends
 * inside the core, at the part boundary or in the extension. */
static uint32_t carry_reader(unsigned split, int delay, unsigned substitute) {
 reset();
 mark_len = substitute;
 plan_c.ref_desc = plan_m.ref_desc;
 plan_c.coding = MARK_CODING;
 plan_c.st = (struct ub_clip_stream){.stream_type=MARK_CODING,.sid=0xfd,.ext=0x71,
                                    .ext2=split ? 0x72 : 0,.split=split};
 load(1,2); bind(0,&plan_c,delay); start(2);
 memset(av_mem,0,UB_AUD_PACK_MAX*2u);
 return open_r(0,0);
}
static void piece(uint32_t h, unsigned u, unsigned n) {
 uint64_t ret;
 script = serve_always;
 CHECK(!read_at(h,32*u,n*UB_CLIP_UNIT_BYTES,&ret) && ret == n*UB_CLIP_UNIT_BYTES);
 script = NULL;
}
static unsigned continuity(unsigned n) {
 unsigned audio = 0;
 for (unsigned j = 0; j < n*32; j++) {
  const uint8_t *p = av_mem+192*j+4;
  if (((p[1]&31u)<<8 | p[2]) != UB_CLIP_PID) continue;
  CHECK((p[3]&15) == (audio&15));
  audio++;
 }
 return audio;
}
static void first_payload(unsigned n, unsigned split) {
 parse_pes(n,0,0);
 CHECK(n_pes >= (split ? 2u : 1u));
 CHECK(!pes_v[0].t && pes_v[0].len == (split ? split : big_au));
 if (split) CHECK(!pes_v[1].t && pes_v[1].len == big_au-split);
 for (unsigned i = 0; i < big_au; i++) if (es_mem[i] != pattern(i)) { CHECK(0); break; }
}
static void whole_split(void) {
 const unsigned split[] = {0,300,29*184-17,5500};
 for (unsigned k = 0; k < 4; k++) {
  unsigned s = split[k], len = s > 300 ? 5800 : AU_LEN;
  uint32_t h = carry_reader(s,0,len);
  piece(h,0,1);
  CHECK(aud.rd[0].front->tail && aud.rd[0].front->ord == 29);
  unsigned kept = aud.rd[0].front->hint[0].m[0]+aud.rd[0].front->hint[0].m[1];
  unsigned first = aud.rd[0].front->place.m;
  lose(&plan_c);
  piece(h,1,39);
  CHECK(plan_c.failed && continuity(40) == first+kept);
  first_payload(40,s);
  unsigned next = s ? 2 : 1;
  CHECK(n_pes == 2*next && pes_v[next].t == AU_DUR && !memcmp(pes_v[next].es,"SIL",3));
  CHECK(pes_v[next].len == (s ? s : len));
  if (s) CHECK(pes_v[next+1].len == len-s && pes_v[next+1].t == AU_DUR);
 }
}
static void prefix_cc(void) {
 uint32_t h = carry_reader(0,0,7);
 piece(h,0,2);
 CHECK(!aud.rd[0].front->tail && aud.rd[0].front->cc == 3);
 /* Seven payload bytes cannot preserve the old 35-packet placement. */
 plan_c.failed = 1;
 piece(h,2,38);
 CHECK(continuity(40) == 36);
 first_payload(40,0);
 CHECK(n_pes == 2 && pes_v[1].len == 7 && pes_v[1].t == AU_DUR);
 /* the resumed segment still ends its audio packets on a multiple of 16: the next segment's counter starts at 0
  * and the count runs on across the EP boundary without a jump */
 struct ub_clip_seg sg;
 ub_clip_seg_of(mg,0,0,&sg);
 CHECK(sg.u0 == 0 && sg.u1 + 200u <= sizeof av_mem / UB_CLIP_UNIT_BYTES);
 piece(h,40,sg.u1+200u-40u);
 unsigned all = continuity(sg.u1+200u), seg = 0;
 for (unsigned j = 0; j < sg.u1*32u; j++) {
  const uint8_t *p = av_mem+192*j+4;
  seg += ((p[1]&31u)<<8 | p[2]) == UB_CLIP_PID;
 }
 CHECK(seg && !(seg & 15u) && all > seg);
}
static void abort_retry(void) {
 uint32_t h = carry_reader(300,0,AU_LEN);
 uint64_t ret;
 piece(h,0,1);
 cp.rc_next = -10101; script = serve_always;
 CHECK(read_at(h,32,39*UB_CLIP_UNIT_BYTES,&ret) == UB_AUD_PARTIAL && !ret);
 CHECK(aud.rd[0].front->tail && aud.rd[0].front->unit == 1);
 plan_c.failed = 1; piece(h,1,39);
 first_payload(40,300);
 CHECK(n_pes == 4 && !memcmp(pes_v[2].es,"SIL",3));
}
static void null_fallback(void) {
 uint32_t h = carry_reader(300,0,AU_LEN);
 piece(h,0,1);
 fail_silence = 1; plan_c.failed = 1; piece(h,1,39);
 first_payload(40,300);
 CHECK(n_pes == 2 && aud.rd[0].front->blocked);
 fail_silence = 0; piece(h,40,30);
 parse_pes(70,0,0);
 CHECK(n_pes == 2 && continuity(70) == 36);
}
static void partial_retry(void) {
 uint32_t h = carry_reader(300,153,AU_LEN);
 uint64_t ret;
 script = serve_always; relock_script = cancel_at_next_relock;
 CHECK(read_at(h,0,130*UB_CLIP_UNIT_BYTES,&ret) == UB_AUD_ABORT && !ret && cp.n == 1);
 CHECK(aud.rd[0].front->unit == 128 && aud.rd[0].front->tail && aud.rd[0].orphan);
 piece(h,128,2);
 CHECK(aud.ev.fed_gen[0] != aud.rd[0].gen);
 parse_pes(130,0,0);
 CHECK(n_pes >= 2 && pes_v[n_pes-2].t == 153*90 && pes_v[n_pes-2].len == 300 && pes_v[n_pes-1].len == big_au-300);
 if (n_pes >= 2) for (unsigned i = 0; i < big_au; i++) if (pes_v[n_pes-2].es[i] != pattern(i)) { CHECK(0); break; }
 CHECK(continuity(130) > 36);
}
static void carry_scope(void) {
 for (int k = 0; k < 4; k++) {
  uint32_t h = carry_reader(300,0,AU_LEN);
  piece(h,0,1);
  CHECK(aud.rd[0].front->tail);
  plan_c.failed = 1;
  if (k == 0) { CHECK(!ub_aud_close(&aud,h)); h = open_r(0,0); }
  if (k == 1) aud.alloc_gen++;
  if (k == 2) aud.rd[0].gen++;
  if (k == 3) piece(h,0,1);
  piece(h,1,1);
  CHECK(is_null_unit(copied));
 }
}
/* Seed the planner's already committed floor to put each possible
 * packet cut of a real AU on the next unit edge. Subsequent bytes go
 * through the ordinary failed-plan reader and its generator. */
static void qualified_cuts(void) {
 uint32_t rows;
 const struct ub_aud_qual *q = ub_aud_qual_table(&rows);
 CHECK(rows==18 && q->gen==UB_AUD_GEN_LPCM);
 {
  uint8_t bytes[4096];
  uint32_t len = 960;
  memset(bytes,0x55,len);
  uint32_t packets = (len+18u+183)/184;
  for (unsigned cut = 1; cut < packets; cut++) {
   reset();
   struct ub_aud_afmt f;
   unbound_fmt(&f);
   plan_a.st = f.st; plan_a.ref_desc = f.ref; plan_a.coding = f.coding;
   load(1,2); bind(0,&plan_a,0); start(2);
   uint32_t h = open_r(0,0);
   struct ub_aud_reader *rd = &aud.rd[0];
   struct ub_clip_seg sg;
   ub_clip_seg_of(mg,0,0,&sg);
   struct ub_aud_sil sh;
   CHECK(!ub_aud_silence_shape(&f.ref,&sh) && sh.len == len);
   aud.au[0] = (struct ub_clip_au){0,sh.dur,bytes,len,1, 0}; aud.sil[0] = 0;
   CHECK(!ub_clip_seg_suffix(mg,&sg,aud.au,1,&f.st,0,aud.place,29-cut,16-packets,NULL));
   CHECK(aud.place[0].m == packets && aud.place[0].ord == 29-cut);
   ub_clip_unit(mg,&sg,0,aud.au,aud.place,&f.st,0,av_mem);
   int fed = 0;
   stage_front(&aud,rd,mg,&sg,NULL,0,1,0,&fed);
   CHECK(!fed && aud.staged->tail);
   struct ub_aud_front *saved = rd->front;
   rd->front = aud.staged; aud.staged = saved;
   plan_a.failed = 1;
   piece(h,1,1);
   parse_pes(2,0,f.st.priv_len);
   CHECK(n_pes && pes_v[0].len == len && !memcmp(pes_v[0].es,bytes,len));
   CHECK(aud.ev.fed_gen[0] != rd->gen);
  }
 }
 printf("carry memory %zu bytes per frontier, %zu bytes in arena\n",
        sizeof(struct ub_aud_front),(UB_AUD_READERS+1)*sizeof(struct ub_aud_front));
}
/* A fresh load (a new playlist, or none) replaces the binding the reader opened. Its old handle may still read the
 * next unit: that is a discontinuity, so the old tail is not emitted again and nothing it reads is proof for any
 * binding. k 0/1: ub_aud_load_commit / ub_aud_load_none between requests; k 2: the load lands in the commit window
 * of the request that staged the tail (the relock seam), so the next chunk drops it. */
static void reload_none_now(void) { ub_aud_load_none(&aud); }
static void carry_reload(void) {
 for (int k = 0; k < 3; k++) for (int failed = 0; failed < 2; failed++) {
  uint32_t h = carry_reader(300,0,AU_LEN);
  struct ub_aud_reader *rd = &aud.rd[0];
  if (k == 2) relock_script = reload_none_now;
  piece(h,0,1);
  CHECK(rd->front->tail && rd->front->genuine);
  if (k == 0) load(1,2);
  if (k == 1) ub_aud_load_none(&aud);
  CHECK(aud.bgen[0] != rd->gen && aud.ev.fed_gen[0] == UB_AUD_NONE);
  plan_c.failed = failed;
  piece(h,1,1);
  if (failed) CHECK(is_null_unit(copied));          /* the replaced binding's silence ended in unit 0 */
  CHECK(aud.ev.fed_gen[0] == UB_AUD_NONE);           /* the carried start belonged to the replaced binding */
  if (!failed) {
   piece(h,0,2);                                      /* a whole file AU on the old handle: still no proof */
   CHECK(aud.ev.fed_gen[0] == UB_AUD_NONE);
  }
 }
}
/* FILL that does not fit: a failed plan's silence substitutes 8,190-byte AUs (45 packets) for 768-byte ones, more
 * than the segment holds. The original tail is emitted, then nulls to the EP boundary, never part of the silence. */
static int dense_aus(const struct ub_aud_plan *p, int64_t lo, int64_t hi, struct ub_clip_au *au, uint64_t *off, uint32_t cap) {
 (void)p;
 uint32_t n = 0;
 for (int64_t i = lo <= 0 ? 0 : (lo+74)/75; i*75 < hi; i++) {
  if (n == cap) return -1;
  au[n] = (struct ub_clip_au){i*75,75,NULL,i ? 768u : 6400u,1, 0};
  off[n++] = i ? 6400u+(uint64_t)(i-1)*768u : 0;
 }
 return (int)n;
}
static void carry_no_room(void) {
 static const struct fake_fmt dense = {.aus = dense_aus, .read = fake_read};
 uint32_t h = carry_reader(0,0,8190);
 plan_c.fmt = &dense.fmt; track(&plan_c,75,100000); mark_dur = 75;
 piece(h,0,1);
 struct ub_aud_reader *rd = &aud.rd[0];
 CHECK(!plan_c.failed && rd->front->tail);
 unsigned first = rd->front->place.m;
 lose(&plan_c);
 piece(h,1,3);
 CHECK(plan_c.failed);
 first_payload(4,0);
 CHECK(rd->front->blocked && n_pes == 1 && continuity(4) == first);
}
/* A live plan whose own FILL cannot be placed fails (it never just plays nulls): the file has no AU for the first 1,000 grid
 * points and the 8,190-byte silence that fills them needs more slots than the segment has. */
static void live_fill_no_room(void) {
 static const struct fake_fmt dense = {.aus = dense_aus, .read = fake_read};
 uint32_t h = carry_reader(0,0,8190);
 plan_c.fmt = &dense.fmt; track(&plan_c,75,100000); mark_dur = 75;
 gen.hole_hi = 1000*75;
 piece(h,0,1);
 CHECK(plan_c.failed);
}
/* The same overflow in the last EP segment but one of a 1.1 s clip: the source fails at unit 768, the substitutes
 * do not fit EP 0 but all fit EP 1 (from unit 831). One copy across the EP boundary must give EP 1 the same silence
 * as two copies cut at it: the empty fallback ends at EP 0's boundary. */
static void carry_cross_ep(void) {
 static const struct fake_fmt dense = {.aus = dense_aus, .read = fake_read};
 static uint8_t expected[UB_CLIP_UNIT_BYTES*2];
 for (int joined = 0; joined <= 1; joined++) {
  reset(); load(1,2);
  mp.pi[0].out = mp.pi[0].in+49500;
  CHECK(!ub_clip_mpls_geoms(&mp,mg));
  CHECK(ub_aud_load_commit(&aud,&mp,mg,ub_aud_names_find(&aud,2),mm_open_id, 1) == 1);
  mark_len = 8190; mark_dur = 75;
  plan_c.ref_desc = plan_m.ref_desc; plan_c.coding = MARK_CODING;
  plan_c.st = (struct ub_clip_stream){.stream_type=MARK_CODING,.sid=0xfd,.ext=0x71};
  plan_c.fmt = &dense.fmt; track(&plan_c,75,100000); bind(0,&plan_c,0); start(2);
  uint32_t h = open_r(0,0);
  struct ub_clip_seg sg;
  ub_clip_seg_of(mg,1,0,&sg);
  CHECK(sg.u0 > 768 && sg.u0+2 < 896 && sg.slots >= 120*45);
  piece(h,0,768);
  CHECK(!plan_c.failed && aud.rd[0].front->valid);
  lose(&plan_c);
  piece(h,768,sg.u0-768+(joined ? 2 : 0));
  CHECK(plan_c.failed);
  if (!joined) piece(h,sg.u0,2);
  const uint8_t *ep1 = av_mem+(size_t)sg.u0*UB_CLIP_UNIT_BYTES;
  if (!joined) memcpy(expected,ep1,sizeof expected);
  CHECK(!is_null_unit(ep1) && !aud.rd[0].front->blocked && !memcmp(expected,ep1,sizeof expected));
 }
}
/* A left-out AU (m 0) before the frontier emitted no packet: it moves
 * neither the continuity counter nor the proof. */
static void stage_dropped(void) {
 reset();
 load(1,2); bind(0,&plan_a,0); start(2);
 (void)open_r(0,0);
 struct ub_aud_reader *rd = &aud.rd[0];
 struct ub_clip_seg sg;
 ub_clip_seg_of(mg,0,0,&sg);
 static uint8_t b[AU_LEN];
 aud.au[0] = (struct ub_clip_au){sg.lo,AU_DUR,b,AU_LEN,1, 0}; aud.sil[0] = 1;
 aud.au[1] = (struct ub_clip_au){sg.lo+AU_DUR,AU_DUR,b,AU_LEN,1, 0}; aud.sil[1] = 0;
 memset(aud.place,0,2*sizeof *aud.place);
 aud.place[0].ord = 0; aud.place[0].m = 5; aud.place[0].part[0].m = 5;
 aud.place[1].ord = 5;                                   /* left out: m 0, cc 0 */
 sg.total = 2; sg.n = 1; sg.dropped = 1;
 int fed = 0;
 stage_front(&aud,rd,mg,&sg,NULL,0,1,0,&fed);
 CHECK(!fed && aud.staged->valid && !aud.staged->tail && aud.staged->cc == 5);
 CHECK(!aud.staged->hints && aud.staged->next_time == sg.lo+2*AU_DUR);
}
/* The first plan of a segment pads its continuity counter where it
 * can and accepts a segment it cannot pad. A later chunk of the same
 * segment reuses those placements and must accept them just the same. */
static void resume_unpadded(void) {
 reset();
 load(1,2); bind(0,&plan_a,0); start(2);
 (void)open_r(0,0);
 struct ub_aud_reader *rd = &aud.rd[0];
 const struct ub_clip_stream st = {.stream_type=0x81,.sid=0xfd,.ext=0x71};
 struct ub_clip_seg sg;
 ub_clip_seg_of(mg,0,0,&sg);
 static uint8_t b[7];
 aud.au[0] = (struct ub_clip_au){sg.lo+60000,AU_DUR,b,7,1, 0}; aud.sil[0] = 0;
 CHECK(!ub_clip_seg_plan(mg,&sg,aud.au,1,&st,0,aud.place) && !sg.cc_padded);
 struct ub_clip_place first = aud.place[0];
 CHECK(first.ord >= ub_clip_ord(mg,&sg,1));
 int fed = 0;
 stage_front(&aud,rd,mg,&sg,NULL,0,1,0,&fed);
 CHECK(aud.staged->valid && aud.staged->hints == 1 && !fed);
 struct ub_aud_front *saved = rd->front;
 rd->front = aud.staged; aud.staged = saved;
 ub_clip_seg_of(mg,0,0,&sg);
 CHECK(!resume_plan(&aud,mg,&sg,&st,rd->front,1,0,0,0,rd));
 CHECK(sg.total == 1 && aud.place[0].ord == first.ord && aud.place[0].m == first.m);
}
/* Every AU a resumed plan places may become the next carry: the
 * frontier's byte buffer bounds it before stage_front copies it. */
static void carry_runtime_bound(void) {
 reset();
 const struct ub_clip_stream st = {.stream_type=0x81,.sid=0xfd,.ext=0x71};
 static uint8_t b[UB_AUD_CARRY_MAX+1u];
 static const uint32_t len[] = {UB_AUD_CARRY_MAX+1u, 0, UB_AUD_CARRY_MAX};
 load(1,2);                                              /* the clip geometry mg */
 for (int k = 0; k < 3; k++) {
  struct ub_clip_seg sg;
  ub_clip_seg_of(mg,0,0,&sg);
  aud.au[0] = (struct ub_clip_au){sg.lo,AU_DUR,b,len[k],1, 0}; aud.sil[0] = 0;
  CHECK(resume_plan(&aud,mg,&sg,&st,NULL,1,0,0,0,NULL) == (k < 2 ? -1 : 0));
 }
}
/* A placement a compact hint cannot hold exactly is not hinted. */
static void hint_range(void) {
 reset();
 load(1,2); bind(0,&plan_a,0); start(2);
 (void)open_r(0,0);
 struct ub_clip_seg sg;
 ub_clip_seg_of(mg,0,0,&sg);
 static uint8_t b[AU_LEN];
 aud.au[0] = (struct ub_clip_au){sg.lo,AU_DUR,b,AU_LEN,1, 0}; aud.sil[0] = 0;
 memset(aud.place,0,sizeof *aud.place);
 aud.place[0].ord = 0x10000u+29u; aud.place[0].m = 5; aud.place[0].part[0].m = 5;
 sg.total = sg.n = 1;
 int fed = 0;
 stage_front(&aud,&aud.rd[0],mg,&sg,NULL,0,1,0,&fed);
 CHECK(aud.staged->hints == UB_AUD_HINT_MAX+1u && !fed);
}
static int is_au(const struct pes *e, uint32_t idx, int64_t d90) {
 return e->len == AU_LEN && le32_at(e->es) == idx && e->t == (int64_t)idx * AU_DUR + d90 && e->es[4] == pattern((uint64_t)idx * AU_LEN + 4u);
}

/* A positive delay: silence on the file's frame grid from the first frame that fits after the clip's start,
 * ending exactly where the file's first AU starts; then the file */
static void aud_fill_delay_edges(void) {
 uint32_t h, u0, n, i;
 reset();
 load(1, 2);
 bind(0, &plan_m, 500);                                  /* 45000 at 90 kHz */
 start(2);
 h = open_r(0, 0);
 seg_units(0, 0, &u0, &n);
 read_units(h, u0, n);
 parse_pes(n, 0, 0);
 CHECK(n_pes == 31u);                                     /* 15 frames of delay, 16 AUs of the file in [45000, 90000) */
 for (i = 0; i < n_pes && i < 31u; i++) {
  CHECK(pes_v[i].t == 1800 + (int64_t)i * AU_DUR);       /* contiguous: no gap and no overlap at the edge */
  if (i < 15u) CHECK(is_sil(&pes_v[i], 0));
  else CHECK(is_au(&pes_v[i], i - 15u, 45000));
 }
 CHECK(!plan_m.failed && aud.rd[0].desc_ok);
}

/* Before the first output, the delay's silence copies the first file AU to the right that
 * carries a description (here AU 4: the file's first AUs are missing and AU 2, 3 carry none), not the plan's default
 * and not the minor AU next to it, in every chunk of the segment */
static void aud_fill_ref_start_delay(void) {
 uint32_t h, u0, n, i, sil = 0;
 reset();
 gen.major_every = 4;
 gen.hole_lo = 0; gen.hole_hi = 2 * AU_DUR;
 load(1, 2);
 bind(0, &plan_m, 500);
 start(2);
 h = open_r(0, 0);
 seg_units(0, 0, &u0, &n);
 read_units(h, u0, n);
 parse_pes(n, 0, 0);
 for (i = 0; i < n_pes; i++) {
  if (pes_v[i].t < 45000 + 2 * AU_DUR) { CHECK(is_sil(&pes_v[i], "\x04\0\0\0")); sil++; }
  else CHECK(is_au(&pes_v[i], (uint32_t)((pes_v[i].t - 45000) / AU_DUR), 45000));
 }
 CHECK(sil == 17u && n_pes == 31u);
}

/* Silence for units that come too late carries the last description emitted (AU 28's, of an earlier read), never the plan's, never a
 * minor AU's own */
static void aud_fill_ref_left_neighbour(void) {
 uint32_t h, u0, n, i;
 reset();
 gen.major_every = 4;
 load(1, 2);
 bind(0, &plan_m, 0);
 start(2);
 h = open_r(0, 0);
 seg_units(0, 0, &u0, &n);
 read_units(h, u0, n);                                   /* AUs 0..31 emitted: AU 28 the last description */
 forget(&plan_m); worker_stands = 1;
 seg_units(0, 1, &u0, &n);
 read_units(h, u0, n);
 parse_pes(n, 0, 0);
 CHECK(n_pes == 31u && !plan_m.failed);
 for (i = 0; i < n_pes; i++) CHECK(is_sil(&pes_v[i], "\x1c\0\0\0"));
}

/* a description is taken only from a validated AU: the AU prepare rejects fails the plan, and the silence from then
 * on copies the last validated one (AU 28), not the rejected AU's (32) */
static void aud_fill_desc_only_validated(void) {
 uint32_t h, u0, n, i;
 reset();
 gen.major_every = 4;
 gen.bad = 1; gen.bad_au = 32;
 load(1, 2);
 bind(0, &plan_m, 0);
 start(2);
 h = open_r(0, 0);
 seg_units(0, 0, &u0, &n);
 read_units(h, u0, n);
 CHECK(!plan_m.failed);
 seg_units(0, 1, &u0, &n);
 read_units(h, u0, n);
 parse_pes(n, 0, 0);
 CHECK(plan_m.failed && n_pes > 0);
 for (i = 0; i < n_pes; i++) CHECK(is_sil(&pes_v[i], "\x1c\0\0\0"));
}

/* A chunk whose copy failed is not the reader's: the silence of a later read copies the last description the decoder
 * got (AU 28's, segment 0), never one of a chunk it never got (segment 1's majors, its copy refused by libsdl) */
static void aud_fill_desc_uncommitted(void) {
 uint32_t h, u0, n, i, sil = 0;
 uint64_t ret;
 reset();
 gen.major_every = 4;
 load(1, 2);
 bind(0, &plan_m, 0);
 start(2);
 h = open_r(0, 0);
 seg_units(0, 0, &u0, &n);
 read_units(h, u0, n);
 seg_units(0, 1, &u0, &n);
 script = serve_always;
 cp.rc_next = -10101;
 CHECK(read_at(h, u0 * 32u, n * UB_CLIP_UNIT_BYTES, &ret) == UB_AUD_PARTIAL && !ret);
 script = 0;
 forget(&plan_m); worker_stands = 1;                      /* and segment 2 comes too late */
 seg_units(0, 2, &u0, &n);
 read_units(h, u0, n);
 parse_pes(n, 0, 0);
 for (i = 0; i < n_pes; i++)
  { CHECK(is_sil(&pes_v[i], "\x1c\0\0\0")); sil++; }
 CHECK(sil >= 30u && !plan_m.failed);
}

/* A reader opened 3 s after a start of the marker format (its starting mark expired: serve 0) carries that
 * format's silence under that format's PMT, with the plan's reference: never LPCM into another decoder */
static void aud_stale_reader_answered_fmt(void) {
 uint32_t h, u0, n, i;
 reset();
 load(1, 2);
 bind(0, &plan_m, 0);
 start(2);
 clk += 3000;
 h = open_r(0, 0);
 CHECK(!aud.rd[h - UB_AUD_HANDLE_BASE].serve && aud.rd[h - UB_AUD_HANDLE_BASE].fmt.coding == MARK_CODING);
 seg_units(0, 0, &u0, &n);
 read_units(h, u0, n);
 parse_pes(n, 0, 0);
 CHECK(n_pes == 32u && pmt_type(av_mem) == (int)MARK_CODING);       /* the grid from the segment's start */
 for (i = 0; i < n_pes; i++) CHECK(is_sil(&pes_v[i], "PPPP"));
 CHECK(fetches == 0);
}

/* A file that has nothing for a while at the place a run begins: silence exactly on the grid points, then the file */
static void aud_fill_sparse_mka(void) {
 uint32_t h, u0, n, i, sil = 0;
 reset();
 gen.hole_hi = 20 * AU_DUR;
 load(1, 2);
 bind(0, &plan_m, 0);
 start(2);
 h = open_r(0, 0);
 seg_units(0, 0, &u0, &n);
 read_units(h, u0, n);
 parse_pes(n, 0, 0);
 CHECK(n_pes == 32u);
 for (i = 0; i < n_pes && i < 32u; i++) {
  CHECK(pes_v[i].t == (int64_t)i * AU_DUR);
  if (i < 20u) { CHECK(is_sil(&pes_v[i], 0)); sil++; }
  else CHECK(is_au(&pes_v[i], i, 0));
 }
 CHECK(sil == 20u && !plan_m.failed);
}

/* A second whose units come too late is silence; the plan stays, and the file plays where they are there */
static void aud_fill_frontier_later(void) {
 uint32_t h, u0, n, i;
 reset();
 gen.later_at = 2 * 90000;
 load(1, 2);
 bind(0, &plan_m, 0);
 start(2);
 h = open_r(0, 0);
 seg_units(0, 2, &u0, &n);
 read_units(h, u0, n);
 parse_pes(n, 0, 0);
 CHECK(n_pes == 31u && !plan_m.failed);
 for (i = 0; i < n_pes; i++) CHECK(is_sil(&pes_v[i], 0));
 seg_units(0, 0, &u0, &n);
 read_units(h, u0, n);
 parse_pes(n, 0, 0);
 CHECK(n_pes == 32u && is_au(&pes_v[5], 5, 0) && !plan_m.failed);
}

/* A plan that fails mid-read serves silence of its format at once (not null packets),
 * copying the last description emitted */
static void aud_fill_failed_plan_segment(void) {
 uint32_t h, u0, n, i;
 reset();
 load(1, 2);
 bind(0, &plan_m, 0);
 start(2);
 h = open_r(0, 0);
 seg_units(0, 0, &u0, &n);
 read_units(h, u0, n);
 lose(&plan_m);
 seg_units(0, 1, &u0, &n);
 read_units(h, u0, n);
 parse_pes(n, 0, 0);
 CHECK(plan_m.failed && n_pes == 31u);
 for (i = 0; i < n_pes; i++) CHECK(is_sil(&pes_v[i], "\x1f\0\0\0"));   /* the last AU emitted (31) */
}

/* fill() directly: TrueHD's cold entry (after silence the file resumes only at an independent AU), and the grid
 * (silence never overlaps a file AU, a remainder under one frame stays a gap, neighbouring segments agree) */
static struct ub_clip_au fa_[64], fo_au[UB_AUD_SEG_AUS];
static uint64_t fa_off[64], fo_off[UB_AUD_SEG_AUS];
static uint8_t fo_sil[UB_AUD_SEG_AUS];
static void aud_fill_truehd_cold_entry(void) {
 const struct ub_aud_sil sh = { 75, 40, 1, 75 };
 uint32_t i, nf = 0;
 int n;
 /* TrueHD-like AUs of 75 ticks, a major every 4; AUs 8..11 missing (a gap of 4 frames) */
 for (i = 0; i < 24u; i++)
  if (i < 8u || i >= 12u) { fa_[nf] = (struct ub_clip_au){ (int64_t)i * 75, 75, 0, 100, (uint8_t)(i % 4u == 0), 0 }; fa_off[nf++] = i; }
 n = fill(fa_, fa_off, nf, 0, 24 * 75, 0, &sh, fo_au, fo_off, fo_sil, UB_AUD_SEG_AUS);
 CHECK(n == 24);
 /* AUs 0..7 file, 8..11 silence, 12..15: 12 is a major, the file resumes there */
 for (i = 0; i < 24u && (int)i < n; i++) CHECK(fo_au[i].t == (int64_t)i * 75 && fo_sil[i] == (i >= 8u && i < 12u));
 /* the gap ends at a minor AU (13): it and 14, 15 are silence too, until the major 16 */
 nf = 0;
 for (i = 0; i < 24u; i++)
  if (i < 8u || i >= 13u) { fa_[nf] = (struct ub_clip_au){ (int64_t)i * 75, 75, 0, 100, (uint8_t)(i % 4u == 0), 0 }; fa_off[nf++] = i; }
 n = fill(fa_, fa_off, nf, 0, 24 * 75, 0, &sh, fo_au, fo_off, fo_sil, UB_AUD_SEG_AUS);
 CHECK(n == 24);
 for (i = 0; i < 24u && (int)i < n; i++) CHECK(fo_au[i].t == (int64_t)i * 75 && fo_sil[i] == (i >= 8u && i < 16u));
}
static void aud_fill_grid_no_overlap(void) {
 const struct ub_aud_sil sh = { 2880, 768, 1, 2880 };
 int64_t last_end = -1;
 uint32_t s, i;
 int n;
 /* file AUs of 2880 on the grid of 0 up to 3 frames before the boundary at 90000, then one AU off the grid at 89500
  * (a sparse container's next block) that reaches 2380 into the next segment; segments [0, 90000) and [90000, 180000).
  * The second segment sees that AU only through its window: without it, its first silence (92160) would overlap it */
 uint32_t nf = 0;
 for (i = 0; i < 28u; i++) { fa_[nf] = (struct ub_clip_au){ (int64_t)i * 2880, 2880, 0, 768, 1, 0 }; fa_off[nf++] = i; }
 fa_[nf] = (struct ub_clip_au){ 89500, 2880, 0, 768, 1, 0 }; fa_off[nf++] = 99;
 for (s = 0; s < 2u; s++) {
  int64_t lo = 90000 * (int64_t)s, hi = lo + 90000;
  struct ub_clip_au w[64];
  uint64_t wo[64];
  uint32_t m = 0;
  /* the window a segment sees: the file AUs of [lo - edge, hi + edge) */
  for (i = 0; i < nf; i++) if (fa_[i].t >= lo - UB_AUD_FILL_EDGE && fa_[i].t < hi + UB_AUD_FILL_EDGE) { w[m] = fa_[i]; wo[m++] = fa_off[i]; }
  n = fill(w, wo, m, lo, hi, 0, &sh, fo_au, fo_off, fo_sil, UB_AUD_SEG_AUS);
  CHECK(n > 0);
  for (i = 0; (int)i < n; i++) {
   CHECK(fo_au[i].t >= lo && fo_au[i].t < hi && fo_au[i].t >= last_end);   /* owned once, in order, never overlapping */
   last_end = fo_au[i].t + fo_au[i].dur;
   if (fo_sil[i]) CHECK(fo_au[i].t % 2880 == 0);                            /* on the grid */
  }
  /* 28 .. 30 silence, the last ends at 89280; [89280, 89500) stays a gap (under one frame); then the AU */
  if (s == 0) CHECK(n == 32 && fo_sil[30] && fo_au[30].t == 86400 && !fo_sil[31] && fo_au[31].t == 89500);
  /* the next segment's silence resumes on the grid after that AU's end (92380): at 95040 */
  if (s == 1) CHECK(n > 0 && fo_sil[0] && fo_au[0].t == 95040);
 }
 CHECK(last_end > 95040);
}

/* A plan's format is the answered one only with the same PES layout: ext2 and the core's split included */
static void aud_plan_is_layout(void) {
 struct ub_aud_afmt f;
 reset();
 plan_m.st = (struct ub_clip_stream){ .stream_type = 0x84, .sid = 0xfd, .ext = 0x71, .ext2 = 0x72, .split = 300 };
 plan_fmt(&plan_m, &f);
 CHECK(plan_is(&plan_m, &f));
 f.st.ext2 = 0;
 CHECK(!plan_is(&plan_m, &f));
 f.st.ext2 = 0x72; f.st.split = 299;
 CHECK(!plan_is(&plan_m, &f));
 f.st.split = 300; f.st.priv[3] = 1;
 CHECK(!plan_is(&plan_m, &f));
}

/* a description a format's desc op returns is bound to the plan's generator (the op does not know it); an AU that
 * carries none answers 0 */
static void aud_plan_desc_bound(void) {
 static uint8_t au[AU_LEN];
 struct ub_aud_desc d;
 reset();
 gen.major_every = 4;
 plan_m.ref_desc.gen = 0x55;
 memset(au, 0, sizeof au);
 au[0] = 8;                                               /* AU 8: a major */
 memset(&d, 0, sizeof d);
 CHECK(plan_desc(&plan_m, au, AU_LEN, &d) == 1 && d.gen == 0x55 && d.coding == MARK_CODING && d.d[0] == 8);
 au[0] = 9;                                               /* AU 9: a minor */
 CHECK(plan_desc(&plan_m, au, AU_LEN, &d) == 0);
}

/* The planner side of a split stream: its silence AUs ride like its file AUs, two PES each with the AU's PTS, the
 * core (split bytes) first; the reader's format keeps ext2 and split */
static void aud_fill_split_stream(void) {
 uint32_t h, u0, n, i;
 reset();
 plan_m.st = (struct ub_clip_stream){ .stream_type = MARK_CODING, .sid = 0xfd, .ext = 0x71, .ext2 = 0x72, .split = 300 };
 load(1, 2);
 bind(0, &plan_m, 500);
 start(2);
 h = open_r(0, 0);
 seg_units(0, 0, &u0, &n);
 read_units(h, u0, n);
 parse_pes(n, 0, 0);
 CHECK(n_pes == 62u && !plan_m.failed);
 for (i = 0; i + 1u < n_pes && i < 62u; i += 2u) {
  CHECK(pes_v[i].t == pes_v[i + 1u].t && pes_v[i].t == 1800 + (int64_t)(i >> 1) * AU_DUR);
  CHECK(pes_v[i].len == 300u && pes_v[i + 1u].len == AU_LEN - 300u);
  if (i < 30u) CHECK(!memcmp(pes_v[i].es, "SIL", 3));
  else CHECK(le32_at(pes_v[i].es) == (i >> 1) - 15u);
 }
}

/* the segment of the current load's reserve 0 that owns timeline time t: read through reader h[clip] (opened on demand) */
static void read_seg_at(int64_t t, uint32_t h[3]) {
 struct ub_clip_geom g;
 struct ub_clip_seg sg;
 uint8_t v[4];
 uint32_t k, s, u0, n;
 for (k = 0; k < 3u; k++) {
  if (ub_aud_load_geom(&aud, aud.cur, k, &g, v)) break;
  for (s = 0; s < g.segs; s++) {
   ub_clip_seg_of(&g, s, 0, &sg);
   if (t < sg.lo || t >= sg.hi) continue;
   if (!h[k]) h[k] = open_r(0, k);
   seg_units(k, s, &u0, &n);
   read_units(h[k], u0, n);
   parse_pes(n, k, 0);
   return;
  }
 }
 CHECK(!"no segment owns t");
}

#include <setjmp.h>
#include "tests/hosts/bdv/audio_index_test.h"
#include "tests/hosts/bdv/audio_reserve_test.h"

/* APTS on either side of the observed cue return, then the first
 * complete marker group. The recording gives positions only, leaving the read sequence unknown.
 * Exercise both reusing the handle and reopening it at these positions. */
static void cue_feed(void) {
 static const uint32_t pts[] = {3346672,3307072,3321472,4297072};
 reset();
 stick_begin();
 uint32_t size = stick_wav("Cue.wav",400,5,0);
 stick_end();
 struct ub_aud_plan *p = NULL;
 CHECK(admit("Cue.wav",size,&p) == UB_AUD_ADM_OK && p);
 if (!p) return;
 /* Use the real CBR mapper and byte swap with a seekable pattern
  * instead of storing an entire 180 s fixture in the test volume. */
 struct ub_aud_raw *raw = p->ctx;
 raw->cbr.count = 36000;
 raw->n_ext = 1; raw->ext[0] = (struct ub_vol_extent){ .lba = 1u << 20, .sectors = 1u << 17 };
 raw->dev.sectors = 1u << 21;
 large_audio.start = (uint64_t)512 << 20; large_audio.size = 1u << 26; large_audio.damage = 0;
 for (uint32_t i=0; i<sizeof large_audio.bytes; i++) large_audio.bytes[i] = pattern(i);
 p->end = 180 * 90000; p->res.count = 36000;
 p->size = 34560044;
 load(1,7);
 struct ub_aud_seg *seg = aud.load[aud.cur].seg;
 seg->in = 524280;
 seg->out = 12483727;
 bind(0,p,0);
 put_plan(p);
 start(7);
 uint32_t h = open_r(0,0);
 io_auto = 1;
 CHECK(start_el(0,0));
 for (unsigned j=0; j<sizeof pts/sizeof *pts; j++) {
  if (j==1 || j==2) {
   ub_aud_cancel(&aud,1);
   if (j==2) { CHECK(!ub_aud_close(&aud,h)); start(7); h = open_r(0,0); }
   CHECK(start_el(0,0));
  }
  uint32_t second = (pts[j]-524280)/45000u, u, n;
  seg_units(0,second,&u,&n);
  read_units(h,u,n);
  parse_pes(n,0,4);
  CHECK(n_pes==200 && !p->failed);
  for (uint32_t i=0; i<n_pes; i++) {
   uint32_t index = second*200+i;
   CHECK(pes_v[i].t == index*450 && pes_v[i].len == 960);
   if (pes_v[i].len!=960) continue;
   for (uint32_t k=0; k<960; k++)
    CHECK(pes_v[i].es[k]==pattern(44u+index*960u+(k^1u)));
  }
 }
 CHECK(!ub_aud_close(&aud,h));
 large_audio.size = 0;
}

/* Synthetic coreless stream with real cadence. The high-lead major at
 * 1280 requires a rising timing ramp at a fresh one-second entry. */
static struct ub_aud_plan *thd_track(unsigned sub,unsigned damage) {
 reset(); stick_begin();
 unsigned size=0;
 for (unsigned i=0;i<9600;i++) {
  unsigned lead=i>=1190 && i<1280 ? (i-1190)*20 : i>=1280 && i<1325 ? (1325-i)*40 : 0;
  unsigned n=thd_frame(content+size,i,sub,36,i ? lead : 7);
  if (damage && i==damage) content[size+n-3]^=1;
  size+=n;
 }
 stick_file("Film.ThD",content,size,0);
 stick_end();
 struct ub_aud_plan *p=NULL;
 CHECK(!admit("Film.ThD",size,&p) && p && !p->end);
 if (!p) return NULL;
 while (p->res.waits || p->res.to==UB_RES_NONE || p->res.to<2400) if (!ub_aud_io_pass(&aud)) break;
 CHECK(!p->res.broken && p->grid.input==65489 && !p->grid.output);
 CHECK(p->coding==0x83 && p->presentation==6 && p->fs==1 && p->substreams==sub);
 load(1,2); bind(0,p,0); put_plan(p); start(2);
 return p;
}

static void thd_segment(unsigned first,unsigned real,unsigned until,unsigned origin) {
 CHECK(n_pes==1200);
 uint16_t last=0;
 for (unsigned i=0;i<n_pes;i++) {
  struct pes *v=pes_v+i;
  unsigned j=first+i, file=j>=real && j<until;
  CHECK(v->sid==0xfd && v->ext==0x72 && v->t==j*75);
  struct ub_thd_frame f;
  CHECK(!ub_thd_read(v->es,v->len,file ? 4 : 3,0,&f));
  if (file) {
   unsigned off=j*156+((j+127)/128)*32;
   CHECK(v->len==156+32*!(j&127) && !memcmp(v->es,content+off,v->len));
  } else CHECK(v->len==(!((j-origin)&127) ? 120u : 22u));
  if (f.major) CHECK(f.time.output==(uint16_t)(j*40));
  uint16_t step=f.time.input-last;
  if (i) CHECK(step && 128*pes_v[i-1].len<=6000*step);
  CHECK(128*v->len<=6000*(uint16_t)(j*40-f.time.input));
  last=f.time.input;
 }
}

static void thd_51_lead(void) {
 struct ub_aud_plan *p=thd_track(2,0);
 if (!p || p->failed) return;
 while (ub_aud_io_pass(&aud)) {}
 CHECK(!p->failed && p->end==9600*75);
 uint32_t h[3]={0};
 read_seg_at(90000,h);
 CHECK(!p->failed && n_pes==1200);
 /* A fresh entry at 1200 ramps through FILL to the major at
  * 1280 with 1800 samples of lead. Stay on the 5.1 bed. */
 for (unsigned i=0;i<n_pes;i++) {
  struct ub_thd_frame f;
  const struct pes *v=pes_v+i;
  CHECK(!ub_thd_read(v->es,v->len,2,0,&f));
  if (i<80) CHECK(v->len==(i ? 16u : 90u));
  if (i==80) CHECK(f.major && v->len==108 && f.time.input==(uint16_t)(65496+1280*40-1800));
 }
}

static void thd_seek(void) {
 struct ub_aud_plan *p=thd_track(4,0);
 if (!p) return;
 while (ub_aud_io_pass(&aud)) {}
 CHECK(p->end==9600*75 && !p->failed);
 uint32_t h[3]={0};
 read_seg_at(90000,h);
 CHECK(!p->failed);
 thd_segment(1200,1280,9600,1200);
 read_seg_at(180000,h);
 thd_segment(2400,2400,9600,2400); /* no spurious restart on a normal EP */
 read_seg_at(0,h);
 thd_segment(0,0,9600,0);
}

static void thd_retry(void) {
 struct ub_aud_plan *p=thd_track(4,0);
 if (!p) return;
 while (ub_aud_io_pass(&aud)) {}
 uint32_t h=open_r(0,0),u=128;
 av_base=u*32;
 piece(h,u,1); /* off the EP and off the restart grid */
 parse_pes(1,0,0);
 CHECK(n_pes && pes_v[0].len==120 && pes_v[0].t==185*75);
 struct ub_aud_front *front=aud.rd[0].front;
 int64_t next=front->timing.next;
 CHECK(front->timing.valid && front->timing.silence && next==187);
 uint64_t ret=1;
 cp.rc_next=-10101; script=serve_always;
 CHECK(read_at(h,(u+1)*32,100*UB_CLIP_UNIT_BYTES,&ret)==UB_AUD_PARTIAL && !ret);
 CHECK(aud.rd[0].front==front && front->timing.next==next && !aud.rd[0].desc_ok);
 piece(h,u+1,100);
 parse_pes(101,0,0);
 CHECK(!p->failed && n_pes>72 && pes_v[2].len==22 && pes_v[71].t==256*75 && pes_v[71].len==188);
 CHECK(aud.rd[0].desc_ok && aud.rd[0].desc.d[23]==2);
}

static void thd_frontier(void) {
 struct ub_aud_plan *p=thd_track(4,0);
 if (!p) return;
 uint32_t h[3]={0};
 worker_stands=1;                                                     /* far from the run, and nothing comes */
 read_seg_at(450000,h);
 CHECK(!p->failed && aud.ev.fed_gen[0]==UB_AUD_NONE);
 thd_segment(6000,9600,9600,6000);
 worker_stands=0;
 read_seg_at(540000,h);
 CHECK(!p->failed && aud.ev.fed_gen[0]!=UB_AUD_NONE);
 thd_segment(7200,7296,9600,6000);
}

static void thd_damage(void) {
 struct ub_aud_plan *p=thd_track(4,530);
 if (!p) return;
 while (ub_aud_io_pass(&aud)) {}
 uint32_t h[3]={0};
 read_seg_at(0,h);
 CHECK(!p->failed && p->bad.count==1 && p->bad.time[0]==530*75);
 thd_segment(0,0,530,530);
 read_seg_at(90000,h);
 CHECK(!p->failed);
 thd_segment(1200,1280,9600,530); /* 162-slot lookahead already ramped up */
}

/* The next arrival starts a new scan window. The previous AU still
 * needs two sample periods, even when both decode deadlines fit. */
static void thd_window(void) {
 reset(); stick_begin();
 unsigned size=0,i=0;
 while (size<262144) {
  unsigned n=262144-size, bytes=n<240 ? (n-8)/2 : 36;
  size+=thd_frame(content+size,i++,2,bytes,0);
 }
 CHECK(size==262144);
 size+=thd_frame(content+size,i,2,36,39);
 stick_file("Edge.thd",content,size,0);
 stick_end();
 struct ub_aud_plan *p=NULL;
 CHECK(!admit("Edge.thd",size,&p) && p);
 while (ub_aud_io_pass(&aud)) {}
 CHECK(p && p->res.broken && p->res.to<i);              /* the run ends before what a decoder cannot take */
 if (p) put_plan(p);
}

static void thd_eof(void) {
 for (unsigned last=0;last<2;last++) {
  reset(); stick_begin();
  unsigned n=thd_frame(content,0,2,36,41);
  uint8_t *sd=content+72;
  put_bits(content+4,32,32,0xc10002);
  put_bits(content+4,112,16,0x8000|171); thd_fix_major(content+4,28);
  put_bits(sd,32,12,0x210); put_bits(sd,115,6,0);
  thd_fix_restart(sd,1); thd_fix_body(sd,36);
  unsigned m=thd_frame(content+n,1,2,4,last ? 11u-40 : 31u-40);
  CHECK(n==108 && m==16);
  stick_file("Mono.thd",content,n+m,0); stick_end();
  struct ub_aud_plan *p=NULL;
  CHECK(!admit("Mono.thd",n+m,&p) && p);
  while (ub_aud_io_pass(&aud)) {}
  if (!p) return;
  if (last) { CHECK(p->res.broken && !p->res.to); put_plan(p); continue; }
  const struct supply *x=&((struct ub_aud_raw *)p->ctx)->supply;
  CHECK(!p->failed && p->end==150 && x->restart==60 && x->fifo->delay+40-x->fifo->cost==59);
  load(1,2); bind(0,p,0); put_plan(p); start(2);
  uint32_t handles[3]={0};
  io_auto=1; read_seg_at(0,handles); io_auto=0;
  CHECK(n_pes==2 && !p->failed && !p->bad.count);
  CHECK(!memcmp(pes_v[0].es,content,n) && !memcmp(pes_v[1].es,content+n,m));
 }
}

static void thd_fifo(void) {
 struct ub_thd_fifo q={0};
 for (int i=0;i<100;i++) CHECK(!ub_thd_push(&q,1200,5000,40,6000));
 CHECK(q.bytes==120000 && ub_thd_push(&q,1200,5000,40,6000)<0);
 q=(struct ub_thd_fifo){0};
 for (int i=0;i<5000;i++) CHECK(!ub_thd_push(&q,16,65535,40,171));
 CHECK(q.count==1639 && q.bytes==1639*16);
}

/* A visible target needs more lead than can be earned in a single EP.
 * Carry the earned room, then rejoin the first reachable file major. */
static void thd_climb(void) {
 reset();
 struct ub_aud_reader *rd=aud.rd;
 rd->fmt.fs=1;
 rd->fmt.ref=(struct ub_aud_desc){.len=80,.d={[19]=171,[20]=32}};
 struct ub_thd_fifo q={0};
 aud.staged->timing=(struct ub_aud_timing){.room=60,.valid=1};
 unsigned joined=0;
 for (unsigned base=0;base<2400;base+=1200) {
  unsigned nf=0;
  for (unsigned i=0;i<1404;i++) {
   unsigned g=base+i;
   struct ub_clip_au au={.t=g*75,.lead=50000,.len=16,.independent=g>=1250 && !((g-1250)&127)};
   if (g>1250 && ((g-1250)&127)==1) au.lead-=20; /* preceding restart costs 60 samples */
   if (au.independent) { au.len=80; aud.fau[nf++]=au; }
   if (i<1200) { aud.au[i]=au; aud.sil[i]=g<1250; }
  }
  CHECK(thd_lengths(&aud,0,1200,0,nf,rd)==1200);
  for (unsigned i=0;i<1200;i++) {
   struct ub_clip_au *au=aud.au+i;
   if (!aud.sil[i] && !joined) { joined=base+i; CHECK(au->independent && au->lead==50000); }
   CHECK(!ub_thd_push(&q,au->len,au->lead,40,171));
  }
  if (!base) {
   CHECK(!joined && q.delay>32000);
   aud.staged->timing=(struct ub_aud_timing){1200,q.delay+40-q.cost,1,1,1200&127,q.delay};
  }
 }
 CHECK(joined==1890);
}

/* The larger BSI cannot fit the pinned silence frame. Damage the next
 * frame so the real Loader 1 writer has to fall back to AU zero. */
static void ec3_variable(void) {
 reset(); stick_begin();
 unsigned off=0;
 for (unsigned i=0;i<65;i++) {
  uint8_t *p=content+off;
  unsigned n=eac3x(p,0,0,i ? 128 : 48,3,2,0,16,-1,i==29 ? 0 : -1,i ? 21 : 31);
  if (i==29) { put_bits(p,54,6,63); crc_end(p,2,n); }
  if (i==30) p[n-1]^=1;
  off+=n;
 }
 stick_file("Voice.ec3",content,off,0); stick_end();
 struct ub_aud_plan *p=NULL;
 CHECK(!admit("Voice.ec3",off,&p) && p);
 if (!p) return;
 while (ub_aud_io_pass(&aud)) {}
 CHECK(p->end==65*2880 && !p->failed);
 load(1,2); bind(0,p,0); put_plan(p); start(2);
 uint32_t h[3]={0};
 io_auto=1; read_seg_at(0,h); io_auto=0;
 CHECK(!p->failed && n_pes==32 && p->bad.count==1 && pes_v[29].len==256);
 for (unsigned i=0;i<n_pes;i++) CHECK(pes_v[i].tp);
 for (unsigned i=30;i<n_pes;i++)
  CHECK(pes_v[i].len==96 && dd_header(pes_v[i].es,96,0x84)==54 && !memcmp(pes_v[i].es,content,6));
}

static void pair_variable(void) {
 reset(); stick_begin();
 unsigned off=0;
 for (unsigned i=0;i<70;i++) {
  uint8_t *p=content+off;
  unsigned core=ac3(p,30,0,7,1);
  memset(p+7,0,core-7); ac3_crcs(p,core);
  unsigned n=eac3x(p+core,1,0,i&1 ? 1536 : 768,3,5,0,16,0x1a00,-1,21);
  if (i==30) p[core+n-1]^=1;
  off+=core+n;
 }
 stick_file("Pair.ec3",content,off,0); stick_end();
 struct ub_aud_plan *p=NULL;
 CHECK(!admit("Pair.ec3",off,&p) && p);
 if (!p) return;
 while (ub_aud_io_pass(&aud)) {}
 CHECK(p->end==70*2880 && !p->failed && p->objects==UB_AI_OBJECTS_KNOWN);
 load(1,2); bind(0,p,0); put_plan(p); start(2);
 uint32_t h[3]={0};
 io_auto=1; read_seg_at(0,h); io_auto=0;
 CHECK(n_pes==64 && !p->failed && p->bad.count==1);
 for (unsigned i=0;i+1<n_pes;i+=2) {
  const struct pes *a=pes_v+i,*b=a+1;
  CHECK(a->t==b->t && a->ext==0x71 && b->ext==0x72 && a->len==1792);
  CHECK(a->tp && !b->tp);
  CHECK(b->len==(i<60 && (i&2) ? 3072u : 1536u));
  CHECK(ub_dd_bytes(b->es,b->len)==b->len && !crc16(b->es+2,b->len-2));
 }
}

static void thd_phase(void) {
 for (unsigned bad=0;bad<3;bad++) {
  reset(); stick_begin();
  unsigned size=0;
  for (unsigned i=0;i<400;i++) {
   unsigned j=i;
   if (bad==1 && i==128) j=129;
   unsigned n=thd_frame(content+size,j,4,36,bad==0 && i==201 ? 37 : 0); /* 3-sample step, 156 bytes require 4 */
   if (bad && j!=i) {
    put_bits(content+size,16,16,65496+i*40);
    content[size]&=15;
    unsigned x=par8(content+size,12);
    content[size]|=(uint8_t)((15^x^(x>>4))<<4);
   }
   if (bad==2 && i==256) {
    uint8_t *sd=content+size+44;
    for (unsigned k=0;k<3;k++,sd+=36) {
     put_bits(sd,16,16,i*40+1);
     thd_fix_restart(sd,k==0 ? 2 : k==1 ? 6 : 8);
     thd_fix_body(sd,36);
    }
   }
   size+=n;
  }
  stick_file("Bad.thd",content,size,0); stick_end();
  struct ub_aud_plan *p=NULL;
  CHECK(!admit("Bad.thd",size,&p) && p);
  while (ub_aud_io_pass(&aud)) {}
  CHECK(p && p->res.broken && (p->res.to==UB_RES_NONE || p->res.to<=256));
  if (p) put_plan(p);
 }
}

static void xg_reader(void) {
 static uint8_t frames[160*2208];
 unsigned off[161]={0};
 for (unsigned i=0;i<160;i++) {
  off[i+1]=off[i]+xg_frame(frames+off[i],(i%4)*4);
  frames[off[i]+100]=(uint8_t)i;
 }
 reset(); stick_begin();
 stick_file("MA.dts",frames,off[160],1);
 stick_file("MA.ec3",frames,off[160],0);
 stick_file("Short.dts",frames,off[160]-1,0);
 frames[off[133]+2144+43]^=1;
 stick_file("Late.dts",frames,off[160],0);
 frames[off[133]+2144+43]^=1;
 stick_end();
 struct ub_aud_plan *p;
 CHECK(admit("MA.ec3",off[160],&p)==UB_AUD_ADM_FORMAT);
 CHECK(!admit("Short.dts",off[160]-1,&p) && p);
 while (ub_aud_io_pass(&aud)) {}
 /* One byte short: the file ends at its last whole AU. */
 CHECK(p && !p->failed && p->end==159*UB_DTS_TICKS);
 put_plan(p);
 CHECK(!admit("Late.dts",off[160],&p) && p);
 while (ub_aud_io_pass(&aud)) {}
 CHECK(p && !p->failed && p->fmt->prepare(p,content+3*off[160]-1+off[133],off[134]-off[133])==1);
 put_plan(p);
 CHECK(!admit("MA.dts",off[160],&p) && p);
 if (!p) return;
 CHECK(!p->end);
 while (ub_aud_io_pass(&aud)) {}
 CHECK(p->end==160*960 && !p->failed);
 CHECK(p->fmt->prepare(p,frames,off[1]-1)<0);
 load(1,2); bind(0,p,0); put_plan(p); start(2);
 uint32_t handles[3]={0};
 io_auto=1;
 for (unsigned seg=0;seg<2;seg++) {
  read_seg_at(seg*90000,handles);
  /* ceil(90000/960)=94 and ceil(180000/960)=188 starts. */
  CHECK(n_pes==188 && !p->failed);
  for (unsigned i=0;i+1<n_pes;i+=2) {
   unsigned j=seg*94+i/2;
   struct pes *a=pes_v+i, *b=a+1;
   CHECK(a->sid==0xfd && a->ext==0x71 && b->sid==0xfd && b->ext==0x72);
   CHECK(a->t==j*960 && b->t==a->t && a->len==2012);
   if (j<160) {
    CHECK(b->len==off[j+1]-off[j]-2012 && !memcmp(a->es,frames+off[j],2012));
    CHECK(!memcmp(b->es,frames+off[j]+2012,off[j+1]-off[j]-2012));
   } else CHECK(b->len==184 && !ub_xg_check(a->es,2196));
  }
 }
 io_auto=0;
}

static void xg_cancel(void) {
 reset(); stick_begin();
 uint32_t n=0;
 for (unsigned i=0;i<90;i++) n+=xg_frame(content+n,8);
 stick_file("MA.dts",content,n,0);
 stick_end();
 struct ub_aud_want w={.media=tmedia,.size=n,.path_len=6,.path="MA.dts"};
 struct ub_aud_plan *p;
 for (unsigned done=0; done<2; done++) {
  aud.host.ticket=ub_aud_plan_post(&aud,&w);
  for (unsigned i=0;i<4;i++) CHECK(ub_aud_io_pass(&aud));
  struct ub_aud_raw *r=aud.io->done_plan ? aud.io->done_plan->ctx : NULL;
  CHECK(r && r->index && !r->index->known);
  if (!r) return;
  if (done) while (ub_aud_io_pass(&aud)) {}
  ub_ah_pass(&aud,1000,0); /* no live attempt owns this ticket */
  CHECK(!aud.host.ticket && !aud.io->want_ticket && !aud.io->done_plan);
  ub_aud_io_pass(&aud);
  CHECK(!r->used && !r->index && !r->ext && !aud.io->charged);
 }
 CHECK(!admit("MA.dts",n,&p) && p);
 if (p) put_plan(p);
 while (ub_aud_io_pass(&aud)) {}
 uint32_t t=ub_aud_plan_post(&aud,&w);
 for (unsigned i=0;i<4;i++) CHECK(ub_aud_io_pass(&aud));
 set_size(); /* same name and bytes but a different stick before first scan */
 int why;
 uint8_t digest[32];
 CHECK(ub_aud_plan_take(&aud,t,&p,&why,digest)==1 && p);
 while (ub_aud_io_pass(&aud)) {}
 CHECK(p->failed && !p->end);
 put_plan(p);
}

static void ec3_reader(void) {
 static uint8_t frames[100*2560];
 struct ub_aud_plan *p;
 for (unsigned i=0; i<100; i++) eac3x(frames+i*2560,0,0,1280,3,7,1,16,-1,-1,i==59 ? 29 : 31);
 reset();
 stick_begin();
 stick_file("Cut.ac3",frames,sizeof frames,0);
 stick_file("Cut.dts",frames,sizeof frames,0);
 frames[50*2560+300]^=1;
 stick_file("Mid.ec3",frames,sizeof frames,0);
 frames[50*2560+300]^=1;
 frames[60*2560+300]^=1;
 stick_file("Cut.ec3",frames,sizeof frames,1);
 stick_end();
 CHECK(admit("Cut.ac3",sizeof frames,&p)==UB_AUD_ADM_FORMAT);
 CHECK(admit("Cut.dts",sizeof frames,&p)==UB_AUD_ADM_FORMAT);
 CHECK(!admit("Mid.ec3",sizeof frames,&p) && p && p->fmt->prepare(p,frames+60*2560,2560)==1);
 if (p) put_plan(p);
 CHECK(!admit("Cut.ec3",sizeof frames,&p) && p);
 if (!p) return;
 while (ub_aud_io_pass(&aud)) {}
 CHECK(p->end && !p->failed);
 load(1,2); bind(0,p,0); put_plan(p); start(2);
 uint32_t handles[3]={0}, muted=0, real=0;
 io_auto=1;
 read_seg_at(60*2880,handles);
 for (unsigned i=0; i<n_pes; i++) {
  const struct pes *e=&pes_v[i];
  unsigned index=(unsigned)(e->t/2880);
  CHECK(e->len==2560 && dd_header(e->es,e->len,0x84));
  if (index<60) { CHECK(!memcmp(e->es,frames+index*2560,2560)); real++; }
  else { CHECK((e->es[6]&0xc0)==0x40); muted++; } /* previous dialnorm */
 }
 CHECK(real==28 && muted==3 && !p->failed && p->bad.count==1);
 io_auto=0;
}

/* The faster one-block grid still fits a segment. A damaged
 * dependent frame mutes the complete group, never just its tail. */
static void ec3_71_reader(void) {
 static uint8_t frames[400*1108];
 for (unsigned i=0;i<400;i++) {
  uint8_t *p=frames+i*1108;
  eac3(p,0,0,310,0,7,1);
  eac3x(p+620,1,0,244,0,5,0,16,0x1a00,-1,31);
 }
 frames[180*1108+900]^=1;
 reset(); stick_begin();
 stick_file("Eight.EaC3",frames,sizeof frames,1);
 stick_end();
 struct ub_aud_plan *p;
 CHECK(!admit("Eight.EaC3",sizeof frames,&p) && p);
 if (!p) return;
 while (ub_aud_io_pass(&aud)) {}
 CHECK(p->end && !p->failed && p->objects==UB_AI_OBJECTS_KNOWN);   /* a 7.1 pair: known, no objects */
 load(1,2); bind(0,p,0); put_plan(p); start(2);
 uint32_t handles[3]={0};
 io_auto=1;
 read_seg_at(0,handles);
 CHECK(n_pes==188 && !p->failed && p->bad.count==1);
 for (unsigned i=0;i<n_pes;i++) {
  const struct pes *e=pes_v+i;
  struct ub_aud_struct key;
  struct ub_dd dd;
  CHECK(e->t==i*480 && e->sid==0xfd && e->ext==0x72 && e->len==1108);
  CHECK(e->tp);
  CHECK(!ub_dd_read(e->es,e->len,&key,&dd) && dd.n==2 && dd.f[1].chanmap==0x1a00);
  CHECK((!memcmp(e->es,frames+i*1108,1108))==(i<180));
 }
 io_auto=0;
}

/* A 24-bit sample may cross a TS packet. File offsets advance by
 * three bytes while a Blu-ray mono sample occupies six. */
static void mono_pcm_reader(void) {
 reset(); stick_begin();
 unsigned n=wav(content,1,96000,24,1,4,1440*205,1440*205);
 stick_file("Mono.wav",content,n,1);
 stick_end();
 struct ub_aud_plan *p;
 CHECK(!admit("Mono.wav",n,&p) && p);
 if (!p) return;
 CHECK(p->presentation==1 && p->fs==4 && p->st.priv[2]==0x14);
 load(1,2); bind(0,p,0); put_plan(p); start(2);
 uint32_t handles[3]={0};
 io_auto=1;
 for (unsigned seg=0;seg<2;seg++) {
  read_seg_at(seg*90000,handles);
  CHECK(n_pes==200 && !p->failed);
  for (unsigned j=0;j<n_pes;j++) {
   unsigned g=seg*200+j;
   const struct pes *v=pes_v+j;
   CHECK(v->t==g*450 && v->len==2884 && !memcmp(v->es,p->st.priv,4));
   if (v->len!=2884) break;
   const uint8_t *q=v->es+4;
   for (unsigned i=0;i<480;i++,q+=6) {
    const uint8_t *s=g<205 ? content+n-1440*205+g*1440+i*3 : (const uint8_t[3]){0};
    if (q[0]!=s[2] || q[1]!=s[1] || q[2]!=s[0] || q[3] || q[4] || q[5]) { CHECK(0); break; }
   }
  }
 }
 io_auto=0;
}

static void ma_short_core(void) {
 reset(); stick_begin();
 unsigned size=0;
 for (unsigned i=0;i<500;i++) size+=small_ma(content+size,1,24);
 stick_file("Mono.dts",content,size,0);
 stick_end();
 struct ub_aud_plan *p;
 CHECK(!admit("Mono.dts",size,&p) && p);
 if (!p) return;
 while (ub_aud_io_pass(&aud)) {}
 CHECK(!p->failed && p->end==500*960 && p->st.split==512 && p->presentation==1);
 load(1,2); bind(0,p,0); put_plan(p); start(2);
 uint32_t handles[3]={0};
 io_auto=1;
 read_seg_at(90000,handles);
 CHECK(n_pes==188 && !p->failed);
 for (unsigned i=0;i+1<n_pes;i+=2)
  CHECK(pes_v[i].len==512 && pes_v[i+1].len==72 && pes_v[i].t==pes_v[i+1].t);
 io_auto=0;
}

static void hra_reader(void) {
 static uint8_t frames[2108*120];
 struct ub_aud_desc d=extension_ref(frames,1);
 unsigned n=0;
 CHECK(!ub_aud_silence_au(&d,0,frames,2108,&n) && n==2108);
 for (unsigned i=1;i<120;i++) memcpy(frames+i*2108,frames,2108);
 reset(); stick_begin();
 stick_file("HRA.dts",frames,sizeof frames,1);
 stick_file("HRA.ec3",frames,sizeof frames,0);
 stick_end();
 struct ub_aud_plan *p;
 CHECK(admit("HRA.ec3",sizeof frames,&p)==UB_AUD_ADM_FORMAT);
 CHECK(!admit("HRA.dts",sizeof frames,&p) && p);
 if (!p) return;
 while (ub_aud_io_pass(&aud)) {}
 CHECK(p->end && !p->failed);
 CHECK(p->coding==0x85 && p->st.split==2012 && p->st.ext2==0x72);
 load(1,2); bind(0,p,0); put_plan(p); start(2);
 uint32_t handles[3]={0};
 io_auto=1;
 read_seg_at(0,handles);
 CHECK(n_pes>=186 && !(n_pes&1) && !p->failed);
 for (unsigned i=0;i+1<n_pes;i+=2) {
  const struct pes *a=pes_v+i,*b=a+1;
  CHECK(a->t==b->t && a->ext==0x71 && b->ext==0x72 && a->len==2012 && b->len==96);
 }
 io_auto=0;
}
static void dts_reader(void) {
 static uint8_t frames[200*2012];
 struct ub_aud_plan *p;
 for (unsigned i=0; i<200; i++) {
  memcpy(frames+i*2012,ld_header,13);
  frames[i*2012+13]=(uint8_t)i;
 }
 reset();
 stick_begin();
 stick_file("Cut.ac3",frames,sizeof frames,0);
 stick_file("Cut.dts",frames,sizeof frames,1);
 frames[199*2012+4]=15<<2;
 stick_file("Last.dts",frames,sizeof frames,0);
 frames[199*2012+4]=0xfc;
 frames[100*2012]^=1;
 stick_file("Mid.dts",frames,sizeof frames,0);
 frames[100*2012]^=1;
 frames[199*2012]^=1;
 stick_file("End.dts",frames,sizeof frames,0);
 frames[199*2012]^=1;
 stick_end();
 CHECK(admit("Cut.ac3",sizeof frames,&p)==UB_AUD_ADM_FORMAT);
 /* A damaged last sync is a tail shorter than one AU: the file ends at
  * the AU before it. The same damage mid-file still fails the plan. */
 for (unsigned i=0;i<2;i++) {
  CHECK(!admit(i ? "Mid.dts" : "End.dts",sizeof frames,&p) && p);
  while (ub_aud_io_pass(&aud)) {}
  CHECK(p && !p->failed && (i ? p->res.broken && !p->end : p->end==199*960));
  if (p) put_plan(p);
 }
 CHECK(!admit("Last.dts",sizeof frames,&p) && p);
 while (ub_aud_io_pass(&aud)) {}
 CHECK(p && p->end==200*960-30);
 if (p) put_plan(p);
 CHECK(!admit("Cut.dts",sizeof frames,&p) && p);
 if (!p) return;
 while (ub_aud_io_pass(&aud)) {}
 CHECK(p->end && !p->failed);
 load(1,2); bind(0,p,0); put_plan(p); start(2);
 uint32_t handles[3]={0};
 io_auto=1;
 read_seg_at(0,handles);
 CHECK(n_pes && !p->failed);
 for (unsigned i=0; i<n_pes; i++)
  CHECK(pes_v[i].t==i*960 && pes_v[i].len==2012 && i<200 && !memcmp(pes_v[i].es,frames+i*2012,2012));
 p->failed=1;
 read_seg_at(90000,handles);
 CHECK(n_pes);
 for (unsigned i=0; i<n_pes; i++)
  CHECK(pes_v[i].len==2012 && !memcmp(pes_v[i].es,ld_header,13) && pes_v[i].es[13]==6);
 io_auto=0;
}

/* A copy cut inside its last AU, or padded after it, plays to the last
 * whole AU instead of failing when the background scan reaches the end. */
static void tail_end(void) {
 static uint8_t frames[400*1792+2048];
 for (unsigned i=0;i<400;i++) ac3(frames+i*1792,30,0,7,1);
 memcpy(frames+400*1792,frames,1000);
 for (unsigned k=0;k<3;k++) {
  uint64_t size=400*1792+(k==1 ? 1000 : k==2 ? 2048 : 0);
  if (k==2) memset(frames+400*1792,0,2048);
  reset(); stick_begin();
  stick_file("Tail.ac3",frames,size,1);
  stick_end();
  struct ub_aud_plan *p=NULL;
  CHECK(!admit("Tail.ac3",size,&p) && p);
  if (!p) continue;
  while (ub_aud_io_pass(&aud)) {}
  CHECK(!p->failed && !p->res.broken && p->end==400*2880 && p->res.count==400);
  put_plan(p);
 }
}

/* A copy that starts inside a frame starts at its first three chained
 * frames, never at a lone sync word in the leading bytes. */
static void start_chain(void) {
 static uint8_t frames[20+100*1792];
 memset(frames,0x55,20);
 frames[0]=0x0b; frames[1]=0x77; frames[4]=30; frames[5]=8<<3;  /* a 1792-byte header leading nowhere */
 for (unsigned i=0;i<100;i++) ac3(frames+20+i*1792,30,0,7,1);
 reset(); stick_begin();
 stick_file("Junk.ac3",frames,sizeof frames,1);
 stick_end();
 struct ub_aud_plan *p=NULL;
 CHECK(!admit("Junk.ac3",sizeof frames,&p) && p);
 if (!p) return;
 while (ub_aud_io_pass(&aud)) {}
 CHECK(!p->failed && p->end==100*2880);
 put_plan(p);
 reset(); stick_begin();
 memset(frames,0,32); memcpy(frames,"DTSHDHDR",8); memcpy(frames+16,"STRMDATA",8);
 unsigned at=32;
 for (unsigned i=0;i<40;i++) at+=xg_frame(frames+at,0);
 put_bits(frames+28,0,32,at-32); memset(frames+at,0,80);
 stick_file("Mix.dtshd",frames,at+80,0); stick_end();
 CHECK(!admit("Mix.dtshd",at+80,&p) && p);
 if (!p) return;
 while (ub_aud_io_pass(&aud)) {}
 CHECK(!p->failed && p->end==40*UB_DTS_TICKS);
 put_plan(p);
}

/* Only unprobed damage reaches the reader. Fill repeats the last validated BSI. */
static void ac3_reader(void) {
 static uint8_t frames[100*1792];
 struct ub_aud_plan *p;
 uint32_t handles[3]={0};
 for (unsigned i=0; i<100; i++) ac3(frames+i*1792,30,0,3,1);
 for (unsigned k=0; k<3; k++) {
  reset();
  stick_begin();
  unsigned bad = k==0 ? 50 : k==1 ? 99 : 60;
  frames[bad*1792+1200] ^= 1;
  stick_file("Cut.ac3",frames,sizeof frames,1);
  stick_end();
  frames[bad*1792+1200] ^= 1;
  int result = admit("Cut.ac3",sizeof frames,&p);
  if (k<2) {
   CHECK(!result && p && ((struct ub_aud_raw *)p->ctx)->index);
   while (ub_aud_io_pass(&aud)) {}
   CHECK(p && !p->failed && p->fmt->prepare(p,content+bad*1792,1792)==1);
   if (p) put_plan(p);
   continue;
  }
  CHECK(result==UB_AUD_ADM_OK && p);
  if (!p) return;
  while (ub_aud_io_pass(&aud)) {}
  load(1,2); bind(0,p,0); put_plan(p); start(2);
  io_auto = 1;
  read_seg_at(60*2880,handles);
  unsigned muted_count=0, real=0;
  for (unsigned j=0; j<n_pes; j++) {
   const struct pes *e = &pes_v[j];
   unsigned index = (unsigned)(e->t/2880);
   CHECK(e->len==1792 && dd_header(e->es,e->len,0x81));
   if (index<60) { CHECK(!memcmp(e->es,frames+index*1792,1792)); real++; }
   else {
    unsigned bits=dd_header(frames+59*1792,1792,0x81);
    for (unsigned i=32; i<bits; i++) CHECK(!((frames[59*1792+i/8]^e->es[i/8]) & (128u>>(i%8))));
    muted_count++;
   }
  }
  CHECK(muted_count==3 && real==28 && !p->failed && p->bad.count==1);
  io_auto = 0;
 }
}

static void aud_corrupt_replan(void) {
 uint32_t h, u0, n, i;
 reset();
 gen.n_cor = 1; gen.cor[0] = 10;
 load(1, 2);
 bind(0, &plan_m, 0);
 start(2);
 h = open_r(0, 0);
 seg_units(0, 0, &u0, &n);
 read_units(h, u0, n);
 parse_pes(n, 0, 0);
 CHECK(n_pes == 32u && !plan_m.failed && plan_m.bad.count == 1u && plan_m.bad.time[0] == 10 * AU_DUR);
 for (i = 0; i < n_pes && i < 32u; i++) {
  CHECK(pes_v[i].t == (int64_t)i * AU_DUR);
  if (i < 10u) CHECK(is_au(&pes_v[i], i, 0));
  else CHECK(is_sil(&pes_v[i], "\x09\0\0\0"));
 }
 seg_units(0, 1, &u0, &n);
 read_units(h, u0, n);
 parse_pes(n, 0, 0);
 CHECK(n_pes == 31u && !plan_m.failed);
 for (i = 0; i < n_pes; i++) CHECK(is_au(&pes_v[i], 32u + i, 0));
}

/* the re-plan holds for the segment's later chunks: the chunk that finds the damage and every later one carry silence
 * from that AU on, the earlier chunk's AUs stay the file's */
static void aud_corrupt_chunks(void) {
 uint32_t h, u0, n, u, i;
 uint64_t ret;
 reset();
 gen.n_cor = 1; gen.cor[0] = 20;
 load(1, 2);
 bind(0, &plan_m, 0);
 start(2);
 h = open_r(0, 0);
 seg_units(0, 0, &u0, &n);
 memset(av_mem, 0, (size_t)n * UB_CLIP_UNIT_BYTES);
 av_base = u0 * 32u;
 script = serve_always;
 for (u = u0; u < u0 + n; u += 4u) {
  uint32_t m = u0 + n - u < 4u ? u0 + n - u : 4u;
  CHECK(read_at(h, u * 32u, m * UB_CLIP_UNIT_BYTES, &ret) == 0 && ret == m * UB_CLIP_UNIT_BYTES);
 }
 script = 0;
 parse_pes(n, 0, 0);
 CHECK(n_pes == 32u && !plan_m.failed && gen.cor_seen[0] >= 1u && plan_m.bad.count == 1u);
 for (i = 0; i < n_pes && i < 32u; i++) {
  if (i < 20u) CHECK(is_au(&pes_v[i], i, 0));
  else CHECK(is_sil(&pes_v[i], "\x13\0\0\0"));
 }
}

/* After a damaged AU's silence the next segment resumes the file only at an independent AU (a
 * major), not at the minor AUs after the boundary; the silence copies the last major emitted (25) */
static void aud_corrupt_truehd_until_major(void) {
 uint32_t h, u0, n, i;
 reset();
 gen.major_every = 5; gen.cold = 1;
 gen.n_cor = 1; gen.cor[0] = 28;
 load(1, 2);
 bind(0, &plan_m, 0);
 start(2);
 h = open_r(0, 0);
 seg_units(0, 0, &u0, &n);
 read_units(h, u0, n);
 parse_pes(n, 0, 0);
 CHECK(n_pes == 32u);
 for (i = 0; i < n_pes && i < 32u; i++) {
  if (i < 28u) CHECK(is_au(&pes_v[i], i, 0));
  else CHECK(is_sil(&pes_v[i], "\x19\0\0\0"));
 }
 seg_units(0, 1, &u0, &n);
 read_units(h, u0, n);
 parse_pes(n, 0, 0);
 CHECK(n_pes == 31u && !plan_m.failed);
 for (i = 0; i < n_pes && i < 31u; i++) {
  if (i < 3u) CHECK(is_sil(&pes_v[i], "\x19\0\0\0"));    /* 32, 33, 34: minor */
  else CHECK(is_au(&pes_v[i], 32u + i, 0));              /* 35 the next major */
 }
}

/* Eight distinct damaged AUs in a minute are tolerated. The ninth fails the plan, wakes the controller
 * and causes silence from that request on. Nine spread over more than a minute do not trigger this limit. */
static void aud_corrupt_burst_fails_plan(void) {
 uint32_t h[3] = { 0, 0, 0 }, k, i;
 uint64_t v;
 reset();
 for (k = 0; k < 9u; k++) gen.cor[k] = (90000u * k) / AU_DUR + 5u;  /* one in each of the first nine segments */
 gen.n_cor = 9;
 load(3, 2);
 bind(0, &plan_m, 0);
 start(2);
 for (k = 0; k < 8u; k++) read_seg_at(90000 * (int64_t)k, h);
 CHECK(!plan_m.failed && plan_m.bad.count == 8u);
 while (read(aud.ctl_fd, &v, sizeof v) > 0) {}
 read_seg_at(90000 * 8, h);
 CHECK(plan_m.failed && n_pes > 0);
 for (i = 0; i < n_pes; i++) {
  /* the failing chunk is produced again as silence (an earlier chunk's units keep the file's AUs) */
  if (pes_v[i].t >= (int64_t)gen.cor[8] * AU_DUR) CHECK(is_sil(&pes_v[i], 0));
  else CHECK(is_sil(&pes_v[i], 0) || is_au(&pes_v[i], (uint32_t)(pes_v[i].t / AU_DUR), 0));
 }
 CHECK(read(aud.ctl_fd, &v, sizeof v) == (ssize_t)sizeof v);
 read_seg_at(90000 * 9, h);                               /* the failed plan: silence only */
 CHECK(n_pes > 0);
 for (i = 0; i < n_pes; i++) CHECK(is_sil(&pes_v[i], 0));
 /* nine over 64 s of the file: one damaged AU every 8 s */
 reset();
 memset(h, 0, sizeof h);
 for (k = 0; k < 9u; k++) gen.cor[k] = (720000u * k) / AU_DUR + 5u;
 gen.n_cor = 9;
 load(3, 2);
 bind(0, &plan_m, 0);
 start(2);
 for (k = 0; k < 9u; k++) read_seg_at((int64_t)gen.cor[k] * AU_DUR, h);
 CHECK(!plan_m.failed && plan_m.bad.count == 9u);
 for (k = 0; k < 9u; k++) CHECK(gen.cor_seen[k] >= 1u);
}

/* Count damage in file-time order, whatever order seeks found the AUs (damaged() on its own): eight at 100-107 s, one at
 * 0 s, then 108 s: nine within 8 s fail the plan, also when the burst's middle comes last; nine spanning exactly 60 s do not, nine within 59.96 s do; a full list
 * drops the AU farthest in file time, so a later burst still counts */
static void aud_corrupt_file_time_order(void) {
 static const int64_t s[10] = { 100, 101, 102, 103, 104, 105, 106, 107, 0, 108 };
 struct ub_aud_plan q;
 uint32_t k;
 reset();
 memset(&q, 0, sizeof q);
 for (k = 0; k < 9u; k++) CHECK(!damaged(&aud, &q, s[k] * 90000));
 CHECK(damaged(&aud, &q, s[9] * 90000));
 memset(&q, 0, sizeof q);                                /* the burst's middle found last (a seek back) */
 for (k = 0; k < 9u; k++) if (k != 4u) CHECK(!damaged(&aud, &q, (100 + (int64_t)k) * 90000));
 CHECK(damaged(&aud, &q, 104 * 90000));
 memset(&q, 0, sizeof q);
 for (k = 0; k < 9u; k++) CHECK(!damaged(&aud, &q, (int64_t)k * 675000));   /* 7.5 s apart: 60 s from first to ninth */
 memset(&q, 0, sizeof q);
 for (k = 0; k < 8u; k++) CHECK(!damaged(&aud, &q, (int64_t)k * 675000));
 CHECK(damaged(&aud, &q, 8 * 675000 - AU_DUR));
 memset(&q, 0, sizeof q);
 for (k = 0; k < 16u; k++) CHECK(!damaged(&aud, &q, (int64_t)k * 720000));   /* 8 s apart: never nine in a minute */
 CHECK(q.bad.count == UB_AI_DAMAGE_KEEP);
 for (k = 0; k < 8u; k++) CHECK(!damaged(&aud, &q, 90000000 + (int64_t)k * 90000));
 CHECK(damaged(&aud, &q, 90000000 + 8 * 90000) && q.bad.count == UB_AI_DAMAGE_KEEP);
}

/* the same damaged AU found again (a re-dispatch, a reopen, another reader) is one AU of the plan's history: it never
 * fails the plan however often it comes back */
static void aud_damage_same_au(void) {
 struct ub_aud_plan q;
 reset();
 memset(&q, 0, sizeof q);
 for (int k = 0; k < 20; k++) CHECK(!damaged(&aud, &q, 60 * AU_DUR));
 CHECK(q.bad.count == 1u && q.bad.time[0] == 60 * AU_DUR);
}

/* nine damaged AUs in one segment (AUs 3, 5, ..., 19; a segment spans several chunks): the first mutes the rest of the
 * segment, and the muted AUs are verified still as each later chunk consumes them, so all nine count and the plan
 * fails */
static void aud_corrupt_burst_one_segment(void) {
 uint32_t h, u0, n, k;
 reset();
 for (k = 0; k < 9u; k++) gen.cor[k] = 3u + 2u * k;
 gen.n_cor = 9;
 load(1, 2);
 bind(0, &plan_m, 0);
 start(2);
 h = open_r(0, 0);
 seg_units(0, 0, &u0, &n);
 read_units(h, u0, n);
 CHECK(plan_m.failed && plan_m.bad.count == 9u);
 for (k = 0; k < 9u; k++) CHECK(gen.cor_seen[k] >= 1u);
}

/* seven damaged AUs in the first 7 s, then nine within 9 s from 70 s: the ninth of the burst fails the plan, nothing
 * before it does (the early ones lie more than a minute before the burst) */
static void rv3_corrupt_ring_newest(void) {
 uint32_t h[3] = { 0, 0, 0 }, k;
 reset();
 for (k = 0; k < 7u; k++) gen.cor[k] = (90000u * k) / AU_DUR + 5u;
 for (k = 0; k < 9u; k++) gen.cor[7u + k] = (90000u * (70u + k)) / AU_DUR + 5u;
 gen.n_cor = 16;
 load(3, 2);
 bind(0, &plan_m, 0);
 start(2);
 for (k = 0; k < 15u; k++) read_seg_at((int64_t)gen.cor[k] * AU_DUR, h);
 CHECK(!plan_m.failed && plan_m.bad.count == 15u);
 read_seg_at((int64_t)gen.cor[15] * AU_DUR, h);
 CHECK(plan_m.failed);
}

/* the limit counts distinct AUs: the same damaged AU read again (a reopen, a re-dispatch) counts once */
static void aud_corrupt_same_au_once(void) {
 uint32_t h, u0, n, k;
 reset();
 gen.n_cor = 1; gen.cor[0] = 5;
 load(1, 2);
 bind(0, &plan_m, 0);
 start(2);
 seg_units(0, 0, &u0, &n);
 for (k = 0; k < 12u; k++) {
  h = open_r(0, 0);
  read_units(h, u0, n);
  CHECK(!ub_aud_close(&aud, h));
 }
 CHECK(gen.cor_seen[0] == 12u && plan_m.bad.count == 1u && !plan_m.failed);
}

/* the LPCM generator: zero samples under the reference header, its length from the header and checked against its
 * size field; every other coding, or a header of another layout, has none */
static void aud_silence_lpcm(void) {
 static const struct { uint8_t h[4]; uint32_t len; } ok[] = {
  { { 0x03, 0xc0, 0x11, 0x40 }, 480 }, { { 0x03, 0xc0, 0x31, 0x40 }, 960 }, { { 0x0b, 0x40, 0x91, 0x40 }, 2880 }, { { 0x16, 0x80, 0xb1, 0xc0 }, 5760 },
  { { 0x07, 0x80, 0x34, 0x40 }, 1920 }, { { 0x43, 0x80, 0x95, 0xc0 }, 17280 } };
 static uint8_t out[20000];
 struct ub_aud_desc d;
 struct ub_aud_sil s;
 uint32_t i, k, len;
 for (i = 0; i < sizeof ok / sizeof *ok; i++) {
  ub_aud_lpcm_desc(ok[i].h, &d);
  memset(out, 0xa5, sizeof out);
  CHECK(!ub_aud_silence_shape(&d, &s) && s.dur == 450 && s.len == ok[i].len && s.repeat);
  CHECK(!ub_aud_silence_au(&d, 7, out, sizeof out, &len) && len == ok[i].len);
  for (k = 0; k < len; k++) if (out[k]) break;
  CHECK(k == len && out[len] == 0xa5);
  CHECK(ub_aud_silence_au(&d, 0, out, len - 1u, &len));                     /* too small: refused */
 }
 ub_aud_lpcm_desc(ub_aud_lpcm_default, &d);
 CHECK(!ub_aud_silence_shape(&d, &s) && s.len == 960);
 d.d[1] = 0xc1;                                                              /* the size field disagrees */
 CHECK(ub_aud_silence_shape(&d, &s));
 ub_aud_lpcm_desc((const uint8_t[4]){ 0x01, 0xe0, 0x11, 0x40 }, &d);         /* missing mono padding slot */
 CHECK(ub_aud_silence_shape(&d, &s));
 ub_aud_lpcm_desc((const uint8_t[4]){ 0x05, 0xa0, 0x31, 0x80 }, &d);         /* 20 bit: not packed */
 CHECK(ub_aud_silence_shape(&d, &s));
 ub_aud_lpcm_desc(ub_aud_lpcm_default, &d);
 d.gen = UB_AUD_GEN_NONE;                                                    /* LPCM bytes bound to no generator: none */
 CHECK(ub_aud_silence_shape(&d, &s) && ub_aud_silence_au(&d, 0, out, sizeof out, &len));
 ub_aud_lpcm_desc(ub_aud_lpcm_default, &d);
 d.coding = 0x81;                                                            /* LPCM reference with the wrong coding */
 CHECK(ub_aud_silence_shape(&d, &s) && ub_aud_silence_au(&d, 0, out, sizeof out, &len));
 d.coding = 0x80; d.len = 5;
 CHECK(ub_aud_silence_shape(&d, &s));
}

/* An unbound reserve's writer call answers LPCM 2.0/48/16 before and after its start, and after a binding made
 * with no start since */
static void aud_unbound_writer_lpcm(void) {
 uint8_t f[3];
 reset();
 load(1, 2);
 CHECK(ub_aud_getter(&aud, 2, 0, f) && f[0] == 0x80 && f[1] == 3 && f[2] == 1);
 start(2);
 CHECK(ub_aud_getter(&aud, 2, 0, f) && f[0] == 0x80 && f[1] == 3 && f[2] == 1);
 start(0);
 bind(0, &plan_m, 0);
 CHECK(ub_aud_getter(&aud, 2, 0, f) && f[0] == 0x80);
 /* a fresh load forgets the answered format */
 load(1, 2);
 bind(0, &plan_m, 0);
 CHECK(ub_aud_getter(&aud, 2, 0, f) && f[0] == MARK_CODING);
}

/* a writer call after a rebind answers the started format (0x133cc0 compares with 0x83: it must see what the start
 * saw); the reader opened then carries that format, without the new plan's data */
static void aud_writer_after_rebind(void) {
 uint8_t f[3];
 uint32_t h;
 reset();
 load(1, 2);
 bind(0, &plan_a, 0);
 start(2);
 start(0);                                               /* another index: r 0 may be rebound */
 bind(0, &plan_m, 0);
 CHECK(ub_aud_getter(&aud, 2, 0, f) && f[0] == 0x81 && f[1] == 6);
 aud.opened_gen[0] = aud.bgen[0];                        /* a continuation open of the new binding */
 h = open_r(0, 0);
 CHECK(aud.rd[h - UB_AUD_HANDLE_BASE].serve && !aud.rd[h - UB_AUD_HANDLE_BASE].data &&
       aud.rd[h - UB_AUD_HANDLE_BASE].fmt.coding == 0x81);
}

/* Helper's copy goes to libsdl's export directly (stock's wrapper 0x142f94 would log every busy rc): mode 2, the
 * segment address (seq, unit), offset 0, the size, and libsdl's rc and count unchanged */
static void st_copy_direct(void) {
 static const uint8_t src[384];
 uint64_t done = 7;
 memset(&sdl, 0, sizeof sdl);
 CHECK(!st_copy(src, 0x11u, 5u, 4097u, 384u, &done) && done == 384u && sdl.n == 1);
 CHECK(sdl.src == src && sdl.avbuf == 0x11u && sdl.seq == 5u && sdl.unit == 4097u && sdl.off == 0 && sdl.size == 384u && sdl.mode == 2u);
 CHECK(st_copy(src, 0x11u, 5u, 4099u, 192u, &done) == UB_AUD_SDL_BUSY && sdl.n == 2);
}
/* The selection gate: apl_bdv's PCE binding of a verified build (1.82 0x89e594, 1.85 0x89e684) selects External
 * Audio; no binding or any other value selects nothing (a build added later for subtitles alone stays stock). */
static void selection_by_binding(void) {
 volatile uint32_t *hold = ub_precision_pce_state;
 static const struct { uintptr_t binding; int selected; } rows[] = {{0x89e594u,1},{0x89e684u,1},{0,0},{0x89e598u,0}};
 for (unsigned i=0; i<sizeof rows/sizeof rows[0]; i++) {
  ub_precision_pce_state = (volatile uint32_t *)rows[i].binding;
  CHECK(ub_bdv_audio_selected() == rows[i].selected);
 }
 ub_precision_pce_state = hold;
}
/* Before the precision worker and then from that worker, on each supported build. */
static void audio_disabled(void) {
 volatile uint32_t *hold=ub_precision_pce_state;
 char path[]="/mnt/odd/BDMV/PLAYLIST/00415.mpls";
 ub_original_aud_ifo_open=o_ifo_open;
 ub_audio_off=1;
 for (int i=0;i<2;i++) {
  ub_precision_pce_state=(volatile uint32_t *)(uintptr_t)(i ? 0x89e684u : 0x89e594u);
  CHECK(!ub_bdv_audio_selected());
  CHECK(!ub_hook_aud_ifo_open(ifo_reader,path,1) && *(int *)(ifo_reader+IFO_FD)==777);
  CHECK(!boot_calls && !hold_steps && !last_log[0]);
  CHECK(!ub_bdv_audio_start() && aud.host.running==AH_NEW && aud.ctl_fd==-1 && !aud.ready && !aud.io);
 }
 ub_audio_off=0;
 ub_precision_pce_state=hold;
}
#include "tests/hosts/bdv/audio_host_test.h"

/* What is left of the stick goes into the newest track's index first, then into the older one's. */
static void scan_yields(void) {
 struct ub_aud_plan *old = long_track(4000), *p = NULL;
 if (!old) return;
 struct ub_aud_raw *r = old->ctx;
 for (int i = 0; i < 100 && r->index->known < 600; i++) scan_turn(&aud);
 CHECK(!admit("Long.dts",old->size,&p) && p && r->index->known >= 600 && !old->end);
 if (!p) return;
 struct raw_index *x = r->index, *y = ((struct ub_aud_raw *)p->ctx)->index;
 uint64_t was = x->scan.at;
 while (!y->stop) CHECK(scan_turn(&aud) && x->scan.at == was);
 CHECK(scan_turn(&aud) && x->scan.at > was);
 put_plan(p); put_plan(old);
}
/* ---- the outputs: what the player states decides whether a Dolby track plays as it is ---------------------------- */
static struct ub_aud_sink sink_seen;
static const char *sink_why;
/* Asks as a first admission does, then the answer for coding at BD rate code fs. */
static int takes(unsigned coding, unsigned fs) {
 sink_seen = (struct ub_aud_sink){0};
 ub_aud_sink_ask(&sink_seen);
 int rc = ub_aud_sink_takes(&sink_seen,&fake,coding,fs,&sink_why);
 CHECK(!out.bad && !out.open && !out.session);   /* every handle and session closed */
 return rc;
}
static void outputs(void) { out = (struct outputs)OUTPUTS_ALL; }
static void sink_original(void) {
 outputs();
 CHECK(takes(0x83,1) == 1 && takes(0x83,4) == 1 && takes(0x84,1) == 1 && !strcmp(sink_why,"sink table"));
}
/* The recorded TV: word 0001a103 (AC-3, DTS, DD+, DTS-HD, no TrueHD). */
static void sink_pcm(void) {
 outputs(); out.table[0] = 0x0001a103u; out.table[0x4d] = 0;
 CHECK(!takes(0x83,1) && !takes(0x83,4) && takes(0x84,1) == 1);
 out.table[0x4d] = 0x14;
 CHECK(!takes(0x83,1));                          /* the format bit alone refuses */
 out.table[0] &= ~(1u<<15);
 CHECK(!takes(0x84,1));
 out.table[0] |= 1u<<15; out.table[0x39] = 0x10;
 CHECK(!takes(0x84,1));                          /* DD+ without 48 kHz */
}
static void sink_rate96(void) {
 outputs(); out.table[0x4d] = 4;
 CHECK(takes(0x83,1) == 1 && !takes(0x83,4));
 out.table[0x4d] = 0x10;
 CHECK(!takes(0x83,1) && takes(0x83,4) == 1);
}
static void sink_none(void) {
 static const uint32_t none[] = {0x8809,0x8805};
 for (int i = 0; i < 2; i++) {
  outputs(); out.info = none[i];
  CHECK(!takes(0x83,1) && !takes(0x84,1) && !strcmp(sink_why,"no sink"));
 }
}
/* Each step of the query fails in turn: no fact, so the original stays. */
static void sink_silent_rpc(void) {
 for (int i = 0; i < 4; i++) {
  outputs();
  *(i == 0 ? &out.start : i == 1 ? &out.limit : i == 2 ? &out.tx : &out.info) = 0x8fff0001u;
  CHECK(takes(0x83,1) == 1 && !strcmp(sink_why,"no answer"));
 }
}
/* The TV leaves for a second at a frame rate change (0x8809, then 0x8805): its last answer counts until a new one. */
static void sink_resync(void) {
 static const uint32_t gone[] = {0x8809,0x8805,0x8fff0001u};
 for (int tv = 0; tv < 2; tv++) {
  outputs(); if (tv) out.table[0] = 0x0001a103u;
  CHECK(takes(0x83,1) == !tv);
  for (int i = 0; i < 3; i++) {
   out.info = gone[i];
   ub_aud_sink_ask(&sink_seen);
   CHECK(ub_aud_sink_takes(&sink_seen,&fake,0x83,1,&sink_why) == !tv && sink_seen.state == UB_SINK_VALID);
  }
  out.info = 0; out.table[0] ^= 1u<<17;                                    /* other equipment */
  ub_aud_sink_ask(&sink_seen);
  CHECK(ub_aud_sink_takes(&sink_seen,&fake,0x83,1,&sink_why) == tv);
 }
}
static void dolby_pcm(void) {
 outputs(); out.table[0] = 0; out.eep.dolby = 1;
 CHECK(takes(0x83,1) == 1 && takes(0x84,1) == 1 && !strcmp(sink_why,"Setup decodes Dolby"));
 out.eep.off = 1;
 CHECK(takes(0x83,1) == 1);
}
static void sink_settings(void) {
 outputs(); out.eep.off = 1;
 CHECK(!takes(0x83,1) && !takes(0x84,1) && !strcmp(sink_why,"HDMI audio off"));
 out.eep.multi = 1;
 CHECK(takes(0x83,1) == 1 && !strcmp(sink_why,"analogue multi channel"));
 outputs(); out.table[0] = 0; out.mixes = 1;
 CHECK(takes(0x83,1) == 1 && !strcmp(sink_why,"stock mixes"));
 outputs(); out.table[0] = 0; out.eep.fail = 1;
 CHECK(takes(0x83,1) == 1 && !strcmp(sink_why,"setting unread"));
}
/* How a child's PCM should leave: our own stereo (1) and a TV's level for Dolby (2), or as built (0). */
static void sink_form(void) {
 static const struct { uint32_t word; uint16_t sub; uint8_t dolby, off, multi, fail, both, unread, want; } v[] = {
  {.word=0x0001a103,.want=3}, {.word=0x0002a13f}, {.word=0x0003a103,.want=1},   /* the recorded TV, the receiver, a TV with TrueHD */
  {.word=0x0001a183}, {.word=0x0001a003}, {.word=0x0001a103,.dolby=1}, {.word=0x0001a103,.off=1}, {.word=0x0001a103,.multi=1},
  {.word=0x0001a103,.fail=1}, {.word=0x0001a103,.both=1}, {.word=0x0001a103,.both=1,.sub=1}, {.word=0x0001a103,.both=1,.sub=0x100,.want=3},
  {.word=0x0001a103,.unread=1}};
 for (unsigned i = 0; i < sizeof v/sizeof *v; i++) {
  outputs(); out.table[0] = v[i].word; out.both = v[i].both; out.unread = v[i].unread; out.eep.sub = v[i].sub;
  out.eep.dolby = v[i].dolby; out.eep.off = v[i].off; out.eep.multi = v[i].multi; out.eep.fail = v[i].fail;
  sink_seen = (struct ub_aud_sink){0}; CHECK(!ub_aud_sink_form(&sink_seen));
  ub_aud_sink_ask(&sink_seen);
  if (ub_aud_sink_form(&sink_seen) != v[i].want) { printf("sink_form row %u: %u\n",i,ub_aud_sink_form(&sink_seen)); CHECK(0); }
 }
 /* the second cable belongs to the table: without a new answer for either, what was known stays */
 outputs(); out.table[0] = 0x0001a103u; out.both = 1; ub_aud_sink_ask(&sink_seen);
 out.both = 0; out.unread = 1; ub_aud_sink_ask(&sink_seen); CHECK(sink_seen.ports == 2);
 out.unread = 0; out.info = 0x8809; ub_aud_sink_ask(&sink_seen); CHECK(sink_seen.ports == 2 && !out.bad);
 out.info = 0; ub_aud_sink_ask(&sink_seen); CHECK(sink_seen.ports == 1 && ub_aud_sink_form(&sink_seen) == 3);
}
static int unmixed_answer;
static int f_unmixed(void) { return unmixed_answer; }
static void stock_mixes(void) {
 CHECK(!st_mixes());                              /* until the hook is in, nothing mixes for us */
 ub_original_aud_unmixed = f_unmixed;
 unmixed_answer = 1; CHECK(!st_mixes());
 unmixed_answer = 0; CHECK(st_mixes());
 ub_original_aud_unmixed = NULL;
}
/* The worker asks once as soon as it runs, with nothing playing: a film's start can hide the TV for a second. */
static void sink_first_pass(void) {
 reset(); stick_begin(); stick_end();
 int before = out.asked;
 for (int i = 0; i < 5; i++) ub_aud_io_pass(&aud);
 CHECK(out.asked == before+1 && aud.io->sink.state == UB_SINK_VALID && !out.bad);
}
/* ---- the outputs change during the film: the worker asks again and says when the other form of the track is due --- */
enum { TV_WORD = 0x0001a103 };                   /* the recorded TV: no TrueHD */
static int event_calls;
static uint32_t f_hdmi_event(void *app) { event_calls++; return app ? 0 : 0x80080008u; }
static struct ub_aud_plan *again_p;
/* A playing 48 kHz TrueHD plan of a container, decided for these outputs: autopcm UB_AI_AUTO_*, 0 the original. */
static void again_begin(uint32_t word, int mixes, unsigned autopcm) {
 reset(); stick_begin(); stick_end();
 out.table[0] = word; out.mixes = mixes;
 ub_original_hdmi_event = f_hdmi_event;
 while (ub_aud_io_pass(&aud)) {}
 struct ub_aud_raw *r = aud.io->raw;
 again_p = aud.io->plan;
 r->used = r->published = r->asked = 1; r->coding = 0x83; r->fs = 1; r->autopcm = (uint8_t)autopcm; r->mixed = (uint8_t)mixes;
 r->hold_len = 5; memcpy(r->hold_path, "a.mka", 5);
 again_p->ref = 1; again_p->decoded = autopcm != 0;
 ctl_drain();
}
static void again_end(void) {
 CHECK(!out.bad && !out.open && !out.session);
 aud.io->raw[0].published = aud.io->raw[0].used = 0; again_p->ref = 0;
}
/* n events, as stock's thread reads them, then the worker until it has nothing to do: how often it asked. */
static int hdmi(int n) {
 int before = out.asked;
 for (int i = 0; i < n; i++) { ub_hook_hdmi_event(&aud); while (ub_aud_io_pass(&aud)) {} }
 return out.asked - before;
}
static void again_same_sink(void) {
 for (int pcm = 0; pcm < 2; pcm++) {
  again_begin(pcm ? TV_WORD : 1u<<17, 0, pcm ? UB_AI_AUTO_PCM : 0);
  CHECK(!hdmi(0) && hdmi(3) == 3 && !again_p->again && !ctl_woken());
  int calls = event_calls;
  CHECK(ub_hook_hdmi_event(NULL) == 0x80080008u && event_calls == calls+1);   /* a failed read is no event */
  while (ub_aud_io_pass(&aud)) {}
  CHECK(aud.hdmi_events == 3 && out.asked == 4);
  struct pollfd wake = {aud.w.wake_fd,POLLIN,0};
  CHECK(!poll(&wake,1,0) && !ub_hook_hdmi_event(&aud) && poll(&wake,1,0) == 1);  /* the worker sleeps until it is woken */
  again_end();
 }
}
/* A cable out, or a TV that re-synchronises, is no other sink. */
static void again_unplugged(void) {
 static const uint32_t gone[] = {0x8809,0x8805,0x8fff0001u};
 for (int i = 0; i < 3; i++) for (int pcm = 0; pcm < 2; pcm++) {
  again_begin(pcm ? TV_WORD : 1u<<17, 0, pcm ? UB_AI_AUTO_PCM : 0);
  out.info = gone[i];
  CHECK(hdmi(1) == 1 && !again_p->again);
  out.info = 0;
  CHECK(hdmi(1) == 1 && !again_p->again && !ctl_woken());
  again_end();
 }
}
static void again_upgrade(void) {
 again_begin(TV_WORD, 0, UB_AI_AUTO_PCM);
 out.table[0] = 1u<<17;
 CHECK(hdmi(1) == 1 && again_p->again && ctl_woken());
 again_end();
}
static void again_downgrade(void) {
 again_begin(1u<<17, 0, 0);
 out.table[0] = TV_WORD;
 CHECK(hdmi(1) == 1 && again_p->again && ctl_woken());
 again_end();
}
static void again_reverts(void) {
 again_begin(TV_WORD, 0, UB_AI_AUTO_PCM);
 out.table[0] = 1u<<17; hdmi(1); CHECK(again_p->again);
 ctl_drain();
 out.table[0] = TV_WORD; hdmi(1); CHECK(!again_p->again && ctl_woken());
 again_end();
}
/* The sink changes while it is asked: the answer is the old one, so the event asks once more. */
static void again_event_in_question(void) {
 again_begin(TV_WORD, 0, UB_AI_AUTO_PCM);
 out.during = 1;
 CHECK(hdmi(1) == 1 && !hdmi(0) && again_p->again == 0);
 while (ub_aud_io_pass(&aud)) {}                   /* the event's own wake */
 CHECK(out.asked == 3 && again_p->again);
 again_end();
}
/* Secondary audio goes on or off: stock then decodes the original itself, or no longer does. Nobody asks the sink. */
static void again_mixing(void) {
 again_begin(TV_WORD, 0, UB_AI_AUTO_PCM);
 out.mixes = 1; CHECK(!hdmi(0)); while (ub_aud_io_pass(&aud)) {}
 CHECK(again_p->again && ctl_woken());
 out.mixes = 0; while (ub_aud_io_pass(&aud)) {}
 CHECK(!again_p->again && out.asked == 1);
 again_end();
}
/* Fast play turns mixing off for its time: nothing changes, also when the sink reports then. */
static void again_mixing_trick(void) {
 again_begin(TV_WORD, 1, 0);
 out.mixes = 0; out.off_speed = 1;
 CHECK(hdmi(1) == 1 && !again_p->again);
 out.mixes = 1; out.off_speed = 0; while (ub_aud_io_pass(&aud)) {}
 CHECK(!again_p->again && !ctl_woken());
 out.mixes = 0; while (ub_aud_io_pass(&aud)) {}
 CHECK(again_p->again);                            /* the feature is off, and this TV takes no TrueHD */
 again_end();
 static uint32_t fast13, trick, mode;
 ub_aud_bind_current_mode=&mode;
 ub_aud_bind_fast13 = &fast13; ub_aud_bind_trick = &trick; CHECK(!st_off_speed());
 for (mode=1;mode<=7;mode++) CHECK(st_off_speed());
 mode=0; CHECK(!st_off_speed());
 fast13 = 1; CHECK(st_off_speed()); fast13 = 0; trick = 1; CHECK(st_off_speed());
 ub_aud_bind_current_mode = ub_aud_bind_fast13 = ub_aud_bind_trick = NULL;
}
/* A plan that is still prepared, or muted for a newer pick, is judged later, by the same event. */
static void again_candidate(void) {
 for (int muted = 0; muted < 2; muted++) {
  again_begin(TV_WORD, 0, UB_AI_AUTO_PCM);
  if (muted) again_p->muted = 1; else aud.io->raw[0].published = 0;
  out.table[0] = 1u<<17;
  CHECK(hdmi(1) == 1 && !again_p->again);
  again_p->muted = 0; aud.io->raw[0].published = 1;
  CHECK(!hdmi(0)); while (ub_aud_io_pass(&aud)) {}
  CHECK(again_p->again && out.asked == 2);
  again_end();
 }
}
/* PCM the viewer chose, a format every output takes, and PCM this file needs: no output decided them. */
static void again_not_pcm(void) {
 for (int file = 0; file < 2; file++) {
  again_begin(TV_WORD, 0, file ? UB_AI_AUTO_PCM|UB_AI_AUTO_FILE : 0);
  if (!file) aud.io->raw[0].asked = 0;
  out.table[0] = 1u<<17;
  CHECK(hdmi(1) == 1 && !again_p->again && !ctl_woken());
  again_end();
 }
}
/* A child's PCM is judged by what the outputs change in it, whoever chose PCM: the TV's stereo and level end at a
 * receiver, once, and music in stereo or an original in its coded form is never cut for them. */
static void again_form(void) {
 static const struct { uint32_t to; uint8_t asked, autopcm, acts, coded, again; } v[] = {
  {0x0002a13f,0,0,1,0,1}, {0x0002a13f,1,UB_AI_AUTO_PCM|UB_AI_AUTO_FILE,1,0,1},   /* chosen PCM, a sync file */
  {0x0002a13f,0,0,0,0,0}, {0x0002a13f,0,0,1,1,0},                                 /* stereo, coded */
  {0x0003a103,0,0,1,0,0}, {0x0003a103,0,0,2,0,1}, {0x0001a13f,1,UB_AI_AUTO_PCM,1,0,1}};   /* only the level: DTS 5.1, Dolby stereo; no TrueHD there either */
 for (unsigned i = 0; i < sizeof v/sizeof *v; i++) {
  again_begin(TV_WORD, 0, v[i].autopcm);
  struct ub_aud_raw *r = aud.io->raw;
  again_p->decoded = 1; again_p->coded = v[i].coded; r->asked = v[i].asked; r->form = 3; r->acts = v[i].acts;
  hdmi(1); CHECK(!again_p->again);
  out.table[0] = v[i].to; hdmi(1);
  if (again_p->again != v[i].again) { printf("again_form row %u\n",i); CHECK(0); }
  r->form = (uint8_t)ub_aud_sink_form(&aud.io->sink);   /* started again for these outputs */
  hdmi(1); CHECK(!again_p->again);
  again_end();
 }
}
int main(int argc, char **argv) {
 int threads_only = argc > 1 && !strcmp(argv[1], "--threads");
 host_trace = argc > 1 ? argv[1] : NULL;
 if (!threads_only) UB_CASE(0, audio_disabled);
 UB_CASE(0, host_lifecycle);
 UB_CASE(0, sink_original);
 UB_CASE(0, sink_pcm);
 UB_CASE(0, sink_rate96);
 UB_CASE(0, sink_none);
 UB_CASE(0, sink_silent_rpc);
 UB_CASE(0, sink_resync);
 UB_CASE(0, dolby_pcm);
 UB_CASE(0, sink_settings); UB_CASE(0,sink_form);
 UB_CASE(0, stock_mixes);
 UB_CASE(0, sink_first_pass);
 UB_CASE(0, again_same_sink);
 UB_CASE(0, again_unplugged);
 UB_CASE(0, again_upgrade);
 UB_CASE(0, again_downgrade);
 UB_CASE(0, again_reverts);
 UB_CASE(0, again_event_in_question);
 UB_CASE(0, again_mixing);
 UB_CASE(0, again_mixing_trick);
 UB_CASE(0, again_candidate);
 UB_CASE(0, again_not_pcm); UB_CASE(0,again_form);
 UB_CASE(0, again_jump);
 UB_CASE(0, silent_replace);
 UB_CASE(0, silent_loss);
 UB_CASE(0, scan_newer);
 UB_CASE(0, scan_disc_jump);
 UB_CASE(0, scan_child_index);
 UB_CASE(0, scan_audio_settled);
 UB_CASE(0, scan_audio_in_select);
 UB_CASE(0, scan_stock_leaves);
 UB_CASE(0, keep_sounds);
 UB_CASE(0, keep_fails);
 UB_CASE(0, keep_audio);
 UB_CASE(0, keep_audio_early);
 UB_CASE(0, keep_off);
 UB_CASE(0, keep_newer);
 UB_CASE(0, keep_refused);
 UB_CASE(0, keep_cancel);
 UB_CASE(0, keep_stick);
 UB_CASE(0, film_paused);
 UB_CASE(0, keep_late); UB_CASE(0, keep_disc_start); UB_CASE(0, stall_restart); UB_CASE(0, stall_never_sounded); UB_CASE(0, stall_no_engage); UB_CASE(0, stall_other_pick); UB_CASE(0, stall_lost_stick); UB_CASE(0, keep_lost_message); UB_CASE(0, stall_replay); UB_CASE(0, feed_start3); UB_CASE(0, feed_one_gap); UB_CASE(0, feed_no_gap); UB_CASE(0, feed_left); UB_CASE(0, feed_reader); UB_CASE(0, feed_least); UB_CASE(0, keep_disc_wait);
 UB_CASE(0, keep_refused_yellow);
 UB_CASE(0, keep_silent);
 if (!threads_only) {
  UB_CASE(0, st_copy_direct);
  UB_CASE(0, selection_by_binding);
  UB_CASE(0, host_run_a);
  UB_CASE(0, host_idle_log);
  UB_CASE(0, host_restore_owner); UB_CASE(0, host_run_ends);
  UB_CASE(0, host_stall);
  UB_CASE(0, host_trick);
  UB_CASE(0, host_jump_report);
  UB_CASE(0, host_latest);
  UB_CASE(0, host_fence);
  UB_CASE(0, banks);
  UB_CASE(0, resolver);
  UB_CASE(0, crossed_cut);
  UB_CASE(0, off_at_cut);
  UB_CASE(0, long_tail);
  UB_CASE(0, silent_tail_end);
  UB_CASE(0, host_dispatch);
  UB_CASE(0, busy_off_gate);
  UB_CASE(0, host_inner_guards);
  UB_CASE(0, host_bind);
  UB_CASE(0, moving_bind);
  UB_CASE(0, late_failure);
  UB_CASE(0, end_refresh);
  UB_CASE(0, xg_return);
  UB_CASE(0, ec3_return);
  UB_CASE(0, ec3_filter);
  UB_CASE(0, thd_filter);
  UB_CASE(0, dts_return);
  UB_CASE(0, scan_yields);
 UB_CASE(0, large_exfat);
  UB_CASE(0, peak_carry);
  UB_CASE(0, disc_peak);
  UB_CASE(0, anchor_replay);
  UB_CASE(0, ahead_catchup);
  UB_CASE(0, map_charge); UB_CASE(0, look_once); UB_CASE(0, slow_stick);
 UB_CASE(0, reserve_order); UB_CASE(0, reserve_chase); UB_CASE(0, reserve_same_place); UB_CASE(0, reserve_late);
 UB_CASE(0, reserve_rests); UB_CASE(0, reserve_end); UB_CASE(0, reserve_two); UB_CASE(0, worker_cost);
  UB_CASE(0, thd_51_lead);
  UB_CASE(0, thd_seek);
  UB_CASE(0, thd_frontier);
  UB_CASE(0, thd_retry);
  UB_CASE(0, thd_damage);
  UB_CASE(0, thd_phase);
  UB_CASE(0, thd_eof);
  UB_CASE(0, thd_window);
  UB_CASE(0, thd_fifo);
  UB_CASE(0, thd_climb);
  UB_CASE(0, ec3_variable);
  UB_CASE(0, pair_variable);
  UB_CASE(0, xg_reader);
  UB_CASE(0, xg_cancel);
  UB_CASE(0, ec3_reader);
  UB_CASE(0, ec3_71_reader);
  UB_CASE(0, mono_pcm_reader);
  UB_CASE(0, ma_short_core);
  UB_CASE(0, hra_reader);
  UB_CASE(0, dts_reader);
  UB_CASE(0, tail_end);
  UB_CASE(0, start_chain);
  UB_CASE(0, dts_filter);
  UB_CASE(0, commentary_route);
  UB_CASE(0, ac3_paused_off);
  UB_CASE(0, ac3_read_error);
  UB_CASE(0, wav_paused_off);
  UB_CASE(0, wav_source_lost);
  UB_CASE(0, wav_rebind_status);
  UB_CASE(0, audio_departure);
  UB_CASE(0, program_departure);
  UB_CASE(0, helper_return);
  UB_CASE(0, mute_change);
  UB_CASE(0, ended_change_not_pending);
  UB_CASE(0, off_in_flight_keeps_pick);
  UB_CASE(0, second_change_before_start);
  UB_CASE(0, mute_ends_with_restore);
  UB_CASE(0, media_gone_before_offer);
  UB_CASE(0, mute_scope_retire);
  UB_CASE(0, off_during_pending);
  UB_CASE(0, audio_departure_during_mute);
  UB_CASE(0, mute_superseded_pick);
  UB_CASE(0, mute_deadline);
  UB_CASE(0, mute_second_change);
  UB_CASE(0, mute_selection_off);
  UB_CASE(0, viewer_exit);
  UB_CASE(0, helper_scope);
  UB_CASE(0, wav_read_error);
  UB_CASE(0, wav_bad_size);
  UB_CASE(0, wav_bad_digest);
  UB_CASE(0, host_backstop); UB_CASE(0, feed_follows); UB_CASE(0, feed_items); UB_CASE(0, feed_quiet); UB_CASE(0, feed_refused); UB_CASE(0, stall_audio_key); UB_CASE(0, change_limits); UB_CASE(0, change_own_time); UB_CASE(0, change_others); UB_CASE(0, change_refused);
  UB_CASE(0, host_copy);
  UB_CASE(0, stale_audio_report);
  UB_CASE(0, host_scope);
  UB_CASE(0, aud_name_block);
  UB_CASE(0, h1_names_fragmented);
  UB_CASE(0, h1_names_reload_same_process);
  UB_CASE(0, aud_index_base);
  UB_CASE(0, aud_h12_passthrough);
  UB_CASE(0, aud_getter_answers_announced);
  UB_CASE(0, aud_h12_writer_call);
  UB_CASE(0, aud_starting_slot_clears);
  UB_CASE(0, aud_h5_gen_check);
  UB_CASE(0, aud_rebind_refused_while_starting);
  UB_CASE(0, aud_start_retry_refreshes);
  UB_CASE(0, aud_return_clears_nothing);
  UB_CASE(0, aud_no_rebind_pending_target);
  UB_CASE(0, aud_retiring_pinned);
  UB_CASE(0, aud_rebind_refused_reader_open);
 UB_CASE(0, aud_fresh_load_marks_invalid);
  UB_CASE(0, aud_settle_on_start);
  UB_CASE(0, aud_settle_deadline);
  UB_CASE(0, aud_select_near_out);
  UB_CASE(0, aud_select_final_out);
  UB_CASE(0, aud_off_needs_disc_start);
  UB_CASE(0, aud_prune_not_close);
  UB_CASE(0, aud_fresh_load_disarms_off);
  UB_CASE(0, aud_boundary_not_attempt);
  UB_CASE(0, aud_attempt_drop);
  UB_CASE(0, aud_attempt_replaced_load);
  UB_CASE(0, aud_off_start_before_return);
  UB_CASE(0, aud_off_stock_sequence);
  UB_CASE(0, aud_off_stop_wakes);
  UB_CASE(0, aud_off_cancel_not_stop);
  UB_CASE(0, aud_off_other_disc_idx);
  UB_CASE(0, aud_off_inflight_blocks);
  UB_CASE(0, aud_off_exit_wakes);
  UB_CASE(0, aud_off_order_restart);
  UB_CASE(0, aud_off_already_stopped);
  UB_CASE(0, aud_off_quiet_not_stopped);
  UB_CASE(0, aud_off_rolling_cap);
  UB_CASE(0, aud_off_void_on_start);
  UB_CASE(0, aud_repick_on_start);
  UB_CASE(0, aud_pick_stale_start);
  UB_CASE(0, aud_alternate_three);
  UB_CASE(0, aud_free_reserve_none);
  UB_CASE(0, aud_deadline_not_reopened);
  UB_CASE(0, aud_deadline_after_deferral);
  UB_CASE(0, aud_deadline_unknown_no_deferral);
  UB_CASE(0, aud_pick_start_needs_serving);
  UB_CASE(0, aud_h5_continuation);
  UB_CASE(0, aud_h8_keeps_slot);
  UB_CASE(0, aud_reader_pool_5);
  UB_CASE(0, aud_ss_mode_refused);
  UB_CASE(0, aud_unbound_pmt_lpcm);
  UB_CASE(0, aud_unbound_writer_lpcm);
  UB_CASE(0, aud_writer_after_rebind);
  UB_CASE(0, aud_stale_reader_answered_fmt);
  UB_CASE(0, aud_fill_delay_edges);
  UB_CASE(0, aud_fill_ref_start_delay);
  UB_CASE(0, aud_fill_ref_left_neighbour);
  UB_CASE(0, aud_fill_desc_only_validated);
  UB_CASE(0, aud_fill_desc_uncommitted);
  UB_CASE(0, aud_fill_sparse_mka);
  UB_CASE(0, aud_fill_frontier_later);
  UB_CASE(0, aud_fill_failed_plan_segment);
  UB_CASE(0, aud_fill_truehd_cold_entry);
  UB_CASE(0, aud_fill_grid_no_overlap);
  UB_CASE(0, aud_silence_lpcm);
  UB_CASE(0, aud_plan_is_layout);
  UB_CASE(0, aud_plan_desc_bound);
  UB_CASE(0, aud_fill_split_stream);
  UB_CASE(0, ac3_reader);
  UB_CASE(0, cue_feed);
  UB_CASE(0, aud_corrupt_replan);
  UB_CASE(0, aud_corrupt_chunks);
  UB_CASE(0, aud_corrupt_truehd_until_major);
  UB_CASE(0, aud_corrupt_burst_fails_plan);
  UB_CASE(0, aud_corrupt_same_au_once);
  UB_CASE(0, aud_corrupt_file_time_order);
  UB_CASE(0, aud_damage_same_au);
  UB_CASE(0, aud_corrupt_burst_one_segment);
  UB_CASE(0, rv3_corrupt_ring_newest);
  UB_CASE(0, aud_copy_busy_bound);
  UB_CASE(0, aud_copy_busy_pause);
  UB_CASE(0, aud_copy_busy_backjump);
  UB_CASE(0, aud_copy_busy_fwdjump);
  UB_CASE(0, aud_copy_busy_ff2);
  UB_CASE(0, aud_copy_busy_ff3);
  UB_CASE(0, aud_copy_busy_ff16);
  UB_CASE(0, aud_copy_busy_burst);
  UB_CASE(0, aud_copy_busy_not_pce6);
  UB_CASE(0, aud_copy_busy_no_clock);
  UB_CASE(0, aud_select_through_gate);
  UB_CASE(0, aud_select_busy_pick);
  UB_CASE(0, aud_select_retry_off);
  UB_CASE(0, aud_settle_deferred_b25);
  UB_CASE(0, aud_settle_defer_pause);
  UB_CASE(0, aud_settle_refused_needs_idle);
  UB_CASE(0, aud_settle_sref_raced);
  UB_CASE(0, aud_snap_decision_only);
  UB_CASE(0, aud_rebind_not_idle);
  UB_CASE(0, aud_wedged_transient);
  UB_CASE(0, aud_wedged_latch_clears);
  UB_CASE(0, aud_wedged_off_receipt);
  UB_CASE(0, aud_select_gated);
  UB_CASE(0, rv_off_select_after_reload);
  UB_CASE(0, rv_restore_no_back);
  UB_CASE(0, aud_select_reload_in_gate);
  UB_CASE(0, aud_settle_defer_jumps);
  UB_CASE(0, aud_wedged_stale_run);
  UB_CASE(0, aud_h6_data);
  UB_CASE(0, whole_split); UB_CASE(0, prefix_cc); UB_CASE(0, abort_retry);
  UB_CASE(0, null_fallback); UB_CASE(0, partial_retry); UB_CASE(0, carry_scope);
  UB_CASE(0, qualified_cuts);
  UB_CASE(0, stage_dropped); UB_CASE(0, resume_unpadded);
  UB_CASE(0, carry_runtime_bound); UB_CASE(0, hint_range);
  UB_CASE(0, carry_reload); UB_CASE(0, carry_no_room); UB_CASE(0, carry_cross_ep); UB_CASE(0, live_fill_no_room);
  UB_CASE(0, aud_h6_cancel_wait);
  UB_CASE(0, aud_h6_avbuf_freed);
  UB_CASE(0, aud_h6_deadline_nulls);
  UB_CASE(0, aud_h6_read_error);
  UB_CASE(0, aud_copy_fail);
  UB_CASE(0, committed_prefix);
  UB_CASE(0, aud_f1_four_records);
  UB_CASE(0, aud_f1_multi_segment);
  UB_CASE(0, aud_f1_offgrid_unit);
  UB_CASE(0, aud_f1_past_end);
  UB_CASE(0, aud_f1_cancel_between_chunks);
  UB_CASE(0, aud_f1_load_dead_between_chunks);
  UB_CASE(0, aud_f1_deadline_chunk);
  UB_CASE(0, aud_copy_retry);
  UB_CASE(0, aud_backoff_cancel);
  UB_CASE(0, aud_copy_retry_stop);
  UB_CASE(0, aud_h6_param_error);
  UB_CASE(0, aud_h8_close_pending);
  UB_CASE(0, aud_close_parks_until_cancel);
  UB_CASE(0, aud_load_dead_nulls);
  UB_CASE(0, aud_h9_by_clip);
  UB_CASE(0, aud_hook_start_ra);
  UB_CASE(0, aud_hooks_path);
 UB_CASE(0, aud_alloc_same_id_reused);
  UB_CASE(0, aud_hook_getter);
  UB_CASE(0, wtr_seek);
  UB_CASE(0, wtr_inert);
  UB_CASE(0, wtr_commit);
  UB_CASE(0, parts_log);
  UB_CASE(0, counts);
  UB_CASE(0, h1_compose_and_clpi);
  UB_CASE(0, no_hold_without_selection);
  UB_CASE(0, first_open_waits_for_inject);
  UB_CASE(0, first_open_bound);
  UB_CASE(0, hold_budget_per_session);
  UB_CASE(0, hold_ends_when_stopped);
  UB_CASE(0, hold_ends_when_start_fails);
  UB_CASE(0, budget_spans_early_open);
  UB_CASE(0, not_served_once);
 UB_CASE(0, h1_loads_full_reason);
 UB_CASE(0, loads_recycled);
 UB_CASE(0, h1_disc_not_known_reason);
 UB_CASE(0, h1s_size_pairing);
  UB_CASE(0, aud_io_admit_read);
  UB_CASE(0, aud_io_no_generator);
  UB_CASE(0, aud_io_qual_gate);
  UB_CASE(0, aud_io_lpcm_read);
  UB_CASE(0, aud_io_refusals);
  UB_CASE(0, aud_io_read_checks);
  UB_CASE(0, aud_io_supersede_reclaim);
  UB_CASE(0, prot_holds);
  UB_CASE(0, prot_report_step);
  UB_CASE(0, prot_bound_lifetime);
  UB_CASE(0, aud_io_disc_names);
  UB_CASE(0, aud_io_disc_id);
 }
 if (!threads_only) {
  UB_CASE("apts", apts_lifecycle);
  UB_CASE("apts", apts_ids);
  UB_CASE("apts", apts_reopen);
  UB_CASE("apts", apts_overlap);
  UB_CASE("apts", apts_torn);
  UB_CASE("apts", apts_clock);
  UB_CASE("apts", apts_publish);
  UB_CASE("apts", apts_epoch);
 }
 UB_CASE("apts", apts_drain);
 UB_CASE("apts", apts_reader_order);
 UB_CASE("apts", apts_concurrent);
 UB_CASE(0, host_turnover);
 UB_CASE(0, aud_lock_order);
 UB_CASE(0, aud_io_threads);
 CHECK(!order_bad);
 if (troot[0]) { char cmd[96]; snprintf(cmd, sizeof cmd, "rm -rf %s", troot); if (system(cmd)) {} }
 img_free(&im);
 if (ub_case_finish()) return 1;
 if (failures) { printf("audio_test FAILED: %d checks\n", failures); return 1; }
 printf("audio_test passed%s\n", threads_only ? " (threads)" : "");
 return 0;
}
