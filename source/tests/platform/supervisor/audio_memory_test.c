/* External audio memory through the real store (platform/store/store.c with the scripted tool on the
 * fake stick, as engage_loop_test): engage's audio owner (platform/supervisor/engage_bus.c) and its
 * overlay (audmem.c) read sub/ub820_audio.cfg, recall, save, Off, Forget and the AUDIO departure.
 * The bus is the owner's borrowed boundary only: requests enter bus_event like audio_owner_test's.
 *   view_first, report_first   the recall join in both orders; the recalled pick's real HEAD and SYNC
 *   changed_identity           another head, size or companion: the disc stays, memory unchanged
 *   malformed_base             a base refused whole: no recall, and a flush never overwrites it
 *   pending_flush              a failed flush keeps the edit pending; the next one saves and credits
 *   save_off_forget            remember, Off and Forget at admission, settled on the stick
 *   departure                  AUDIO exit = Off for the next load, settings kept for a manual pick;
 *                              a late save's credit cannot cover the newer Off
 *   ignore_remembered          reuse Ignore only for the same file and unchanged .sync */
#define _GNU_SOURCE
#include "platform/supervisor/engage_bus.c"
#include <signal.h>
#include <stdarg.h>
#include <sys/stat.h>
#define UB_CASE_TEST "audio_memory_test"
#include "tests/ub_test_case.h"
static int failures;
#define CHECK(x) do { if (!(x)) { failures++; printf("FAIL audio_memory_test: case %s: %d %s\n",ub_case_now,__LINE__,#x); \
 if (getenv("UB820_TEST_FAILFAST")) exit(1); } } while (0)
#define W "/tmp/w"

/* ---- the owner's bus boundary ------------------------------------------------------------------- */
struct ub_module *const ub_modules[] = {0};
static int audio_on=1;
int ub_config_started(void) { return 1; }
int ub_module_enabled(const char *id) { CHECK(!strcmp(id,"external_audio")); return audio_on; }
static struct ub_bus_peer peer;
static struct ub_bus_op op;
static uint16_t length;
static uint8_t bytes[2048];
static int admitted;
const struct ub_bus_peer *ub_bus_call_peer(const struct ub_bus_call *c) { (void)c; return &peer; }
const struct ub_bus_op *ub_bus_call_op(const struct ub_bus_call *c) { (void)c; return &op; }
const uint8_t *ub_bus_call_body(const struct ub_bus_call *c, uint16_t *n) { (void)c; *n=length; return bytes; }
int ub_bus_done(struct ub_bus_call *c, int32_t r, const void *b, uint16_t n) { (void)c; (void)r; (void)b; (void)n; admitted=1; return 0; }
int ub_bus_refuse(struct ub_bus_call *c, int32_t r) { (void)c; (void)r; admitted=0; return 0; }
int ub_bus_answer(struct ub_bus_call *c,int32_t r,uint32_t aux,const void *b,uint16_t n) { (void)c; (void)r; (void)aux; (void)b; (void)n; abort(); }
int ub_bus_busy(struct ub_bus_call *c, uint32_t ms) { (void)c; (void)ms; abort(); }
static unsigned early;   /* a topic published as saved while an edit of it was still pending */
void ub_bus_publish(struct ub_bus_server *s, uint16_t t) {
 (void)s; (void)t;
 if (endpoint.audio.topic.saved && endpoint.audio.mem.count) early++;
}
int ub_bus_settle(struct ub_bus_server *s, const struct ub_bus_ref *r, uint8_t o, int32_t a, int32_t b, int32_t v) { (void)s; (void)r; (void)o; (void)a; (void)b; (void)v; return 0; }
int ub_bus_server_open(struct ub_bus_server *s, const struct ub_bus_server_cfg *c) { (void)s; (void)c; return 0; }
void ub_bus_server_close(struct ub_bus_server *s) { (void)s; }
unsigned ub_bus_server_watch(const struct ub_bus_server *s, struct ub_bus_watch *w, unsigned cap) { (void)s; (void)w; (void)cap; return 0; }
uint64_t ub_bus_server_deadline(const struct ub_bus_server *s) { (void)s; return UINT64_MAX; }
void ub_bus_server_dispatch(struct ub_bus_server *s, int fd, short r) { (void)s; (void)fd; (void)r; }
void ub_bus_server_tick(struct ub_bus_server *s) { (void)s; }
int ub_bus_server_next(struct ub_bus_server *s, struct ub_bus_server_event *e) { (void)s; (void)e; return 0; }
uint32_t ub_bus_call_session(const struct ub_bus_call *c) { (void)c; abort(); }
int ub_bus_defer(struct ub_bus_call *c, uint32_t ms, struct ub_bus_ref *r) { (void)c; (void)ms; (void)r; abort(); }
void ub_bus_blob_reap(void) {}
void ub_sys_init(void) {}
int ub_sys_take_dirty(void) { return 0; }
uint16_t ub_sys_render(uint8_t *b, uint16_t cap) { (void)b; (void)cap; return 0; }
void ub_sys_dump(struct ub_bus_json *j) { (void)j; }
void ub_sys_on_request(struct ub_bus_call *c) { (void)c; abort(); }
void ub_store_engage_cfg(struct ub_store_cfg *c, uint32_t set) { (void)c; (void)set; abort(); }
uint32_t ub_storage_set_running(void) { abort(); }
int ub_premain_pair(int pid, unsigned long long born, const char *x, const char *y) { (void)pid; (void)born; (void)x; (void)y; return 0; }
pid_t ub_flac_start(int fd, uint32_t bdv) { (void)fd; (void)bdv; abort(); }
int ub_engage_test_open(const struct ub_store_cfg *cfg);
extern const char *ub_store_root;

static int request(unsigned kind, struct ub_ai_topic *t) {
 op.op = kind;
 length = (uint16_t)ub_ai_body(t,kind,bytes,NULL,sizeof bytes);
 peer = (struct ub_bus_peer){kind==UB_AUD_REPORT ? UB_BUS_ROLE_BDV : UB_BUS_ROLE_CTL,3,4};
 admitted = -1;
 CHECK(length);
 bus_event(&(struct ub_bus_server_event){.kind=UB_BUS_SEV_REQUEST});
 CHECK(admitted>=0);
 return admitted==1;
}

/* ---- the world: engage_loop_test's sysfs and fake stick ---------------------------------------- */
static int sh(const char *fmt, ...) { char c[800]; va_list ap; va_start(ap,fmt); vsnprintf(c,sizeof c,fmt,ap); va_end(ap); return system(c); }
static void put(const char *rel, const void *p, size_t n) {
 char path[300]; snprintf(path,sizeof path,"/tmp/fake/stick/%s",rel);
 FILE *f = fopen(path,"wb"); CHECK(f);
 if (f) { CHECK(fwrite(p,1,n,f)==n); fclose(f); }
}
static size_t get(const char *rel, uint8_t *p, size_t cap) {
 char path[300]; snprintf(path,sizeof path,"/tmp/fake/stick/%s",rel);
 FILE *f = fopen(path,"rb");
 size_t n = f ? fread(p,1,cap,f) : 0;
 if (f) fclose(f);
 return n;
}
static uint8_t *tool; static long tool_n;
static struct audio_owner *a = &endpoint.audio;
static struct ub_ai_topic *t = &endpoint.audio.topic;
#define PUMP_FOR(cond,ms) do { uint64_t end_ = (uint64_t)ub_now_ms()+(ms); \
 while (!(cond) && (uint64_t)ub_now_ms() < end_) ub_engage_idle(20); } while (0)
#define PUMP_UNTIL(cond) PUMP_FOR(cond,3000)

static const struct ub_ai_scope scope = {.boot=0,.pid=3,.birth=4,.load=5,.disc={7},.edition={8}};
/* A fresh engage on a fresh world, the stick holding one.flac (bytes "abc") and memory (n bytes). */
static void open_world(const uint8_t *memory, size_t n, const char *plan) {
 static const uint32_t seven[] = {7};
 ub_engage_bus_close();
 sh("rm -rf " W " /tmp/fake /tmp/.ub820 && mkdir -p /tmp/fake/stick/sub /tmp/.ub820 " W "/sys/block/sda " W "/dev && chmod 700 /tmp/.ub820");
 CHECK(!symlink("../../../0:0:0:0",W "/sys/block/sda/device"));
 sh("echo 75000 > " W "/sys/block/sda/size");
 CHECK(!mkfifo(W "/dev/sda",0600));
 sh("printf '%s' > /tmp/fake/plan",plan ? plan : "");
 put("one.flac","abc",3);
 if (memory) put("sub/ub820_audio.cfg",memory,n);   /* n 0: an empty file */
 struct ub_store_cfg cfg = {.firmware=7,.raw_firmwares=seven,.raw_firmware_count=1,.write_firmwares=seven,
                            .write_firmware_count=1,.tool=tool,.tool_size=(uint32_t)tool_n};
 CHECK(!ub_engage_test_open(&cfg) && ub_engage_store());
 serving = 1;
}
static void verified(void) {
 PUMP_UNTIL(t->h.boot && t->h.media && a->mem.media == t->h.media);
 CHECK(t->h.media && a->mem.media == t->h.media);
}
/* The BDV's first report of a load (revision 0). */
static int new_load(uint32_t load) {
 struct ub_ai_topic r = {.h=scope,.state={.actual=UB_AI_DISC}};
 r.h.boot = t->h.boot; r.h.load = load;
 return request(UB_AUD_REPORT,&r);
}
static void report(struct ub_ai_status s, uint8_t route) {
 struct ub_ai_topic r = {.h=t->h,.state=s,.route=route};
 CHECK(request(UB_AUD_REPORT,&r));
}
/* A remembered row of one.flac on disc 7 edition 8: delay 250 ms, gain +2 half-dB, decoded route. */
static uint8_t mem_pcm;   /* the remembered row's route: 1 = the settings were made on PCM */
static size_t memory(uint8_t *out, uint8_t flags, uint64_t size, int sync) {
 struct ub_ai_topic r = {.h=scope,.size=size,.path=(const uint8_t *)"one.flac",.length=8,.route=1,.pcm=mem_pcm};
 uint8_t none[32] = {0};
 ub_bus_put32(r.edit.v,250); r.edit.v[4] = 2;
 CHECK(!digest((const uint8_t *)"abc",3,r.digest));
 memcpy(out,"UBAM\1",5);
 if (sync) none[0] = 1;
 return 5+ub_am_row(out+5,&r,none,0,flags,NULL);
}
/* A recall or pick has ended its HEAD and SYNC reads, either way. */
static void settle_pick(void) {
 PUMP_UNTIL(t->h.rev && (ub_ai_is_pick(t->action) || !t->state.pending));
}
static int recalled(void) {
 return t->action == UB_AI_RECALL && t->h.rev == 1 && t->size == 3 && t->length == 8 && !memcmp(t->path,"one.flac",8) &&
        ub_bus_get32(t->edit.v) == 250 && t->edit.v[4] == 2 && t->route == 1 && !t->token;
}
static int auto_row(void) {
 uint8_t b[4096];
 size_t n = get("sub/ub820_audio.cfg",b,sizeof b);
 return n > 5+UB_AM_ROW ? (b[5+125] & UB_AM_AUTO ? 1 : 0) : -1;
}

static void module_off(void) {
 uint8_t m[2048], saved[2048]={0};
 size_t n=memory(m,UB_AM_AUTO,3,0);
 audio_on=0;
 open_world(m,n,0);
 verified();
 CHECK(!new_load(5));
 ub_engage_idle(0);
 CHECK(!t->h.pid && !t->h.load && !t->remembered && !a->submit && !a->ticket && !a->mem.count);
 CHECK(get("sub/ub820_audio.cfg",saved,sizeof saved)==n && !memcmp(m,saved,n));
 audio_on=1;
 open_world(saved,n,0);
 verified();
 CHECK(new_load(5));
 settle_pick();
 CHECK(recalled());
}
static void view_first(void) {
 uint8_t m[2048];
 open_world(m,memory(m,UB_AM_AUTO,3,0),0);
 verified();
 CHECK(a->mem.valid && !t->h.load && new_load(5));
 ub_engage_idle(0);
 CHECK(a->recalling && t->state.pending == UB_AI_PICK && t->h.rev == 1);
 settle_pick();
 CHECK(recalled() && a->recalling);
 CHECK(!new_load(5) && t->h.rev == 1);   /* a load's first report comes once */
}
static void report_first(void) {
 uint8_t m[2048];
 open_world(m,memory(m,UB_AM_AUTO,3,0),"hold\n");   /* the stick's first run waits: no view yet */
 PUMP_UNTIL(t->h.boot);
 CHECK(new_load(5) && !a->mem.media && !t->h.rev && !a->submit);
 sh("touch /tmp/fake/release");
 settle_pick();
 CHECK(recalled());
}
static void changed_identity(void) {
 uint8_t m[2048];
 for (int i = 0; i < 4; i++) {
  open_world(m,memory(m,i == 3 ? 0 : UB_AM_AUTO,i == 1 ? 4 : 3,i == 2),0);
  if (!i) put("one.flac","abd",3);
  verified();
  CHECK(new_load(5));
  if (i == 3) { ub_engage_idle(50); CHECK(!a->recalling && !t->h.rev); continue; }   /* not automatic */
  settle_pick();
  CHECK(!t->action && !t->state.pending && t->state.reason == UB_AI_LOST);
  CHECK(auto_row() == 1 && !a->mem.count);                         /* memory unchanged */
 }
}
static void malformed_base(void) {
 uint8_t m[2048];
 size_t n = memory(m,UB_AM_AUTO,3,0);
 m[5+124] = 3;                                                   /* an unknown route */
 open_world(m,n,0);
 verified();
 CHECK(!a->mem.valid && new_load(5));
 ub_engage_idle(50);
 CHECK(!t->h.rev && !a->submit);
 struct ub_ai_topic off = {.h=t->h,.action=UB_AI_OFF};
 CHECK(request(UB_AUD_SET,&off) && a->mem.count == 1);
 PUMP_UNTIL(!a->mem.mark && a->mem.unit.last_saved != 0xff);
 uint8_t b[2048];
 CHECK(get("sub/ub820_audio.cfg",b,sizeof b) == n && !memcmp(b,m,n) && a->mem.count == 1 && !t->saved);
}
/* The next runs (a flush's load and write) do as word says; every later run is "ok". */
static void next_runs(const char *word) {
 int c = 0;
 FILE *f = fopen("/tmp/fake/count","r");
 if (f) { if (fscanf(f,"%d",&c) != 1) c = 0; fclose(f); }
 f = fopen("/tmp/fake/plan","w");
 CHECK(f);
 if (!f) return;
 for (int i = 0; i < c; i++) fputs("ok\n",f);
 for (int i = 0; i < 3; i++) fprintf(f,"%s\n",word);
 fclose(f);
}
static void pending_flush(void) {
 open_world(NULL,0,0);
 verified();
 next_runs("failed");
 CHECK(a->mem.valid && !a->mem.length);
 CHECK(new_load(5));
 struct ub_ai_topic off = {.h=t->h,.action=UB_AI_OFF};
 CHECK(request(UB_AUD_SET,&off) && a->mem.count == 1 && !t->saved);
 PUMP_FOR(t->saved,12000);                                       /* past the store's 5 s backoff */
 CHECK(t->saved && !a->mem.count && auto_row() == -1 && get("sub/ub820_audio.cfg",(uint8_t[8]){0},8) == 5);
 CHECK(a->mem.unit.first_saved != UB_STORE_SAVED);                /* the first flush failed, the edit stayed */
}
static void save_off_forget(void) {
 uint8_t m[2048];
 open_world(m,memory(m,UB_AM_AUTO,3,0),0);
 verified();
 CHECK(new_load(5));
 settle_pick();
 CHECK(recalled());
 CHECK(t->saved);                                                 /* memory already holds it */
 report((struct ub_ai_status){.actual=UB_AI_EXTERNAL,.active=1},1);
 CHECK(a->remembered == 1 && !a->mem.count && t->saved && auto_row() == 1);   /* nothing to write again */
 struct ub_ai_topic off = {.h=t->h,.action=UB_AI_OFF};
 CHECK(request(UB_AUD_SET,&off) && a->mem.count == 1 && !t->saved);  /* staged at admission */
 PUMP_UNTIL(t->saved);
 CHECK(auto_row() == 0 && t->saved);
 struct ub_ai_topic forget = {.h=t->h,.action=UB_AI_FORGET};
 CHECK(request(UB_AUD_SET,&forget) && t->state.pending == UB_AI_OFF && a->mem.count == 1);
 PUMP_UNTIL(t->saved);
 CHECK(auto_row() == -1 && t->saved);
}
static void departure(void) {
 open_world(NULL,0,0);verified();CHECK(new_load(5));
 struct ub_ai_topic p={.h=t->h,.action=UB_AI_PICK,.size=3,.path=(const uint8_t *)"one.flac",.length=8};
 CHECK(request(UB_AUD_SET,&p) && !t->pick && a->submit);
 report((struct ub_ai_status){.actual=UB_AI_DISC,.reason=UB_AI_DEPARTED},0);
 CHECK(a->departed==t->h.rev && !a->submit && !a->ticket && !t->state.pending);
 uint8_t m[2048];
 open_world(m,memory(m,UB_AM_AUTO,3,0),0);
 verified();
 CHECK(new_load(5));
 settle_pick();
 /* A manual pick of the same file (it restores its remembered settings): a save that writes the row again. */
 struct ub_ai_topic again = {.h=t->h,.action=UB_AI_PICK,.size=3,.path=(const uint8_t *)"one.flac",.length=8};
 CHECK(request(UB_AUD_SET,&again));
 settle_pick();
 next_runs("hold");
 report((struct ub_ai_status){.actual=UB_AI_EXTERNAL,.active=2},1);
 CHECK(a->mem.count == 1);
 PUMP_UNTIL(a->mem.mark);                                         /* the save's flush is running */
 /* The viewer's AUDIO key leaves the track before the save settles: both reach the stick, and
  * the save's own credit cannot cover the newer Off. */
 report((struct ub_ai_status){.actual=UB_AI_DISC,.reason=UB_AI_DEPARTED},0);
 CHECK(a->departed == 2 && !t->route && a->mem.count == 2 && a->mem.frozen == 1 && !t->saved);
 report((struct ub_ai_status){.actual=UB_AI_DISC,.reason=UB_AI_DEPARTED},0);
 CHECK(a->mem.count == 2);                                        /* once per revision */
 early = 0;
 sh("touch /tmp/fake/release");
 PUMP_UNTIL(!a->mem.count && t->saved);
 CHECK(auto_row() == 0 && t->saved && !early);
 CHECK(new_load(6));                                              /* the next load: no automatic start */
 ub_engage_idle(50);
 CHECK(!t->h.rev && !a->submit);
 struct ub_ai_topic pick = {.h=t->h,.action=UB_AI_PICK,.size=3,.path=(const uint8_t *)"one.flac",.length=8};
 CHECK(request(UB_AUD_SET,&pick));
 settle_pick();
 CHECK(t->action == UB_AI_PICK && ub_bus_get32(t->edit.v) == 250 && t->edit.v[4] == 2);   /* kept settings */
}
/* A full file: the newest edit's disc first, then the base discs in order, whole discs only. */
/* A recalled track of a multi-track file is saved again as multi-track: a later pick of the file
 * without a token still gets the file's list. */
static void multi_recall(void) {
 uint8_t m[2048], b[4096];
 size_t n = memory(m,UB_AM_AUTO|UB_AM_MULTI,3,0);
 ub_bus_put32(m+5+104,0x55667788); ub_bus_put32(m+5+108,0x11223344);
 open_world(m,n,0);
 verified();
 CHECK(new_load(5));
 settle_pick();
 CHECK(t->action == UB_AI_RECALL && t->token == 0x1122334455667788ull);
 report((struct ub_ai_status){.actual=UB_AI_EXTERNAL,.active=1},1);   /* a report without a list */
 PUMP_UNTIL(t->saved);
 CHECK(t->saved && get("sub/ub820_audio.cfg",b,sizeof b) == n && b[5+125] == (UB_AM_AUTO|UB_AM_MULTI));
 struct ub_ai_topic off = {.h=t->h,.action=UB_AI_OFF};
 CHECK(request(UB_AUD_SET,&off));
 PUMP_UNTIL(t->saved);
 struct ub_ai_topic pick = {.h=t->h,.action=UB_AI_PICK,.size=3,.path=(const uint8_t *)"one.flac",.length=8};
 CHECK(request(UB_AUD_SET,&pick));
 settle_pick();
 CHECK(t->action == UB_AI_PICK && !t->token);
}
/* An Off that memory cannot record (every edit slot holds an unsaved edit of this boot) still keeps
 * the external track from starting by itself for the rest of the boot. */
static void full_off(void) {
 uint8_t m[2048];
 open_world(m,memory(m,UB_AM_AUTO,3,0),0);
 verified();
 next_runs("failed");
 for (int k = 0; a->mem.count < 32 && k < 64; k++) {
  struct ub_ai_scope h = t->h;
  h.disc[0] = (uint8_t)(100+k);
  CHECK(ub_am_stage(&a->mem,UB_AM_OFF,&h,NULL));
 }
 CHECK(new_load(5) && a->mem.count == 32 && !t->h.rev);
 struct ub_ai_topic off = {.h=t->h,.action=UB_AI_OFF};
 ub_engage_idle(0);
 CHECK(t->h.rev == 1 && a->recalling);                           /* the recall before the Off */
 off.h = t->h;
 CHECK(request(UB_AUD_SET,&off) && a->mem.lost);
 CHECK(new_load(6));
 ub_engage_idle(100);
 CHECK(!t->h.rev && !a->submit);
}
/* An existing empty memory file is a verified empty base: memory works and the flush writes it. */
static void empty_file(void) {
 uint8_t b[64];
 open_world((const uint8_t *)"",0,0);
 verified();
 CHECK(a->mem.valid && !a->mem.length && new_load(5));
 struct ub_ai_topic off = {.h=t->h,.action=UB_AI_OFF};
 CHECK(request(UB_AUD_SET,&off));
 PUMP_UNTIL(t->saved);
 CHECK(t->saved && get("sub/ub820_audio.cfg",b,sizeof b) == 5);
}
/* While off, the topic names the disc's newest remembered file with its settings (also after an
 * AUDIO departure); RED, a pick of that file without settings, re-enters through recall's admission. */
static void remembered_view(void) {
 uint8_t m[2048];
 open_world(m,memory(m,UB_AM_AUTO,3,0),0);
 verified();
 CHECK(new_load(5));
 settle_pick();
 report((struct ub_ai_status){.actual=UB_AI_EXTERNAL,.active=1},1);
 CHECK(!t->remembered);
 report((struct ub_ai_status){.actual=UB_AI_DISC,.reason=UB_AI_DEPARTED},0);
 PUMP_UNTIL(t->remembered && t->saved);
 CHECK(t->remembered && t->view.size == 3 && t->view.length == 8 && !memcmp(t->view.path,"one.flac",8) &&
       ub_bus_get32(t->view.edit.v) == 250 && t->view.edit.v[4] == 2 && auto_row() == 0);
 struct ub_ai_topic red = {.h=t->h,.action=UB_AI_RECALL,.size=3,.path=(const uint8_t *)"one.flac",.length=8};
 CHECK(request(UB_AUD_SET,&red) && a->recalling && t->h.rev == 2 && !t->remembered);
 settle_pick();
 CHECK(t->action == UB_AI_RECALL && t->route == 1 && ub_bus_get32(t->edit.v) == 250 && t->edit.v[4] == 2);
}
/* The view never stands in for the live choice. Two files on the stick; while a pick of the
 * second runs, BDV's reports pass through windows with no pending change (unknown, then disc), where
 * the view of the first is shown. The live choice stays the second file, and every saved row keeps the
 * path its own digest was read from. */
static const char *const files[][2] = {{"one.flac","abc"},{"two.flac","defg"}};
static int rows_true(void) {   /* every row's path names the file its size and head digest came from */
 static uint8_t b[65536];
 size_t n = get("sub/ub820_audio.cfg",b,sizeof b), i = 5, rows = 0;
 while (i+UB_AM_ROW <= n) {
  unsigned len = ub_bus_get16(b+i+126), ok = 0;
  uint64_t size = ub_bus_get32(b+i+32)|(uint64_t)ub_bus_get32(b+i+36)<<32;
  for (unsigned f = 0; f < 2; f++) {
   uint8_t d[32];
   size_t fl = strlen(files[f][1]);
   if (len == strlen(files[f][0]) && !memcmp(b+i+UB_AM_ROW,files[f][0],len) && size == fl &&
       !digest((const uint8_t *)files[f][1],(uint32_t)fl,d) && !memcmp(b+i+40,d,32)) ok = 1;
  }
  if (!ok) return 0;
  i += UB_AM_ROW+len; rows++;
 }
 return n >= 5 && i == n ? (int)rows : -1;
}
static int live_is(unsigned f) {
 return t->length == strlen(files[f][0]) && !memcmp(t->path,files[f][0],t->length) && t->size == strlen(files[f][1]);
}
static void pick_file(unsigned f, int32_t ms) {
 struct ub_ai_topic p = {.h=t->h,.action=UB_AI_PICK,.size=strlen(files[f][1]),.path=(const uint8_t *)files[f][0],
                         .length=(uint16_t)strlen(files[f][0])};
 CHECK(request(UB_AUD_SET,&p));
 settle_pick();
 /* the viewer's own settings on this choice, as an EDIT leaves them (the edit itself: audio_owner_test) */
 ub_bus_put32(t->edit.v,(uint32_t)ms); t->edit.v[4] = (uint8_t)-6;
}
static void view_keeps_live(void) {
 uint8_t m[2048];
 open_world(m,memory(m,UB_AM_AUTO,3,0),0);
 put(files[1][0],files[1][1],4);
 verified();
 CHECK(new_load(5));
 settle_pick();
 report((struct ub_ai_status){.actual=UB_AI_EXTERNAL,.active=1},1);
 struct ub_ai_topic off = {.h=t->h,.action=UB_AI_OFF};
 CHECK(request(UB_AUD_SET,&off));
 report((struct ub_ai_status){.actual=UB_AI_DISC},0);
 PUMP_UNTIL(t->remembered && t->saved);
 CHECK(t->remembered && !memcmp(t->view.path,"one.flac",8));
 pick_file(1,100);
 CHECK(t->action == UB_AI_PICK && live_is(1));
 report((struct ub_ai_status){.actual=UB_AI_UNKNOWN},0);   /* BDV took the change: nothing pending, not yet ours */
 ub_engage_idle(50);
 CHECK(live_is(1) && !t->remembered);                       /* no view while the source is not the disc */
 report((struct ub_ai_status){.actual=UB_AI_DISC},0);      /* the disc, briefly: the view of one.flac shows */
 PUMP_FOR(t->remembered,500);
 CHECK(t->remembered && !memcmp(t->view.path,"one.flac",8) && live_is(1) && ub_bus_get32(t->edit.v) == 100);
 uint8_t wire[4096]; uint32_t rev = 0;                      /* readers get the view, never the live choice */
 struct ub_ai_topic d;
 uint16_t wn = render(NULL,UB_AUD_TOPIC,&rev,wire,sizeof wire);
 CHECK(wn && ub_ai_body(&d,UB_AUD_TOPIC,NULL,wire,wn) == wn && d.remembered && d.view.length == 8 &&
       !memcmp(d.view.path,"one.flac",8) && d.view.size == 3 && ub_bus_get32(d.view.edit.v) == 250 && !d.path);
 report((struct ub_ai_status){.actual=UB_AI_EXTERNAL,.active=t->h.rev},1);
 PUMP_UNTIL(t->saved);
 CHECK(t->saved && live_is(1) && rows_true() == 2);
 CHECK(auto_row() == 1 && ub_am_find(&a->mem,&t->h,NULL,1));
 /* RED names the view's file while the live choice is another one (a pick that went back to disc) */
 struct ub_ai_topic off2 = {.h=t->h,.action=UB_AI_OFF};
 CHECK(request(UB_AUD_SET,&off2));
 report((struct ub_ai_status){.actual=UB_AI_DISC},0);
 PUMP_UNTIL(t->remembered && t->saved);
 pick_file(0,50);
 report((struct ub_ai_status){.actual=UB_AI_DISC,.reason=UB_AI_FORMAT},0);
 PUMP_FOR(t->remembered,500);
 CHECK(t->remembered && !memcmp(t->view.path,"two.flac",8) && live_is(0));
 struct ub_ai_topic red = {.h=t->h,.action=UB_AI_RECALL,.size=4,.path=(const uint8_t *)"two.flac",.length=8};
 CHECK(request(UB_AUD_SET,&red) && a->recalling && live_is(1) && ub_bus_get32(t->edit.v) == 100);
}
/* The same over seeded sequences: each round picks a file, RED's file or Off; a pick then meets 0 to 2
 * of BDV's windows (no change pending, source unknown or disc) and is confirmed or refused. After every
 * report the live choice is the file last chosen and a shown view is the disc's newest row; at the end
 * every saved row is true to its file. */
static uint32_t rng;
static unsigned roll(unsigned n) { rng = rng*1103515245u+12345u; return (rng>>16)%n; }
static void seq_check(int last) {
 ub_engage_idle(20);
 CHECK(live_is((unsigned)last));
 if (t->remembered) {
  const uint8_t *r = ub_am_find(&a->mem,&t->h,NULL,1);
  CHECK(r && t->view.length == ub_bus_get16(r+126) && !memcmp(t->view.path,r+UB_AM_ROW,t->view.length));
 }
}
static void view_sequences(void) {
 for (uint32_t seed = 1; seed <= 6; seed++) {
  uint8_t m[2048];
  int last = 0;
  rng = seed*2654435761u;
  open_world(m,memory(m,UB_AM_AUTO,3,0),0);
  put(files[1][0],files[1][1],4);
  verified();
  CHECK(new_load(5));
  settle_pick();
  for (int round = 0; round < 8; round++) {
   unsigned k = roll(4);
   if (k == 3) {
    struct ub_ai_topic off = {.h=t->h,.action=UB_AI_OFF};
    if (request(UB_AUD_SET,&off)) { report((struct ub_ai_status){.actual=UB_AI_DISC},0); seq_check(last); }
    continue;
   }
   if (k == 2) {   /* RED: the view's own file without settings */
    if (!t->remembered) continue;
    int f = t->view.length == 8 && !memcmp(t->view.path,"two.flac",8);
    struct ub_ai_topic red = {.h=t->h,.action=UB_AI_RECALL,.size=t->view.size,.path=t->view.path,.length=t->view.length};
    if (!request(UB_AUD_SET,&red)) continue;
    settle_pick(); last = f;
   } else { pick_file(k,(int32_t)roll(500)); last = (int)k; }
   seq_check(last);
   for (unsigned w = roll(3); w; w--) {
    report((struct ub_ai_status){.actual=roll(2) ? UB_AI_DISC : UB_AI_UNKNOWN},0);
    seq_check(last);
   }
   if (roll(3)) report((struct ub_ai_status){.actual=UB_AI_EXTERNAL,.active=t->h.rev},1);
   else report((struct ub_ai_status){.actual=UB_AI_DISC,.reason=UB_AI_FORMAT},0);
   seq_check(last);
  }
  PUMP_FOR(t->saved && !a->mem.count,5000);
  CHECK(rows_true() >= 1);
 }
}
/* The remembered file was replaced (same size, other bytes). Its recall fails (a strict match,
 * by design); then the viewer picks that file from FILES with default settings: it plays, never LOST. */
static void files_pick_after_change(void) {
 uint8_t m[2048];
 open_world(m,memory(m,UB_AM_AUTO,3,0),0);
 put("one.flac","abd",3);                    /* the same name and size, another file */
 verified();
 CHECK(new_load(5));
 PUMP_UNTIL(t->h.rev == 1 && !t->state.pending);
 CHECK(t->state.reason == UB_AI_LOST);       /* the automatic recall refuses the changed file */
 report((struct ub_ai_status){.actual=UB_AI_DISC,.reason=UB_AI_LOST},0);
 PUMP_FOR(t->remembered,500);
 CHECK(t->remembered && !memcmp(t->view.path,"one.flac",8));
 struct ub_ai_topic pick = {.h=t->h,.action=UB_AI_PICK,.size=3,.path=(const uint8_t *)"one.flac",.length=8};
 CHECK(request(UB_AUD_SET,&pick));
 settle_pick();
 CHECK(t->action == UB_AI_PICK && t->state.reason == UB_AI_OK);   /* expected: the file plays */
}
/* A row whose Level and speed were made on PCM (an AC-3 track switched to PCM): a FILES pick of that file restores the
 * route with them, and the row is saved as it was. A RED of the file after it changed starts it on the defaults: the
 * original route too. */
static void pcm_remembered(void) {
 uint8_t m[2048], b[4096];
 mem_pcm = 1;
 open_world(m,memory(m,0,3,0),0);                             /* not automatic: the viewer picks it */
 mem_pcm = 0;
 verified();
 CHECK(new_load(5));
 struct ub_ai_topic pick = {.h=t->h,.action=UB_AI_PICK,.size=3,.path=(const uint8_t *)"one.flac",.length=8};
 CHECK(request(UB_AUD_SET,&pick));
 settle_pick();
 CHECK(t->action == UB_AI_PICK && t->pcm == 1 && ub_bus_get32(t->edit.v) == 250 && t->edit.v[4] == 2);
 report((struct ub_ai_status){.actual=UB_AI_EXTERNAL,.active=t->h.rev},1);
 PUMP_UNTIL(t->saved);
 size_t n = get("sub/ub820_audio.cfg",b,sizeof b);
 CHECK(n > 5+UB_AM_ROW && b[5+119] == 1 && b[5+116] == 2);
 /* the remembered file replaced (same name and size, other bytes); RED: a fresh pick on the defaults */
 mem_pcm = 1;
 open_world(m,memory(m,UB_AM_AUTO,3,0),0);
 mem_pcm = 0;
 put("one.flac","abd",3);
 verified();
 CHECK(new_load(5));
 PUMP_UNTIL(t->h.rev == 1 && !t->state.pending);
 report((struct ub_ai_status){.actual=UB_AI_DISC,.reason=UB_AI_LOST},0);
 PUMP_FOR(t->remembered,500);
 struct ub_ai_topic red = {.h=t->h,.action=UB_AI_RECALL};
 CHECK(request(UB_AUD_SET,&red));
 settle_pick();
 CHECK(t->action == UB_AI_PICK && !t->pcm && !ub_bus_get32(t->edit.v) && !t->edit.v[4]);
}
/* Each SET says what it is. A PICK of the remembered file is a fresh pick that restores that file's settings; the
 * page's RED is a RECALL through the recall's admission. */
static void set_actions(void) {
 uint8_t m[2048];
 open_world(m,memory(m,UB_AM_AUTO,3,0),0);
 verified();
 CHECK(new_load(5));
 settle_pick();
 CHECK(t->action == UB_AI_RECALL && a->recalling == 1);       /* the automatic recall states RECALL */
 report((struct ub_ai_status){.actual=UB_AI_EXTERNAL,.active=1},1);
 struct ub_ai_topic off = {.h=t->h,.action=UB_AI_OFF};
 CHECK(request(UB_AUD_SET,&off));
 report((struct ub_ai_status){.actual=UB_AI_DISC},0);
 PUMP_UNTIL(t->remembered && t->saved);
 struct ub_ai_topic pick = {.h=t->h,.action=UB_AI_PICK,.size=3,.path=(const uint8_t *)"one.flac",.length=8};
 CHECK(request(UB_AUD_SET,&pick) && !a->recalling && a->kind == UB_AI_PICK);
 settle_pick();
 CHECK(t->action == UB_AI_PICK && ub_bus_get32(t->edit.v) == 250 && t->edit.v[4] == 2);
 report((struct ub_ai_status){.actual=UB_AI_EXTERNAL,.active=t->h.rev},1);
 off.h = t->h;
 CHECK(request(UB_AUD_SET,&off));
 report((struct ub_ai_status){.actual=UB_AI_DISC},0);
 PUMP_UNTIL(t->remembered && t->saved);
 struct ub_ai_topic red = {.h=t->h,.action=UB_AI_RECALL};    /* RED carries nothing: the revision pins the view */
 CHECK(request(UB_AUD_SET,&red) && a->recalling == 2);
 settle_pick();
 CHECK(t->action == UB_AI_RECALL);
}
/* Settings travel only with an EDIT: a PICK restores the file's remembered ones, a PICK carrying settings is refused
 * at the codec, and an EDIT to 0 ms / 0 dB is honoured (the case an all-zero inference could not express). */
static void pick_settings_explicit(void) {
 uint8_t m[2048], w[4096];
 open_world(m,memory(m,0,3,0),0);                             /* a remembered row, not automatic: no recall */
 verified();
 CHECK(new_load(5));
 struct ub_ai_topic pick = {.h=t->h,.action=UB_AI_PICK,.size=3,.path=(const uint8_t *)"one.flac",.length=8};
 ub_bus_put32(pick.edit.v,100); pick.edit.v[4] = 4;
 CHECK(!ub_ai_body(&pick,UB_AUD_SET,w,NULL,sizeof w));        /* a PICK with settings never leaves the sender */
 pick.edit = (struct ub_ai_edit){0};
 CHECK(request(UB_AUD_SET,&pick));
 settle_pick();
 CHECK(ub_bus_get32(t->edit.v) == 250 && t->edit.v[4] == 2);  /* this exact file's remembered settings */
 report((struct ub_ai_status){.actual=UB_AI_EXTERNAL,.active=t->h.rev},1);
 struct ub_ai_topic edit = {.h=t->h,.action=UB_AI_EDIT,.pcm=t->pcm};
 uint32_t rev = t->h.rev;
 CHECK(request(UB_AUD_SET,&edit) && t->h.rev == rev+1 && !ub_bus_get32(t->edit.v) && !t->edit.v[4] &&
       t->action == UB_AI_EDIT);
}
static void eviction(void) {
 static uint8_t m[65536], b[65536];
 uint8_t path[896], zero[32] = {0};
 size_t n = 5;
 memcpy(m,"UBAM\1",5);
 for (unsigned i = 0; i < sizeof path; i++) path[i] = i % 221 == 220 ? '/' : 'a';
 for (int k = 0; k < 62; k++) {
  struct ub_ai_topic r = {.h=scope,.size=3,.path=path,.length=sizeof path,.route=1};
  r.h.disc[0] = (uint8_t)(10+k);
  n += ub_am_row(m+n,&r,zero,0,0,NULL);
 }
 open_world(m,n,0);
 verified();
 CHECK(a->mem.valid && new_load(5));
 struct ub_ai_topic pick = {.h=t->h,.action=UB_AI_PICK,.size=3,.path=(const uint8_t *)"one.flac",.length=8};
 CHECK(request(UB_AUD_SET,&pick));
 settle_pick();
 report((struct ub_ai_status){.actual=UB_AI_EXTERNAL,.active=1},1);
 PUMP_UNTIL(t->saved);
 size_t got = get("sub/ub820_audio.cfg",b,sizeof b);
 CHECK(t->saved && got == 5+UB_AM_ROW+8+59*1024 && b[5] == 7 && b[5+125] == UB_AM_AUTO);
 for (int k = 0; k < 59; k++) CHECK(b[5+UB_AM_ROW+8+k*1024] == 10+k);
}

static struct ub_ai_topic snapshot(void) {
 static uint8_t body[4096];
 uint32_t rev=0;
 struct ub_ai_topic d={0};
 int n=render(NULL,UB_AUD_TOPIC,&rev,body,sizeof body);
 CHECK(n && ub_ai_body(&d,UB_AUD_TOPIC,NULL,body,n)==n);
 return d;
}
static void token_settings(void) {
 uint8_t m[2048];
 size_t n=memory(m,UB_AM_MULTI,3,0);
 ub_bus_put32(m+5+104,9);
 open_world(m,n,0); verified(); CHECK(new_load(5));
 for (unsigned token=8;token<=9;token++) {
  struct ub_ai_topic p={.h=t->h,.action=UB_AI_PICK,.size=3,.path=(const uint8_t *)"one.flac",.length=8,.token=token};
  CHECK(request(UB_AUD_SET,&p)); settle_pick();
  struct ub_ai_topic d=snapshot();
  CHECK(d.token==token && d.action==UB_AI_PICK && ub_bus_get32(d.edit.v)==(token==9?250u:0u));
 }
}
static void memory_description(void) {
 uint8_t m[2048];
 open_world(NULL,0,0); verified(); CHECK(new_load(5));
 struct ub_ai_topic p={.h=t->h,.action=UB_AI_PICK,.size=3,.path=(const uint8_t *)"one.flac",.length=8,.token=9};
 CHECK(request(UB_AUD_SET,&p)); settle_pick();
 struct ub_ai_topic r={.h=t->h,.state={.actual=UB_AI_EXTERNAL,.active=t->h.rev},.route=1};
 r.tracks.n=2;
 for (int i=0;i<2;i++) {
  uint8_t *row=r.tracks.row[i];
  row[0]=8+i; row[8]=1; row[9]=6; memcpy(row+11,i?"pol":"eng",3);
  if (i) { row[14]=6; memcpy(row+15,"Lektor",6); }
 }
 CHECK(request(UB_AUD_REPORT,&r));
 PUMP_UNTIL(t->saved);
 struct ub_ai_topic off={.h=t->h,.action=UB_AI_OFF};
 CHECK(request(UB_AUD_SET,&off)); report((struct ub_ai_status){.actual=UB_AI_DISC},0);
 PUMP_UNTIL(t->saved && t->remembered);
 size_t n=get("sub/ub820_audio.cfg",m,sizeof m);
 CHECK(n>5 && m[4]==2);
 open_world(m,n,0); verified(); CHECK(new_load(6)); PUMP_UNTIL(t->remembered);
 struct ub_ai_topic d=snapshot();
 CHECK(d.remembered && !d.path && !d.token && !d.tracks.n);
 CHECK(d.view.token==9 && d.view.multi && d.view.route==1 && !memcmp(d.view.track,r.tracks.row[1],56));
}
static void settings_reset(void) {
 uint8_t m[2048],body[4096];
 for (int red=0;red<4;red++) {
  open_world(m,memory(m,0,3,0),0);
  if (red>=2) put("one.flac.sync","ub820-sync 1\naudio-fps 25",25);
  else put("one.flac","def",3);
  verified(); CHECK(new_load(5)); PUMP_UNTIL(t->remembered);
  struct ub_ai_topic p={.h=t->h,.action=(red&1)?UB_AI_RECALL:UB_AI_PICK,.size=3,.path=(const uint8_t *)"one.flac",.length=8};
  CHECK(request(UB_AUD_SET,&p)); settle_pick();
  CHECK(snapshot().reset && t->action==UB_AI_PICK && !ub_bus_get32(t->edit.v));
  uint32_t rev=0;
  CHECK(render(NULL,UB_AUD_TOPIC,&rev,body,sizeof body)>88 && (body[86]&1));
  report((struct ub_ai_status){.actual=UB_AI_EXTERNAL,.active=t->h.rev},1);
  CHECK(render(NULL,UB_AUD_TOPIC,&rev,body,sizeof body)>88 && (body[86]&1));
  struct ub_ai_topic off={.h=t->h,.action=UB_AI_OFF};
  CHECK(request(UB_AUD_SET,&off) && render(NULL,UB_AUD_TOPIC,&rev,body,sizeof body)>88 && !(body[86]&1));
 }
}
static void old_view(void) {
 uint8_t m[2048];
 size_t n=memory(m,UB_AM_MULTI,3,0);
 ub_bus_put32(m+5+104,13);
 open_world(m,n,0); verified(); CHECK(new_load(5)); PUMP_UNTIL(t->remembered);
 struct ub_ai_topic d=snapshot();
 CHECK(d.remembered && d.view.token==13 && d.view.route==1 && d.view.multi && !ub_ai_token(d.view.track));
 m[5+125]=0;
 m[5+32]=5;
 struct ub_store_event ev={.kind=UB_STORE_EV_DOMAIN_VIEWED,.domain=UB_STORE_D_AUDMEM,.source=UB_STORE_SRC_TARGET,.verified=1};
 ev.u.view.media_gen=t->h.media; ev.u.view.n=n; ev.u.view.bytes=m;
 audio_memory(NULL,&ev); audio_view(a);
 d=snapshot();
 CHECK(d.view.size==5 && !d.view.multi);
}
static void failed_sync_pick(void) {
 uint8_t m[2048];
 open_world(m,memory(m,0,3,0),0); put("two.flac","def",3);
 put("two.flac.sync","ub820-sync 1\nbad",16);
 verified(); CHECK(new_load(5)); PUMP_UNTIL(t->remembered);
 struct ub_ai_topic p={.h=t->h,.action=UB_AI_PICK,.size=3,.path=(const uint8_t *)"two.flac",.length=8};
 CHECK(request(UB_AUD_SET,&p)); settle_pick();
 struct ub_ai_topic d=snapshot();
 CHECK(d.error_line==2 && d.state.reason==UB_AI_SETTING && d.failed.length==8 && !memcmp(d.failed.path,"two.flac",8));
 CHECK(d.failed.size==3 && !d.failed.token && !d.failed.pcm);
 PUMP_UNTIL(t->remembered);
 d=snapshot();
 CHECK(d.view.length==8 && !memcmp(d.view.path,"one.flac",8) && d.failed.length==8 && !memcmp(d.failed.path,"two.flac",8));
 p.h=t->h; p.edit.v[8]=4;
 if (request(UB_AUD_SET,&p)) { settle_pick(); CHECK(t->action==UB_AI_PICK && t->edit.v[8]==4 && !snapshot().failed.length); }
 else CHECK(0);
}
/* A recalled track reported without a list keeps its remembered description, and nothing is written again. */
static void recall_keeps_description(void) {
 uint8_t m[2048],b[2048],none[32]={0};
 struct ub_ai_topic r={.h=scope,.size=3,.path=(const uint8_t *)"one.flac",.length=8,.route=1};
 ub_bus_put32(r.edit.v,250); r.edit.v[4]=2;
 CHECK(!digest((const uint8_t *)"abc",3,r.digest));
 r.tracks.n=1; r.tracks.row[0][0]=9; r.tracks.row[0][8]=1; memcpy(r.tracks.row[0]+11,"pol",3);
 memcpy(m,"UBAM",5);
 size_t n=5+ub_am_row(m+5,&r,none,9,UB_AM_AUTO,NULL);
 CHECK(m[5+125]&UB_AM_DESC);
 open_world(m,n,0); verified(); CHECK(new_load(5));
 settle_pick();
 CHECK(t->action==UB_AI_RECALL && t->token==9 && !t->tracks.n);
 report((struct ub_ai_status){.actual=UB_AI_EXTERNAL,.active=1},1);
 CHECK(a->remembered==1 && !a->mem.count && get("sub/ub820_audio.cfg",b,sizeof b)==n && !memcmp(b,m,n));
}
/* apl_bdv's report of the playing revision with its file's one-row list, as audio_loop.c report_body states it. */
static void playing(uint8_t token, uint8_t route) {
 struct ub_ai_topic r={.h=t->h,.state={.actual=UB_AI_EXTERNAL,.active=t->h.rev},.route=route};
 r.tracks.n=1; r.tracks.row[0][0]=token; r.tracks.row[0][8]=12; r.tracks.row[0][9]=8; memcpy(r.tracks.row[0]+11,"und",3);
 CHECK(request(UB_AUD_REPORT,&r));
}
static int named(uint8_t token) {
 struct ub_ai_topic d=snapshot();
 return d.tracks.n==1 && ub_ai_token(d.tracks.row[0])==token && d.tracks.row[0][8]==12 && d.tracks.row[0][9]==8;
}
static void pick_named(const char *path, uint64_t token) {
 struct ub_ai_topic p={.h=t->h,.action=UB_AI_PICK,.size=3,.path=(const uint8_t *)path,.length=(uint16_t)strlen(path)};
 CHECK(request(UB_AUD_SET,&p)); settle_pick();
 CHECK(t->action==UB_AI_PICK && t->token==token && !t->tracks.n);
}
/* The viewer's sequence: file A, file B, A again; a chapter jump; Output to PCM and back; Off and RED; a new load's
 * recall. From the second time on engage names A's remembered track, and the topic states the playing track until
 * the revision changes. */
static void repick_keeps_track(void) {
 open_world(NULL,0,0); put("two.flac","def",3);
 verified(); CHECK(new_load(5));
 pick_named("one.flac",0); playing(9,2); CHECK(named(9)); PUMP_UNTIL(t->saved);
 pick_named("two.flac",0); playing(8,2); CHECK(named(8)); PUMP_UNTIL(t->saved);
 pick_named("one.flac",9); playing(9,2); CHECK(named(9)); PUMP_UNTIL(t->saved);
 report((struct ub_ai_status){.actual=UB_AI_UNKNOWN},0);                      /* a chapter jump */
 CHECK(t->route==2 && named(9));
 playing(9,2); CHECK(named(9));
 for (int pcm=1;pcm>=0;pcm--) {
  struct ub_ai_topic e={.h=t->h,.action=UB_AI_EDIT,.pcm=(uint8_t)pcm};
  CHECK(request(UB_AUD_SET,&e) && t->action==UB_AI_EDIT && t->token==9 && named(9));
  playing(9,pcm?1:2); CHECK(named(9)); PUMP_UNTIL(t->saved);
 }
 struct ub_ai_topic off={.h=t->h,.action=UB_AI_OFF};
 CHECK(request(UB_AUD_SET,&off) && !t->tracks.n);
 report((struct ub_ai_status){.actual=UB_AI_DISC},0);
 PUMP_UNTIL(t->remembered);
 CHECK(snapshot().view.token==9 && snapshot().view.track[8]==12 && !snapshot().tracks.n);
 struct ub_ai_topic red={.h=t->h,.action=UB_AI_RECALL};
 CHECK(request(UB_AUD_SET,&red)); settle_pick();
 CHECK(t->action==UB_AI_RECALL && t->token==9); playing(9,2); CHECK(named(9)); PUMP_UNTIL(t->saved);
 CHECK(new_load(6) && !t->tracks.n);                                          /* STOP and PLAY, or a restart */
 settle_pick();
 CHECK(t->action==UB_AI_RECALL && t->token==9 && !t->tracks.n); playing(9,2); CHECK(named(9));
}
/* apl_bdv's report of the playing revision whose original its outputs do not take: PCM, chosen by Helper. */
static void playing_auto(uint8_t why) {
 struct ub_ai_topic r={.h=t->h,.state={.actual=UB_AI_EXTERNAL,.active=t->h.rev},.route=1,.objects=(uint8_t)(UB_AI_PCM|UB_AI_AUTO_PCM|why)};
 CHECK(request(UB_AUD_REPORT,&r));
}
/* The memory keeps the viewer's original: the next load asks for it again, and the topic says who chose PCM. */
static void memory_route_auto(void) {
 uint8_t b[4096];
 open_world(NULL,0,0); verified(); CHECK(new_load(5));
 pick_named("one.flac",0);
 CHECK(a->granted==1);
 playing_auto(0); PUMP_UNTIL(t->saved);
 CHECK(t->route==1 && !t->pcm && snapshot().objects==(UB_AI_PCM|UB_AI_AUTO_PCM));
 CHECK(get("sub/ub820_audio.cfg",b,sizeof b)>5+UB_AM_ROW && b[5+124]==2 && !b[5+119]);
 CHECK(new_load(6)); settle_pick();
 CHECK(t->action==UB_AI_RECALL && t->route==2 && !t->pcm && a->granted==1);
 playing(9,1); PUMP_UNTIL(t->saved);                                          /* PCM of its own: a decoded format */
 CHECK(get("sub/ub820_audio.cfg",b,sizeof b)>5+UB_AM_ROW && b[5+124]==1);
}
/* The outputs changed: the playing pick starts again as the next revision, with its track, list and settings. */
static void again_report(int again) {
 struct ub_ai_topic r={.h=t->h,.state={.actual=UB_AI_EXTERNAL,.active=t->h.rev},.route=1,.objects=UB_AI_PCM|UB_AI_AUTO_PCM,.again=(uint8_t)again};
 CHECK(request(UB_AUD_REPORT,&r));
}
/* apl_bdv asks for a file that fell silent: the topic says so while the restart is on the way. No other reason stays. */
static void again_says_why(void) {
 for (int k=0;k<2;k++) {
  open_world(NULL,0,0); verified(); CHECK(new_load(5));
  pick_named("one.flac",0); playing(9,2); PUMP_UNTIL(t->saved);
  uint32_t rev=t->h.rev;
  struct ub_ai_topic r={.h=t->h,.state={.actual=UB_AI_EXTERNAL,.active=rev,.reason=k?UB_AI_SETTING:UB_AI_STALLED},.route=1,.again=1};
  CHECK(request(UB_AUD_REPORT,&r));
  CHECK(t->h.rev==rev+1 && t->state.pending==UB_AI_PICK && t->state.reason==(k?UB_AI_OK:UB_AI_STALLED) && t->action==UB_AI_EDIT);
 }
}
static void again_reruns(void) {
 open_world(NULL,0,0); verified(); CHECK(new_load(5));
 pick_named("one.flac",0); playing(9,2); CHECK(named(9)); PUMP_UNTIL(t->saved);
 struct ub_ai_topic e={.h=t->h,.action=UB_AI_EDIT}; ub_bus_put32(e.edit.v,120);
 CHECK(request(UB_AUD_SET,&e)); playing(9,2); PUMP_UNTIL(t->saved);
 uint32_t rev=t->h.rev; uint64_t token=t->token;
 again_report(0); CHECK(t->h.rev==rev && !t->state.pending);
 again_report(1);
 CHECK(t->h.rev==rev+1 && t->state.pending==UB_AI_PICK && t->action==UB_AI_EDIT && !t->pcm && a->granted==1);
 CHECK(named(9) && t->token==token && ub_bus_get32(t->edit.v)==120);
 playing(9,2);
 CHECK(t->h.rev==rev+1 && t->state.active==rev+1 && !t->state.pending && named(9) && ub_bus_get32(t->edit.v)==120);
}
/* A chapter jump: the track is held but gives no sound yet. No edit is taken, no output decides anew and no route is believed. */
static void held_is_not_playing(void) {
 open_world(NULL,0,0); verified(); CHECK(new_load(5));
 pick_named("one.flac",0); playing(9,2); PUMP_UNTIL(t->saved);
 uint32_t rev=t->h.rev;
 struct ub_ai_topic r={.h=t->h,.state={.actual=UB_AI_UNKNOWN,.active=rev},.route=1,.again=1};
 CHECK(request(UB_AUD_REPORT,&r) && t->h.rev==rev && t->state.active==rev && !t->state.pending && t->route==2 && named(9));
 struct ub_ai_topic e={.h=t->h,.action=UB_AI_EDIT}; ub_bus_put32(e.edit.v,120);
 CHECK(!request(UB_AUD_SET,&e) && t->h.rev==rev && !t->state.pending);
 playing(9,2); CHECK(request(UB_AUD_SET,&e) && t->h.rev==rev+1);
}
/* The viewer's change is on the way: it wins, and the answer to it decides the outputs anew. */
static void again_pending(void) {
 open_world(NULL,0,0); verified(); CHECK(new_load(5));
 pick_named("one.flac",0); playing(9,2); PUMP_UNTIL(t->saved);
 struct ub_ai_topic e={.h=t->h,.action=UB_AI_EDIT}; ub_bus_put32(e.edit.v,120);
 CHECK(request(UB_AUD_SET,&e));
 uint32_t rev=t->h.rev;
 struct ub_ai_topic r={.h=t->h,.state={.actual=UB_AI_EXTERNAL,.active=rev-1,.pending=UB_AI_PICK},.route=2,.again=1};
 CHECK(request(UB_AUD_REPORT,&r) && t->h.rev==rev && t->state.pending==UB_AI_PICK);
 r.state=(struct ub_ai_status){.actual=UB_AI_DISC}; r.route=0;
 CHECK(request(UB_AUD_REPORT,&r) && t->h.rev==rev);                           /* nothing of ours plays */
}
/* PCM as the viewer's choice starts again for the new outputs too, and stays PCM. */
static void again_viewer_pcm(void) {
 open_world(NULL,0,0); verified(); CHECK(new_load(5));
 pick_named("one.flac",0); playing(9,2); PUMP_UNTIL(t->saved);
 struct ub_ai_topic e={.h=t->h,.action=UB_AI_EDIT,.pcm=1};
 CHECK(request(UB_AUD_SET,&e)); playing(9,1); PUMP_UNTIL(t->saved);
 uint32_t rev=t->h.rev;
 again_report(1); CHECK(t->h.rev==rev+1 && t->pcm==1 && t->state.pending==UB_AI_PICK);
 playing(9,1); again_report(0); CHECK(t->h.rev==rev+1 && t->pcm==1 && !t->state.pending);
}
/* Cuts in the sync file stay whatever Output says; Ignore drops them, Use brings them back. */
static void cuts_original_by_hand(void) {
 static const char cuts[]="ub820-sync 1\nat 0:00:00.000 offset +0.000\nat 0:01:00.000 offset +2.000\n";
 open_world(NULL,0,0); put("one.flac.sync",cuts,sizeof cuts-1);
 verified(); CHECK(new_load(5));
 pick_named("one.flac",0); playing_auto(UB_AI_AUTO_FILE);
 CHECK(t->edit.map[1]==2 && !t->edit.v[8]);
 for (int step=0;step<4;step++) {   /* PCM, Original, Ignore, Use */
  struct ub_ai_topic e={.h=t->h,.action=UB_AI_EDIT,.pcm=step==0};
  e.edit.v[8]=step==2?4:0;
  uint32_t rev=t->h.rev;
  CHECK(request(UB_AUD_SET,&e) && t->h.rev==rev+1 && t->pcm==(step==0) && t->edit.v[8]==(step==2?4:0) && t->edit.map[1]==2 && a->granted==1);
  if (step==2) playing(9,2);
  else playing_auto(step==0?0:UB_AI_AUTO_FILE);
  CHECK(t->state.reason==UB_AI_OK && t->edit.v[8]==(step==2?4:0) && t->edit.map[1]==2);
 }
}
/* PCM plays because of the place the original was asked from. The viewer goes elsewhere and chooses Original again: one
 * new start per choice, with track and settings. For cuts or for the outputs the same choice changes nothing. */
static void original_again(void) {
 static const char cuts[]="ub820-sync 1\nat 0:00:00.000 offset +0.000\nat 0:01:00.000 offset +2.000\n";
 for (int k=0;k<3;k++) {   /* the place, the sync file, the outputs */
  open_world(NULL,0,0); if (k==1) put("one.flac.sync",cuts,sizeof cuts-1);
  verified(); CHECK(new_load(5));
  pick_named("one.flac",0); playing_auto(k==2?0:UB_AI_AUTO_FILE);
  for (int again=0;again<2;again++) {
   struct ub_ai_topic e={.h=t->h,.action=UB_AI_EDIT,.pick=t->pick,.token=t->token};
   uint32_t rev=t->h.rev; uint64_t token=t->token;
   CHECK(request(UB_AUD_SET,&e) && t->h.rev==rev+!k && (t->state.pending==UB_AI_PICK)==!k && !t->pcm && t->token==token && t->edit.map[1]==(k==1?2:0));
   if (!k) { CHECK(t->action==UB_AI_EDIT); playing_auto(UB_AI_AUTO_FILE); CHECK(t->h.rev==rev+1 && !t->state.pending); }   /* still behind it */
  }
  if (k) continue;
  struct ub_ai_topic e={.h=t->h,.action=UB_AI_EDIT,.pick=t->pick,.token=t->token};
  CHECK(request(UB_AUD_SET,&e)); playing(9,2);                                  /* in front of it */
  e.h=t->h; e.pick=t->pick; uint32_t rev=t->h.rev;
  CHECK(t->route==2 && !(t->objects&UB_AI_AUTO_FILE) && request(UB_AUD_SET,&e) && t->h.rev==rev && !t->state.pending);
 }
}
/* A WAV with cuts plays through the decoder: the native route has none. */
static void wav_cuts_play(void) {
 static const char cuts[]="ub820-sync 1\nat 0:00:00.000 offset +0.000\nat 0:01:00.000 offset +2.000\n", offset[]="ub820-sync 1\nat 0:00:00.000 offset +0.500\n";
 static const uint8_t wav[50]={'R','I','F','F',42,0,0,0,'W','A','V','E','f','m','t',' ',16,0,0,0,1,0,2,0,
                               0x80,0xbb,0,0,0,0x65,4,0,6,0,24,0,'d','a','t','a',6,0,0,0};
 for (int k=0;k<2;k++) {
  open_world(NULL,0,0); put("one.wav",wav,sizeof wav); put("one.wav.sync",k?offset:cuts,(k?sizeof offset:sizeof cuts)-1);
  verified(); CHECK(new_load(5));
  struct ub_ai_topic p={.h=t->h,.action=UB_AI_PICK,.size=sizeof wav,.path=(const uint8_t *)"one.wav",.length=7};
  CHECK(request(UB_AUD_SET,&p)); settle_pick();
  CHECK(t->action==UB_AI_PICK && !a->wav_decoded && t->pcm==!k && t->edit.map[1]==2-k);
  if (k) continue;
  playing(9,1);
  struct ub_ai_topic e={.h=t->h,.action=UB_AI_EDIT}; ub_bus_put32(e.edit.v,120);   /* Sync, as the page sends it natively */
  CHECK(request(UB_AUD_SET,&e) && t->pcm==1);
 }
}
/* A 5.1 WAV plays through the decoder on every output, also one whose saved route is native. */
static void wav_six_recall(void) {
 static const uint8_t wav[62]={'R','I','F','F',54,0,0,0,'W','A','V','E','f','m','t',' ',16,0,0,0,1,0,6,0,
                               0x80,0xbb,0,0,0,0x2f,0x0d,0,18,0,24,0,'d','a','t','a',18,0,0,0};
 for (uint8_t route=1;route<3;route++) {
  open_world(NULL,0,0); put("one.wav",wav,sizeof wav); verified(); CHECK(new_load(5));
  struct ub_ai_topic p={.h=t->h,.action=UB_AI_PICK,.size=sizeof wav,.path=(const uint8_t *)"one.wav",.length=7};
  CHECK(request(UB_AUD_SET,&p)); settle_pick(); CHECK(t->pcm==1);
  playing(9,route); PUMP_UNTIL(t->saved);
  CHECK(new_load(6)); settle_pick();
  CHECK(t->action==UB_AI_RECALL && t->pcm==1 && t->route==1 && a->granted==1);
 }
}
/* A recall that has begun can be kept even while Sync delays its first sample. */
static void recall_keeps_nothing(void) {
 uint8_t m[2048];
 open_world(m,memory(m,UB_AM_AUTO,3,0),0);
 put(files[1][0],files[1][1],4);
 verified();
 CHECK(new_load(5));
 settle_pick();
 report((struct ub_ai_status){.actual=UB_AI_UNKNOWN,.active=1},0);   /* begun, no sound yet: its Sync delay */
 CHECK(!t->state.pending && t->h.rev == 1);
 struct ub_ai_topic p = {.h=t->h,.action=UB_AI_PICK,.size=4,.path=(const uint8_t *)files[1][0],.length=8};
 CHECK(request(UB_AUD_SET,&p));
 CHECK(a->previous && t->keep);
 settle_pick();
 struct ub_ai_topic r = {.h=t->h,.state={.actual=UB_AI_UNKNOWN,.active=t->h.rev,.reason=UB_AI_FORMAT},.keep=1};
 CHECK(request(UB_AUD_REPORT,&r));
 CHECK(live_is(0) && t->state.reason == UB_AI_FORMAT);
 /* A remembered raw file still pending over disc has no previous track. */
 open_world(NULL,0,0); put("one.mp3","abc",3); verified(); CHECK(new_load(5));
 pick_named("one.mp3",0); CHECK(!t->keep); playing(9,1); PUMP_UNTIL(t->saved);
 CHECK(new_load(6)); settle_pick();
 CHECK(t->action==UB_AI_RECALL && t->state.pending==UB_AI_PICK && !t->keep);
 r=(struct ub_ai_topic){.h=t->h,.state={.pending=UB_AI_PICK}};                  /* leaving the disc for it: not heard yet */
 CHECK(request(UB_AUD_REPORT,&r)); put("two.mp3","abc",3); pick_named("two.mp3",0); CHECK(!a->previous && !t->keep);
}
/* The disc plays and nothing of ours is on the way: the page must not show the old file's tracks. */
static void stale_list_after_disc(void) {
 open_world(NULL,0,0); verified(); CHECK(new_load(5));
 pick_named("one.flac",0); playing(9,2); CHECK(named(9));
 report((struct ub_ai_status){.actual=UB_AI_DISC,.pending=UB_AI_PICK},0);      /* a raw file still scanned: ours is coming */
 CHECK(t->tracks.n==1);
 report((struct ub_ai_status){.actual=UB_AI_DISC,.reason=UB_AI_DEPARTED},0);   /* AUDIO */
 CHECK(!t->tracks.n);
 pick_named("one.flac",9); playing(9,2); CHECK(named(9));
 struct ub_ai_status lost={.actual=UB_AI_DISC,.reason=UB_AI_LOST};
 report(lost,0);CHECK(!t->tracks.n && !snapshot().usb_lost);
 t->h.media++;audio_pass(a);CHECK(!snapshot().usb_lost);   /* a later attachment change */
 for(int early=0;early<2;early++){
  pick_named("one.flac",9);playing(9,2);
  CHECK(!rename(W "/sys/block/sda",W "/out"));PUMP_UNTIL(!t->h.media);CHECK(!t->h.media);
  if(!early){report(lost,0);CHECK(snapshot().usb_lost);}
  CHECK(!rename(W "/out",W "/sys/block/sda"));verified();
  report(lost,0);CHECK(snapshot().usb_lost);
 }
 pick_named("one.flac",9);report(lost,0);CHECK(!snapshot().usb_lost);
 pick_named("one.flac",9);t->h.media++;audio_pass(a);CHECK(snapshot().usb_lost);   /* replaced before REPORT */
 CHECK(new_load(6) && !a->interrupted);
}
/* The viewer chooses Ignore for a malformed .sync file, selects other tracks and picks the original
 * file again from FILES. If the .sync file is unchanged, playback starts without another prompt.
 * The remembered row binds Ignore to the companion digest. A different file or changed .sync still
 * triggers a refusal with the line number. RED recalls the remembered Ignore. */
static void ignore_remembered(void) {
 uint8_t m[2048];
 open_world(m,memory(m,0,3,0),0); put("two.flac","def",3); put("three.flac","ghi",3);
 put("two.flac.sync","ub820-sync 1\nbad",16); put("three.flac.sync","ub820-sync 1\nbad",16);
 verified(); CHECK(new_load(5)); PUMP_UNTIL(t->remembered);
 struct ub_ai_topic p={.h=t->h,.action=UB_AI_PICK,.size=3,.path=(const uint8_t *)"two.flac",.length=8};
 CHECK(request(UB_AUD_SET,&p)); settle_pick();
 CHECK(t->state.reason==UB_AI_SETTING && t->error_line==2);                  /* refused at line 2 */
 p.h=t->h; p.edit.v[8]=4;                                                     /* the viewer's Ignore */
 CHECK(request(UB_AUD_SET,&p)); settle_pick();
 CHECK(t->action==UB_AI_PICK && t->edit.v[8]==4);
 report((struct ub_ai_status){.actual=UB_AI_EXTERNAL,.active=t->h.rev},1);
 PUMP_UNTIL(t->saved && !a->mem.count); CHECK(t->saved);                      /* remembered with its Ignore */
 struct ub_ai_topic o={.h=t->h,.action=UB_AI_PICK,.size=3,.path=(const uint8_t *)"one.flac",.length=8};
 CHECK(request(UB_AUD_SET,&o)); settle_pick(); CHECK(t->action==UB_AI_PICK);  /* another file plays */
 report((struct ub_ai_status){.actual=UB_AI_EXTERNAL,.active=t->h.rev},1);
 PUMP_UNTIL(t->saved && !a->mem.count);
 p.h=t->h; p.edit.v[8]=0;                                                     /* a new FILES pick */
 CHECK(request(UB_AUD_SET,&p)); settle_pick();
 CHECK(t->action==UB_AI_PICK && t->edit.v[8]==4 && !t->state.reason && !snapshot().failed.length);
 report((struct ub_ai_status){.actual=UB_AI_EXTERNAL,.active=t->h.rev},1);
 PUMP_UNTIL(t->saved && !a->mem.count);
 struct ub_ai_topic q={.h=t->h,.action=UB_AI_PICK,.size=3,.path=(const uint8_t *)"three.flac",.length=10};
 CHECK(request(UB_AUD_SET,&q)); settle_pick();                               /* another file, the same .sync bytes */
 CHECK(t->state.reason==UB_AI_SETTING && t->error_line==2 && !t->edit.v[8]);
 put("two.flac.sync","ub820-sync 1\nworse",18);
 p.h=t->h; CHECK(request(UB_AUD_SET,&p)); settle_pick();                     /* the same file, a changed .sync */
 CHECK(t->state.reason==UB_AI_SETTING && t->error_line==2 && !t->edit.v[8]);
 put("two.flac.sync","ub820-sync 1\nbad",16);
 struct ub_ai_topic off={.h=t->h,.action=UB_AI_OFF};                         /* Off, the disc plays */
 CHECK(request(UB_AUD_SET,&off));
 report((struct ub_ai_status){.actual=UB_AI_DISC},0);
 PUMP_UNTIL(t->remembered);
 struct ub_ai_topic red={.h=t->h,.action=UB_AI_RECALL};
 CHECK(snapshot().view.length==8 && !memcmp(snapshot().view.path,"two.flac",8));
 CHECK(request(UB_AUD_SET,&red)); settle_pick();                             /* RED: the remembered Ignore */
 CHECK(t->action==UB_AI_RECALL && t->edit.v[8]==4 && !t->state.reason && !memcmp(t->path,"two.flac",8));
}
int main(int argc, char **argv) {
 char path[512];
 (void)argc;
 setvbuf(stdout,0,_IONBF,0);
 signal(SIGPIPE,SIG_IGN);
 snprintf(path,sizeof path,"%s",argv[0]);
 { char *s = strrchr(path,'/'); snprintf(s ? s+1 : path,sizeof path-(size_t)(s ? s+1-path : 0),"store_fake_ufs"); }
 FILE *f = fopen(path,"rb");
 if (!f) { printf("audio_memory_test: no fake tool at %s\n",path); return 1; }
 fseek(f,0,SEEK_END); tool_n = ftell(f); fseek(f,0,SEEK_SET);
 tool = malloc((size_t)tool_n);
 if (!tool || fread(tool,1,(size_t)tool_n,f) != (size_t)tool_n) return 1;
 fclose(f);
 ub_store_root = W;
 unlink(UB_LOG_FILE); ub_log_open();
 UB_CASE(0,module_off);
 UB_CASE(0,view_first);
 UB_CASE(0,report_first);
 UB_CASE(0,changed_identity);
 UB_CASE(0,malformed_base);
 UB_CASE(0,pending_flush);
 UB_CASE(0,save_off_forget);
 UB_CASE(0,departure);
 UB_CASE(0,eviction);
 UB_CASE(0,remembered_view);
 UB_CASE(0,multi_recall);
 UB_CASE(0,full_off);
 UB_CASE(0,empty_file);
 UB_CASE(0,view_keeps_live);
 UB_CASE(0,view_sequences);
 UB_CASE(0,files_pick_after_change);
 UB_CASE(0,set_actions);
 UB_CASE(0,pcm_remembered);
 UB_CASE(0,pick_settings_explicit);
 UB_CASE(0,token_settings);
 UB_CASE(0,memory_description);
 UB_CASE(0,settings_reset);
 UB_CASE(0,failed_sync_pick);
 UB_CASE(0,old_view);
 UB_CASE(0,recall_keeps_description);
 UB_CASE(0,ignore_remembered);
 UB_CASE(0,repick_keeps_track); UB_CASE(0,memory_route_auto); UB_CASE(0,cuts_original_by_hand); UB_CASE(0,original_again);
 UB_CASE(0,held_is_not_playing); UB_CASE(0,again_reruns); UB_CASE(0,again_says_why); UB_CASE(0,again_pending); UB_CASE(0,again_viewer_pcm);
 UB_CASE(0,wav_cuts_play); UB_CASE(0,wav_six_recall); UB_CASE(0,recall_keeps_nothing); UB_CASE(0,stale_list_after_disc);
 ub_engage_bus_close();
 if (ub_case_finish() || failures) return 1;
 puts("audio_memory_test passed");
 return 0;
}
