/* The user fonts' owner in engage (features/subtitles/helper/user_fonts.h), with Helper, host only, inside the real
 * subtitles module on subtitle_startup_test's fixture: engage's store faked by engage_fakes.h (jobs recorded, their
 * events handed over by the test as the loop would, inside the store drain), the bus blobs real (platform/bus/blob.c
 * in the job's private /tmp), the checker scripted through the owner's process table (launch, wait, kill, the clock):
 * a launched "checker" hashes the font it was given and writes its record now or never, and ends when the test says.
 * read() and unlink() are wrapped: engage never reads a staged font, and no handler unlinks.
 *   T1 start (sweep, refusals)  T2 once per media_gen  T3 states  T4 filter, order, no font read  T5 listing retries
 *   T6 packing, pipelining  T7 renames inside the handler  T8 OK, SAME_AS  T9 checker failures  T10 retirement in
 *   every phase  T11 deadline  T12 rows only for the current gen  T13 no file left  T14 a failed put keeps the ref
 *   T15 the old ref dropped  T16 restart during a check  T17 handlers record only  T18 per-op classes  T19 the same
 *   font on another stick  T20 an empty stick after one with fonts  T21 the library at start  T22 zero-run receipts
 *   T23 a retired child reaped in IDLE  T24 retirement zeroes the ref  T25 SAME_AS backwards  W1 a fonts-only change
 *   keeps the look's generation  E1-E5 diagnostics (log lines with times, FreeType's memory, overdue, the
 *   dump)  T5b a listing's backoff ends with its attachment  T1b the checker's limits (one process)  E6 the log's file
 *   names display-safe  R1 a refresh keeps unchanged fonts, checks new and resized ones, drops removed ones, the rows
 *   shown meanwhile; the module's FONTS_REFRESH action  R2 a refresh during a scan waits for it; a failed attachment
 *   scanned again; nothing scanned yet: no extra listing
 * UB820_TEST_CASE: comma-separated case names (empty: all); "T" names every case before R1 (they share one run). */
#define main subtitle_startup_main
#include "tests/features/subtitles/subtitle_startup_test.c"
#undef main
#include "platform/bus/blob.h"
#include "platform/bus/frame.h"   /* the dump writer (E5) */
#include <dirent.h>

struct ub_module *const ub_modules[] = {&ub_module_external_subtitles, 0};
/* the module's bus answers are other tests'; none is reached here */
struct ub_bus_call;
const struct ub_bus_op *ub_bus_call_op(const struct ub_bus_call *c) { (void)c; abort(); }
const struct ub_bus_peer *ub_bus_call_peer(const struct ub_bus_call *c) { (void)c; abort(); }
const uint8_t *ub_bus_call_body(const struct ub_bus_call *c, uint16_t *len) { (void)c; (void)len; abort(); }
int ub_bus_done(struct ub_bus_call *c, int32_t r, const void *b, uint16_t l) { (void)c; (void)r; (void)b; (void)l; abort(); }
struct ub_bus_ref ub_bus_call_pending(const struct ub_bus_call *c) { struct ub_bus_ref r; (void)c; memset(&r, 0, sizeof r); return r; }
int ub_bus_defer(struct ub_bus_call *c, uint32_t ms, struct ub_bus_ref *ref) { (void)c; (void)ms; (void)ref; abort(); }
int ub_bus_busy(struct ub_bus_call *c, uint32_t r) { (void)c; (void)r; abort(); }
int ub_bus_refuse(struct ub_bus_call *c, int32_t r) { (void)c; (void)r; abort(); }
int ub_bus_answer(struct ub_bus_call *c, int32_t r, uint32_t a, const void *b, uint16_t l) { (void)c; (void)r; (void)a; (void)b; (void)l; abort(); }

static int fails;
#define CHECK(c) do { if (!(c)) { fails++; printf("FAIL %s:%d [%s] %s\n", __FILE__, __LINE__, tcase, #c); } } while (0)
static const char *tcase = "";

/* ---- wrapped calls: no font read by engage, no unlink in a handler ---- */
ssize_t __real_read(int fd, void *b, size_t n);
int __real_unlink(const char *p);
static int font_reads, handler_unlinks;
ssize_t __wrap_read(int fd, void *b, size_t n) {
 char link[64], path[256];
 ssize_t k;
 snprintf(link, sizeof link, "/proc/self/fd/%d", fd);
 if ((k = readlink(link, path, sizeof path - 1)) > 0) { path[k] = 0; if (strstr(path, "/.ub820_fonts/new.") || strstr(path, "/.ub820_fonts/fake")) font_reads++; }
 return __real_read(fd, b, n);
}
int __wrap_unlink(const char *p) { if (fx.in_store_event) handler_unlinks++; return __real_unlink(p); }

/* ---- the clock and the scripted checker ---- */
static unsigned long long clock_ms = 1000000;
static unsigned long long t_now(void) { return clock_ms; }
enum { CK_RUN = 0, CK_EXIT0, CK_EXIT70, CK_KILLED };
static struct { pid_t pid; int state; int record; uint8_t verdict; int bad_ino; } ck[64];
static unsigned nck, kills, launches_fail;
static int kill_defers;                   /* a killed child that has not ended yet */
static int root_ok = 1;
static int script_record = 1;            /* the next launch writes a record */
static uint8_t script_verdict = UB_FC_OK;
static int script_bad_ino;
static uint32_t script_ft = 123456;      /* the record's FreeType memory */
static int script_late;                  /* the next read receipt says overdue */
static pid_t t_launch(int font, int report, char *const argv[]) {
 struct ub_fc_record rec; uint8_t b[UB_FC_RECORD_BYTES]; struct stat st; struct ub_sha256 s; char hex[65];
 uint8_t buf[4096]; ssize_t n; unsigned seq = 0, k = 0;
 CHECK(!fx.in_store_event);
 if (launches_fail) { launches_fail--; return -1; }
 CHECK(!strcmp(argv[1], "v1") && sscanf(argv[4], "%u", &seq) == 1 && sscanf(argv[5], "%u", &k) == 1);
 memset(&rec, 0, sizeof rec);
 CHECK(!fstat(font, &st));
 ub_sha256_init(&s);
 while ((n = pread(font, buf, sizeof buf, (off_t)rec.bytes)) > 0) { ub_sha256_feed(&s, buf, (size_t)n); rec.bytes += (uint32_t)n; }   /* the child's read, not engage's */
 ub_sha256_end(&s, hex);
 for (unsigned i = 0; i < 32; i++) { unsigned v; sscanf(hex + 2 * i, "%2x", &v); rec.sha256[i] = (uint8_t)v; }
 rec.k = (uint8_t)k; rec.seq = seq; rec.verdict = script_verdict; rec.ft_used = script_ft; rec.ino_lo = (uint32_t)st.st_ino + (script_bad_ino ? 1u : 0u); rec.dev_lo = (uint32_t)st.st_dev;
 ub_font_ascii_put(rec.family, sizeof rec.family, "Fam"); ub_font_ascii_put(rec.style, sizeof rec.style, "Bold");
 ub_fc_record_put(b, &rec);
 if (script_record) CHECK(write(report, b, sizeof b) == (ssize_t)sizeof b);
 ck[nck].pid = (pid_t)(5000 + nck); ck[nck].state = CK_RUN;
 return ck[nck++].pid;
}
static int ck_find(pid_t p) { for (unsigned i = 0; i < nck; i++) if (ck[i].pid == p) return (int)i; return -1; }
static pid_t t_wait(pid_t p, int *status) {
 int i = ck_find(p);
 CHECK(!fx.in_store_event);
 if (i < 0) { errno = ECHILD; return -1; }
 if (ck[i].state == CK_RUN) return 0;
 *status = ck[i].state == CK_EXIT0 ? 0 : ck[i].state == CK_EXIT70 ? 70 << 8 : SIGKILL;
 ck[i].pid = -1;
 return p;
}
static int t_kill(pid_t p) { int i = ck_find(p); CHECK(!fx.in_store_event); kills++; if (i >= 0 && !kill_defers) ck[i].state = CK_KILLED; return 0; }
static int t_root(void) { return root_ok; }
static const struct uf_os t_os = {t_launch, t_wait, t_kill, t_root, t_now};
static void ck_end(int state) { for (unsigned i = 0; i < nck; i++) if (ck[i].pid > 0 && ck[i].state == CK_RUN) ck[i].state = state; }

/* ---- the stick ---- */
struct sfile { const char *name; uint32_t size; uint8_t kind; char fill; };   /* fill: the bytes' letter (same letter: same font) */
static struct sfile stick_files[80];
static unsigned nstick;
static void stick(uint8_t state, uint32_t gen) { fx.status.media_state = state; fx.status.media_gen = gen; }
static void files(const struct sfile *f, unsigned n) { memcpy(stick_files, f, n * sizeof *f); nstick = n; }
static const struct sfile *file_of(const char *leaf) { for (unsigned i = 0; i < nstick; i++) if (!strcmp(stick_files[i].name, leaf)) return &stick_files[i]; return 0; }
static void put_file(const char *path, uint32_t size, char fill) {
 int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
 char b[4096]; memset(b, fill, sizeof b);
 CHECK(fd >= 0);
 for (uint32_t done = 0; done < size;) { uint32_t k = size - done < sizeof b ? size - done : (uint32_t)sizeof b; CHECK(write(fd, b, k) == (ssize_t)k); done += k; }
 close(fd);
}
static void sh(const char *cmd) { CHECK(system(cmd) == 0); }
static struct fx_job *newest(int op) {
 for (unsigned i = fx.job_count; i-- > 0;) if (!fx.jobs[i].done && fx.jobs[i].spec.ops[0].op == op) return &fx.jobs[i];
 return 0;
}
/* the listing job done on generation gen, the store's output written first */
static void list_done(uint32_t gen) {
 static uint8_t b[UB_UFS_LIST_BYTES_MAX];
 struct fx_job *j = newest(UB_UFS_OP_LIST);
 struct ub_ufs_list_hdr h; uint8_t cls = UB_UFS_DONE; struct ub_store_result r;
 unsigned n = nstick < UB_UFS_LIST_MAX ? nstick : UB_UFS_LIST_MAX;
 CHECK(j != 0); if (!j) return;
 memset(&h, 0, sizeof h); h.count = (uint16_t)n; h.seen = nstick; h.truncated = nstick > n;
 ub_ufs_list_put_header(b, &h);
 for (unsigned i = 0; i < n; i++) {
  struct ub_ufs_list_entry e; memset(&e, 0, sizeof e);
  e.kind = stick_files[i].kind ? stick_files[i].kind : UB_UFS_LK_FILE; e.size = e.kind == UB_UFS_LK_FILE ? stick_files[i].size : 0;
  e.name_len = (uint16_t)strlen(stick_files[i].name); memcpy(e.name, stick_files[i].name, e.name_len);
  ub_ufs_list_put_entry(b + UB_UFS_LIST_HDR + UB_UFS_LIST_ENTRY * i, &e);
 }
 { int fd = open(j->ram[0], O_WRONLY | O_CREAT | O_TRUNC, 0600); CHECK(fd >= 0 && write(fd, b, UB_UFS_LIST_HDR + UB_UFS_LIST_ENTRY * n) > 0); close(fd); }
 r = fx_result(UB_STORE_C_DURABLE, 0, gen, &cls, 1, 0, 0);
 fx_event(j, UB_STORE_EV_JOB_DONE, &r);
 (void)__real_unlink(j->ram[0]);   /* the store deletes its outputs at the next ub_store_next */
}
static void list_fail(uint32_t gen) {
 struct fx_job *j = newest(UB_UFS_OP_LIST); uint8_t cls = UB_UFS_FAILED; struct ub_store_result r = fx_result(UB_STORE_C_FAILED, 0, gen, &cls, 1, 0, 0);
 CHECK(j != 0); if (j) fx_event(j, UB_STORE_EV_JOB_DONE, &r);
}
/* the newest read job done with these classes (0xff: DONE with the file's bytes) on gen */
static unsigned reads_done(uint32_t gen, const uint8_t *cls_in) {
 struct fx_job *j = newest(UB_UFS_OP_READ); uint8_t cls[UB_UFS_OPS_MAX]; struct ub_store_result r;
 unsigned n;
 if (!j) return 0;
 n = j->spec.op_count;
 for (unsigned k = 0; k < n; k++) {
  const struct sfile *f = file_of(j->stick[k] + sizeof UF_STICK_DIR);
  cls[k] = cls_in ? cls_in[k] : UB_UFS_DONE;
  CHECK(f != 0);
  if (f && cls[k] == UB_UFS_DONE) put_file(j->ram[k], f->size, f->fill);
 }
 r = fx_result(UB_STORE_C_DURABLE, 0, gen, cls, n, 0, 0); r.late = (uint8_t)script_late;
 fx_event(j, UB_STORE_EV_JOB_DONE, &r);
 for (unsigned k = 0; k < n; k++) (void)__real_unlink(j->ram[k]);
 return n;
}
static void zero_run(void) {
 struct fx_job *j = newest(UB_UFS_OP_READ); struct ub_store_result r;
 memset(&r, 0, sizeof r); memset(r.op_class, 0xff, sizeof r.op_class); r.cls = UB_STORE_C_NOT_RUN; r.reason = UB_STORE_W_LATE;
 CHECK(j != 0); if (j) fx_event(j, UB_STORE_EV_JOB_DONE, &r);
}
static void step(void) { uf_step(); }
static void tick(unsigned ms) { clock_ms += ms; uf_step(); }
/* run the scan to its end: every read done, every check passed (exit 0), as many steps as it takes */
static void run_scan(uint32_t gen) {
 for (unsigned guard = 0; guard < 400 && uf.phase != UF_DONE && uf.phase != UF_FAILED; guard++) {
  if (uf.phase == UF_LISTING && newest(UB_UFS_OP_LIST)) list_done(gen);
  else if (newest(UB_UFS_OP_READ)) reads_done(gen, 0);
  ck_end(CK_EXIT0);
  tick(100);
 }
}
static int exists(const char *name) { char p[256]; struct stat st; snprintf(p, sizeof p, "%s/%s", UF_DIR, name); return !lstat(p, &st); }
static unsigned dir_count(const char *prefix) {
 DIR *d = opendir(UF_DIR); struct dirent *e; unsigned n = 0;
 if (!d) return 0;
 while ((e = readdir(d))) if (strncmp(e->d_name, ".", 1) && !strncmp(e->d_name, prefix, strlen(prefix))) n++;
 closedir(d); return n;
}
static unsigned hex_files(void) {
 DIR *d = opendir(UF_DIR); struct dirent *e; unsigned n = 0;
 if (!d) return 0;
 while ((e = readdir(d))) if (strlen(e->d_name) == 16 && ub_font_id_ok(e->d_name)) n++;
 closedir(d); return n;
}
/* only the owner's fixed names and the installed fonts: no staging, report or listing left */
static void no_leftovers(void) { CHECK(!dir_count("new.") && !dir_count("report.") && !dir_count("list.")); }
static struct ub_bus_peer self;
static int index_get(uint8_t *b, struct ub_font_index_hdr *h) {   /* the published index, read as the room reads it */
 int32_t n;
 if (ub_bus_blob_none(&uf.index.ref)) return -1;
 n = ub_bus_blob_get(&self, &uf.index.ref, b, UB_FONT_INDEX_MAX);
 return n > 0 && !ub_font_index_get(b, (uint32_t)n, h) ? 0 : -1;
}
static uint8_t row_why(const char *leaf) { for (unsigned i = 0; i < uf.nrows; i++) if (!strcmp(uf.row[i].leaf, leaf)) return uf.row[i].why; return 0xee; }

static void world(void) {
 fx_reset();
 sh("rm -rf /tmp/.ub820_fonts /tmp/.ub820_text /tmp/.ub820/store/job && mkdir -p /tmp/.ub820/store/job /tmp/.ub820_text");
 put_file("/tmp/.ub820_text/libubsubtext-test.so", 1, 'L');   /* the engine library published (the fixture's 1 byte) */
 memset(ck, 0, sizeof ck); nck = kills = launches_fail = 0; kill_defers = 0; root_ok = 1; script_record = 1; script_verdict = UB_FC_OK; script_bad_ino = 0;
 font_reads = handler_unlinks = 0;
 if (!ub_bus_blob_none(&uf.index.ref)) ub_bus_blob_drop(&uf.index.ref);
 memset(&uf.index.ref, 0, sizeof uf.index.ref);
 uf_test_os(&t_os); uf_start();
 stick(UB_STORE_M_READABLE, 0);
}
static const struct sfile F3[] = {{"a.ttf", 1000, 0, 'a'}, {"b.otf", 2000, 0, 'b'}, {"c.ttf", 3000, 0, 'c'}};
/* the runner's case filter (UB820_TEST_CASE, comma-separated; unset or empty: every case) */
static int wanted(const char *name) {
 const char *f = getenv("UB820_TEST_CASE"); size_t n = strlen(name);
 if (!f || !*f) return 1;
 for (const char *q = f; *q;) {
  const char *e = strchr(q, ','); size_t k = e ? (size_t)(e - q) : strlen(q);
  if (k == n && !strncmp(q, name, n)) return 1;
  if (!e) break;
  q = e + 1;
 }
 return 0;
}

int main(void) {
 mkdir(UB_BUS_ROOT, 0700); mkdir(UB_BUS_BLOB_DIR, 0700);   /* the bus's blob directory (the index is a blob) */
 { uint64_t b = 0; assert(!ub_bus_proc_birth((uint32_t)getpid(), &b)); self.pid = (uint32_t)getpid(); self.birth = b; self.role = UB_BUS_ROLE_DISPSRV; }
 style_start();   /* the topic's epoch; uf_start ran inside with the real table: run again below with the test's */
 if (wanted("T")) {

 /* T1: start sweeps an earlier engage's files; a directory that is not engage's private one is refused untouched */
 tcase = "T1";
 sh("rm -rf /tmp/.ub820_fonts && mkdir -m 700 /tmp/.ub820_fonts && mkdir -m 500 /tmp/.ub820_fonts/jail && touch /tmp/.ub820_fonts/0123456789abcdef /tmp/.ub820_fonts/new.1.2.3 /tmp/.ub820_fonts/report.1.2.3 /tmp/.ub820_fonts/list.1.2 /tmp/.ub820_fonts/check");
 uf_test_os(&t_os); uf_start();
 CHECK(uf.started && !uf.unavailable && exists("check") && exists("jail") && !exists("0123456789abcdef") && !exists("new.1.2.3") && !exists("report.1.2.3") && !exists("list.1.2"));
 sh("rm -rf /tmp/.ub820_fonts && mkdir -m 755 /tmp/.ub820_fonts && touch /tmp/.ub820_fonts/keep");
 uf_start(); CHECK(uf.unavailable && !uf.started && exists("keep"));
 { uint8_t b[UB_FONT_INDEX_MAX]; struct ub_font_index_hdr h; unsigned jobs = fx.job_count; stick(UB_STORE_M_READABLE, 2); step();
  CHECK(!index_get(b, &h) && h.state == UB_FS_UNAVAILABLE && !h.count && fx.job_count == jobs && exists("keep")); }
 sh("rm -rf /tmp/.ub820_fonts && touch /tmp/.ub820_fonts");
 uf_start(); CHECK(uf.unavailable);
 sh("rm -rf /tmp/.ub820_fonts"); root_ok = 0; uf_start(); CHECK(uf.unavailable); root_ok = 1;

 /* T2, T3, W1: states; one scan per media_gen, in READABLE and in VERIFIED; a fonts-only change keeps the look's generation */
 tcase = "T3";
 world();
 { uint8_t b[UB_FONT_INDEX_MAX]; struct ub_font_index_hdr h;
  stick(UB_STORE_M_NONE, 0); step(); CHECK(!index_get(b, &h) && h.state == UB_FS_NO_STICK && !fx.job_count);
  sh("rm -f /tmp/.ub820_text/libubsubtext-test.so"); stick(UB_STORE_M_READABLE, 3); step();
  CHECK(!index_get(b, &h) && h.state == UB_FS_NO_ENGINE && !fx.job_count);
  put_file("/tmp/.ub820_text/libubsubtext-test.so", 1, 'L');
  tcase = "W1";
  { uint32_t g = style_generation; unsigned pubs = fx.publishes; step(); CHECK(style_generation == g && fx.publishes > pubs && !index_get(b, &h) && h.state == UB_FS_READING); }
  tcase = "T2";
  files(F3, 3); CHECK(newest(UB_UFS_OP_LIST) && !strcmp(newest(UB_UFS_OP_LIST)->stick[0], "/mnt/usb/sub/fonts"));
  run_scan(3); CHECK(uf.phase == UF_DONE && uf.done_gen == 3 && hex_files() == 3);
  { unsigned jobs = fx.job_count; stick(UB_STORE_M_VERIFIED, 3); tick(1000); tick(1000); CHECK(fx.job_count == jobs); }   /* READABLE -> VERIFIED: the same attachment */
  CHECK(!index_get(b, &h) && h.state == UB_FS_DONE && h.count == 3);
  stick(UB_STORE_M_VERIFIED, 4); tick(1000); CHECK(uf.phase == UF_LISTING && newest(UB_UFS_OP_LIST));   /* another attachment */
 }

 /* T4: filter and order; engage reads no font */
 tcase = "T4";
 world(); stick(UB_STORE_M_READABLE, 5);
 { static struct sfile f[40]; unsigned n = 0; static char names[24][8];
  f[n++] = (struct sfile){"._x.ttf", 100, 0, 'x'}; f[n++] = (struct sfile){"z.TTF", 100, 0, 'z'}; f[n++] = (struct sfile){"a.otf", 100, 0, 'a'};
  f[n++] = (struct sfile){"c.ttc", 100, 0, 'c'}; f[n++] = (struct sfile){"d.woff2", 100, 0, 'd'}; f[n++] = (struct sfile){"e.ttf", 0, 0, 'e'};
  f[n++] = (struct sfile){"f.ttf", 17u << 20, 0, 'f'}; f[n++] = (struct sfile){"g.ttf", 0, UB_UFS_LK_OTHER, 'g'}; f[n++] = (struct sfile){"h", 0, UB_UFS_LK_DIR, 'h'};
  f[n++] = (struct sfile){"notes.txt", 10, 0, 'n'}; f[n++] = (struct sfile){"b\x01.ttf", 100, 0, 'b'};
  f[n++] = (struct sfile){"m1.ttf", 15u << 20, 0, 'M'}; f[n++] = (struct sfile){"m2.ttf", 15u << 20, 0, 'N'}; f[n++] = (struct sfile){"m3.ttf", 3u << 20, 0, 'O'};
  for (unsigned i = 0; i < 14; i++) { snprintf(names[i], sizeof names[i], "s%02u.ttf", i); f[n++] = (struct sfile){names[i], 10, 0, (char)('A' + i)}; }
  files(f, n); step(); list_done(5); step();
  CHECK(uf.phase == UF_READING);
  CHECK(row_why("._x.ttf") == 0xee && row_why("h") == 0xee && row_why("notes.txt") == 0xee);   /* skipped silently */
  CHECK(row_why("z.TTF") == UB_FW_TOO_MANY && row_why("a.otf") == UB_FW_PENDING && row_why("c.ttc") == UB_FW_COLLECTION);   /* .TTF: a row */
  CHECK(row_why("d.woff2") == UB_FW_WEBFONT && row_why("e.ttf") == UB_FW_EMPTY && row_why("f.ttf") == UB_FW_TOO_LARGE);
  CHECK(row_why("g.ttf") == UB_FW_UNREADABLE && row_why("b\x01.ttf") == UB_FW_NAME);
  CHECK(row_why("m1.ttf") == UB_FW_PENDING && row_why("m2.ttf") == UB_FW_PENDING && row_why("m3.ttf") == UB_FW_OVER_BUDGET);   /* 30 MiB, then 33 */
  CHECK(row_why("s12.ttf") == UB_FW_PENDING && row_why("s13.ttf") == UB_FW_TOO_MANY);   /* a, m1, m2, s00..s12: 16 candidates */
  CHECK(!strcmp(uf.row[0].leaf, "a.otf") && !strcmp(uf.row[1].leaf, "b\x01.ttf") && !strcmp(uf.row[uf.nrows - 1].leaf, "z.TTF"));   /* byte order */
  run_scan(5); CHECK(uf.phase == UF_DONE && !font_reads);
 }

 /* T5: the listing retried 5, 15, 60, 60 s, then FAILED for this generation only */
 tcase = "T5";
 world(); files(F3, 3); stick(UB_STORE_M_READABLE, 6); step();
 { static const unsigned d[4] = {5, 15, 60, 60}; uint8_t b[UB_FONT_INDEX_MAX]; struct ub_font_index_hdr h;
  for (unsigned a = 0; a < 5; a++) {
   unsigned jobs = fx.job_count;
   list_fail(6); step();
   if (a == 4) break;
   tick(d[a] * 1000u - 200u); CHECK(fx.job_count == jobs);   /* not before its time */
   tick(300); CHECK(fx.job_count == jobs + 1u);
  }
  CHECK(uf.phase == UF_FAILED && uf.failed_gen == 6 && !index_get(b, &h) && h.state == UB_FS_FAILED);
  { unsigned jobs = fx.job_count; tick(120000); CHECK(fx.job_count == jobs); }
  stick(UB_STORE_M_READABLE, 7); tick(1000); CHECK(uf.phase == UF_LISTING);   /* the next attachment scans again */
 }

 /* T5b: a listing's backoff belongs to its attachment: stick A's listing failed three times (next try in 60 s); stick
  * B is listed at the next step */
 tcase = "T5b";
 world(); files(F3, 3); stick(UB_STORE_M_READABLE, 40); step();
 list_fail(40); step(); tick(5000); list_fail(40); step(); tick(15000); list_fail(40); step();
 CHECK(uf.attempts == 3 && uf.phase == UF_IDLE);
 { unsigned jobs = fx.job_count; stick(UB_STORE_M_READABLE, 41); tick(1000); CHECK(uf.phase == UF_LISTING && fx.job_count == jobs + 1u && uf.attempts == 0); }

 /* T6: batches of at most 4 files and 16 MiB listed; the next batch only once the previous one is checked */
 tcase = "T6";
 world(); stick(UB_STORE_M_READABLE, 8);
 { static const struct sfile f[] = {{"a.ttf", 6u << 20, 0, 'a'}, {"b.ttf", 6u << 20, 0, 'b'}, {"c.ttf", 6u << 20, 0, 'c'}, {"d.ttf", 1, 0, 'd'},
                                    {"e.ttf", 1, 0, 'e'}, {"f.ttf", 1, 0, 'f'}, {"g.ttf", 1, 0, 'g'}, {"h.ttf", 1, 0, 'h'}};
  struct fx_job *j;
  files(f, 8); step(); list_done(8); step();
  j = newest(UB_UFS_OP_READ); CHECK(j && j->spec.op_count == 2);   /* 12 MiB; a third 6 MiB file would pass 16 */
  reads_done(8, 0); step(); CHECK(uf.child.pid && !newest(UB_UFS_OP_READ));   /* checking; no read meanwhile */
  ck_end(CK_EXIT0); step(); CHECK(!newest(UB_UFS_OP_READ));                  /* one staged left */
  ck_end(CK_EXIT0); step(); step();
  j = newest(UB_UFS_OP_READ); CHECK(j && j->spec.op_count == 4);   /* c (6 MiB), d, e, f */
  run_scan(8); CHECK(uf.phase == UF_DONE && hex_files() == 8);
 }

 /* T7, T17: the handler renames the store's outputs (gone after it) and does nothing else */
 tcase = "T7";
 world(); files(F3, 3); stick(UB_STORE_M_READABLE, 9); step();
 { unsigned jobs = fx.job_count;
  list_done(9); CHECK(dir_count("list.") == 1 && fx.job_count == jobs && !handler_unlinks && !nck);
  step(); reads_done(9, 0); CHECK(dir_count("new.") == 3 && fx.job_count == jobs + 1u && !handler_unlinks && !nck);
  tcase = "T17"; CHECK(!handler_unlinks && !kills);
 }

 /* T8: OK installs <hex>; a second file of this scan with the same bytes is SAME_AS */
 tcase = "T8";
 world(); stick(UB_STORE_M_READABLE, 10);
 { static const struct sfile f[] = {{"a.ttf", 500, 0, 'q'}, {"b.ttf", 500, 0, 'q'}, {"c.ttf", 700, 0, 'r'}};
  uint8_t b[UB_FONT_INDEX_MAX]; struct ub_font_index_hdr h; struct ub_font_row r;
  files(f, 3); step(); run_scan(10);
  CHECK(row_why("a.ttf") == UB_FW_OK && row_why("b.ttf") == UB_FW_SAME_AS && row_why("c.ttf") == UB_FW_OK && hex_files() == 2);
  CHECK(!index_get(b, &h) && h.count == 3);
  ub_font_index_row(b, 1, &r); CHECK(r.why == UB_FW_SAME_AS && r.same_as == 0 && !strcmp(r.name, "Fam Bold"));
  ub_font_index_row(b, 0, &r); CHECK(r.why == UB_FW_OK && !strcmp(r.file, "a.ttf"));
  no_leftovers();
 }

 /* T9: a crash, a kill, no record, an exit without a record, another file's record: CHECK_FAILED; the next font in a new child */
 tcase = "T9";
 world(); stick(UB_STORE_M_READABLE, 11);
 { static const struct sfile f[] = {{"a.ttf", 10, 0, 'a'}, {"b.ttf", 10, 0, 'b'}, {"c.ttf", 10, 0, 'c'}, {"d.ttf", 10, 0, 'd'}};
  files(f, 4); step(); list_done(11); step(); reads_done(11, 0); step();
  CHECK(nck == 1); ck_end(CK_EXIT70); step();
  CHECK(row_why("a.ttf") == UB_FW_CHECK_FAILED && nck == 2);
  script_record = 0; ck_end(CK_EXIT0); step(); script_record = 1;   /* b launched with a record; now c without */
  CHECK(row_why("b.ttf") == UB_FW_OK && nck == 3);
  ck_end(CK_EXIT0); step();
  CHECK(row_why("c.ttf") == UB_FW_CHECK_FAILED && nck == 4);
  ck_end(CK_KILLED); step();
  CHECK(row_why("d.ttf") == UB_FW_CHECK_FAILED && uf.phase == UF_DONE && hex_files() == 1);
  no_leftovers();
  /* a record for another inode (not the staged file it was given) */
  world(); stick(UB_STORE_M_READABLE, 12); files(f, 1); step(); list_done(12); step(); reads_done(12, 0);
  script_bad_ino = 1; step(); script_bad_ino = 0; ck_end(CK_EXIT0); step();
  CHECK(row_why("a.ttf") == UB_FW_CHECK_FAILED);
 }

 /* T10, T13: the attachment gone in every phase: late events ignored, files gone, the child killed, the set dropped */
 tcase = "T10";
 for (unsigned phase = 0; phase < 5; phase++) {
  struct fx_job *late = 0;
  world(); files(F3, 3); stick(UB_STORE_M_READABLE, 20); step();
  if (phase == 0) late = newest(UB_UFS_OP_LIST);                                         /* LISTING */
  if (phase >= 1 && phase < 4) { list_done(20); step(); }
  if (phase == 1) late = newest(UB_UFS_OP_READ);                                         /* READING */
  if (phase == 2) { reads_done(20, 0); step(); CHECK(uf.child.pid); }                   /* CHECKING */
  if (phase == 3) run_scan(20);                                                          /* DONE */
  if (phase == 4) { for (unsigned a = 0; a < 5; a++) { list_fail(20); step(); if (a < 4) tick(61000); } CHECK(uf.phase == UF_FAILED); }
  stick(UB_STORE_M_NONE, 0); step();
  CHECK(uf.phase == UF_IDLE && !uf.gen && !uf.nrows && !hex_files() && ub_bus_blob_none(&uf.index.ref) == 0);
  if (phase == 2) CHECK(kills == 1 && !uf.child.pid && !dir_count("report."));   /* killed, reaped in the same step, its record unread */
  if (late) {   /* its JOB_DONE now: ignored */
   uint8_t cls[4] = {UB_UFS_DONE, UB_UFS_DONE, UB_UFS_DONE, UB_UFS_DONE};
   struct ub_store_result r = fx_result(UB_STORE_C_DURABLE, 0, 20, cls, late->spec.op_count, 0, 0);
   fx_event(late, UB_STORE_EV_JOB_DONE, &r); step();
   CHECK(uf.phase == UF_IDLE && !uf.nrows);
  }
  tcase = "T13"; no_leftovers(); tcase = "T10";
 }

 /* T11: no exit within UB_UF_CHECK_MS: killed; the record it wrote before is not used */
 tcase = "T11";
 world(); files(F3, 1); stick(UB_STORE_M_READABLE, 21); step(); list_done(21); step(); reads_done(21, 0); step();
 CHECK(uf.child.pid && nck == 1);
 tick(UB_UF_CHECK_MS - 200); CHECK(!kills);
 tick(400); CHECK(kills == 1);
 step(); CHECK(row_why("a.ttf") == UB_FW_CHECK_FAILED && !uf.child.pid && !hex_files());
 /* killed at its deadline, then ending with exit 0 and its record (it finished as the kill came): still no record counts */
 world(); files(F3, 1); stick(UB_STORE_M_READABLE, 38); step(); list_done(38); step(); reads_done(38, 0); step();
 kill_defers = 1; tick(UB_UF_CHECK_MS + 100); CHECK(kills == 1 && uf.child.pid);
 ck_end(CK_EXIT0); step(); CHECK(row_why("a.ttf") == UB_FW_CHECK_FAILED && !uf.child.pid && !hex_files());
 kill_defers = 0;

 /* T12, T20: rows only for the current generation; the install sweep removes every <hex> not in this scan's set */
 tcase = "T12";
 world(); files(F3, 3); stick(UB_STORE_M_READABLE, 22); step(); run_scan(22);
 { static uint8_t b[UB_FONT_INDEX_MAX]; struct ub_font_index_hdr h;
  stick(UB_STORE_M_READABLE, 23);   /* not stepped: the builder alone */
  CHECK(ub_font_index_bytes(0) == uf_index_build(b, UB_FS_READING) && !ub_font_index_get(b, ub_font_index_bytes(0), &h) && !h.count);
 }
 tcase = "T20";
 world(); files(F3, 1); stick(UB_STORE_M_READABLE, 24); step(); run_scan(24); CHECK(hex_files() == 1);
 files(F3, 0); stick(UB_STORE_M_READABLE, 25); step(); list_done(25);
 put_file(UF_DIR "/fedcba9876543210", 5, 'z');   /* an owner-shaped name not in this scan's set */
 step(); step(); CHECK(uf.phase == UF_DONE && !hex_files());

 /* T14, T15, T24: a failed put keeps this attachment's ref and is retried; the old ref dropped once; retirement zeroes it */
 tcase = "T14";
 world(); files(F3, 2); stick(UB_STORE_M_READABLE, 26); step();
 { static char fb[UB_BUS_BLOB_LIVE_MAX + 1][24]; struct ub_bus_blob_ref fill[UB_BUS_BLOB_LIVE_MAX + 1], before; unsigned nfill = 0; uint8_t b[UB_FONT_INDEX_MAX]; struct ub_font_index_hdr h;
  CHECK(!ub_bus_blob_none(&uf.index.ref)); before = uf.index.ref;
  while (nfill < UB_BUS_BLOB_LIVE_MAX) { snprintf(fb[nfill], sizeof fb[nfill], "uf filler %u", nfill); if (ub_bus_blob_put(fb[nfill], (uint32_t)strlen(fb[nfill]), &fill[nfill])) break; nfill++; }
  list_done(26); step();
  CHECK(uf.index.due && !memcmp(&uf.index.ref, &before, sizeof before) && !index_get(b, &h) && h.state == UB_FS_READING && !h.count);
  ub_bus_blob_drop(&fill[--nfill]); tick(1100);
  tcase = "T15";
  CHECK(!uf.index.due && memcmp(&uf.index.ref, &before, sizeof before) && !index_get(b, &h) && h.count == 2);
  CHECK(ub_bus_blob_get(&self, &before, b, sizeof b) < 0);   /* the old blob is gone */
  tcase = "T24";
  { struct ub_bus_blob_ref a = uf.index.ref; stick(UB_STORE_M_NONE, 0); while (nfill < UB_BUS_BLOB_LIVE_MAX && !ub_bus_blob_put(fb[nfill], (uint32_t)strlen(fb[nfill]), &fill[nfill])) nfill++;
   step(); CHECK(ub_bus_blob_none(&uf.index.ref) || (memcmp(&uf.index.ref, &a, sizeof a) && !index_get(b, &h) && !h.count)); }
  while (nfill) ub_bus_blob_drop(&fill[--nfill]);
 }

 /* T16: engage restarts while a checker runs: the new one sweeps, nothing of the old scan is installed */
 tcase = "T16";
 world(); files(F3, 1); stick(UB_STORE_M_READABLE, 27); step(); list_done(27); step(); reads_done(27, 0); step();
 CHECK(uf.child.pid && dir_count("new.") == 1 && dir_count("report.") == 1);
 uf_start(); CHECK(uf.started && !uf.child.pid && !dir_count("new.") && !dir_count("report.") && !hex_files());

 /* T18: one op FAILED, three DONE: the three staged, the failed one tried again later */
 tcase = "T18";
 world(); stick(UB_STORE_M_READABLE, 28);
 { static const struct sfile f[] = {{"a.ttf", 10, 0, 'a'}, {"b.ttf", 10, 0, 'b'}, {"c.ttf", 10, 0, 'c'}, {"d.ttf", 10, 0, 'd'}};
  static const uint8_t cls[4] = {UB_UFS_DONE, UB_UFS_FAILED, UB_UFS_DONE, UB_UFS_DONE};
  files(f, 4); step(); list_done(28); step(); reads_done(28, cls);
  CHECK(dir_count("new.") == 3 && uf.row[1].tries == 1 && !uf.row[1].staged && uf.row[1].why == UB_FW_PENDING);
  run_scan(28); CHECK(row_why("b.ttf") == UB_FW_OK && hex_files() == 4);
 }

 /* T19: stick A with font X, then stick B with the same X: OK on B (A's file dropped with A), not SAME_AS */
 tcase = "T19";
 world(); files(F3, 1); stick(UB_STORE_M_READABLE, 29); step(); run_scan(29); CHECK(row_why("a.ttf") == UB_FW_OK);
 stick(UB_STORE_M_READABLE, 30); step(); CHECK(!hex_files()); run_scan(30); CHECK(row_why("a.ttf") == UB_FW_OK && hex_files() == 1);

 /* T21: no bdplay ever started (cold HOME): the module's start publishes the library; the scan runs at insertion */
 tcase = "T21";
 world(); sh("rm -rf /tmp/.ub820_text"); stick(UB_STORE_M_READABLE, 31); files(F3, 1);
 start(&ub_module_external_subtitles); uf_test_os(&t_os); uf_start();   /* start() ran style_start -> uf_start with the real table */
 { struct ub_part p; struct ub_target t; memset(&p, 0, sizeof p); memset(&t, 0, sizeof t); look_step(&p, &t); }
 CHECK(newest(UB_UFS_OP_LIST) != 0);

 /* T22: a zero-run receipt (W_LATE) while the attachment stays: tries grow with their delays, bounded; op k is the saved row */
 tcase = "T22";
 world(); stick(UB_STORE_M_READABLE, 32);
 { static const struct sfile f[] = {{"a.ttf", 10, 0, 'a'}, {"b.ttf", 10, 0, 'b'}, {"c.ttf", 10, 0, 'c'}};
  static const uint8_t cls1[3] = {UB_UFS_DONE, UB_UFS_FAILED, UB_UFS_DONE};
  unsigned jobs;
  files(f, 3); step(); list_done(32); step();
  zero_run(); jobs = fx.job_count; step(); step();
  CHECK(fx.job_count == jobs && uf.row[0].tries == 1 && uf.row[2].tries == 1);   /* not again at once */
  tick(5100); CHECK(fx.job_count == jobs + 1u);
  zero_run(); tick(5100); CHECK(fx.job_count == jobs + 1u); tick(10100); CHECK(fx.job_count == jobs + 2u);
  zero_run(); step(); CHECK(row_why("a.ttf") == UB_FW_UNREADABLE && row_why("c.ttf") == UB_FW_UNREADABLE);   /* three: final */
  world(); files(f, 3); stick(UB_STORE_M_READABLE, 33); step(); list_done(33); step();
  reads_done(33, cls1);   /* a and c staged, b tried later */
  run_scan(33);
  CHECK(row_why("a.ttf") == UB_FW_OK && row_why("b.ttf") == UB_FW_OK && row_why("c.ttf") == UB_FW_OK && hex_files() == 3);
 }

 /* T23: retired during a check: the slot stays taken until reaped in IDLE; no launch meanwhile; its record dropped */
 tcase = "T23";
 world(); files(F3, 1); stick(UB_STORE_M_READABLE, 34); step(); list_done(34); step(); reads_done(34, 0); step();
 CHECK(uf.child.pid && nck == 1);
 kill_defers = 1;   /* SIGKILL sent, the child not ended yet */
 stick(UB_STORE_M_NONE, 0); step(); CHECK(uf.phase == UF_IDLE && uf.child.retired && uf.child.pid);
 stick(UB_STORE_M_READABLE, 35); step(); list_done(35); step(); reads_done(35, 0); step();
 CHECK(nck == 1);                                          /* the old child still holds the slot */
 stick(UB_STORE_M_NONE, 0); step(); ck_end(CK_EXIT0); step();
 CHECK(uf.phase == UF_IDLE && !uf.child.pid && !hex_files() && !dir_count("report."));   /* reaped in IDLE, record unread */

 /* T25: an earlier row read late and a later row with the same bytes: the earlier is the font, the later SAME_AS it */
 tcase = "T25";
 world(); stick(UB_STORE_M_READABLE, 36);
 { static const struct sfile f[] = {{"a.ttf", 10, 0, 'q'}, {"b.ttf", 10, 0, 'q'}};
  static const uint8_t cls[2] = {UB_UFS_FAILED, UB_UFS_DONE};
  uint8_t b[UB_FONT_INDEX_MAX]; struct ub_font_index_hdr h; struct ub_font_row r0, r1;
  files(f, 2); step(); list_done(36); step(); reads_done(36, cls);
  run_scan(36);
  CHECK(!index_get(b, &h) && h.count == 2);
  ub_font_index_row(b, 0, &r0); ub_font_index_row(b, 1, &r1);
  CHECK(r0.why == UB_FW_OK && r1.why == UB_FW_SAME_AS && r1.same_as == 0 && hex_files() == 1);
 }

 /* E1-E5: log and dump checks: the listing's and each read's time from submit to receipt (overdue said),
  * each check's time and FreeType's memory, a failed check's exit, and engage's dump with the index and every row */
 tcase = "E1";
 world(); stick(UB_STORE_M_READABLE, 40);
 { static const struct sfile f[] = {{"a.ttf", 1000, 0, 'a'}, {"b.ttf", 2000, 0, 'b'}, {"Za\xc5\xbc\xc3\xb3\xc5\x82\xc4\x87.ttf", 3000, 0, 'c'}};
  static char dump[16384]; struct ub_bus_json j; char want[256], id[UB_FONT_ID_HEX + 1];
  files(f, 3); test_log[0] = 0; step();
  clock_ms += 1234; list_done(40);
  CHECK(strstr(test_log, "fonts from the USB stick: listing receipt after 1234 ms (class 0, runs 1)") != 0 && uf.list_ms == 1234);   /* E1 */
  tcase = "E2";
  step(); script_late = 1; clock_ms += 2500; reads_done(40, 0); script_late = 0;
  CHECK(strstr(test_log, "fonts from the USB stick: read of 3 files, 6000 bytes: receipt after 2500 ms (runs 1, overdue)") != 0);   /* E2 */
  CHECK(uf.row[0].read_ms == 2500 && uf.row[2].read_ms == 2500);
  tcase = "E3";
  step(); CHECK(uf.child.pid != 0);
  clock_ms += 700; ck_end(CK_EXIT0); step();
  CHECK(strstr(test_log, "fonts from the USB stick: Za\xc5\xbc\xc3\xb3\xc5\x82\xc4\x87.ttf checked in 700 ms: verdict 1, FreeType 123456 bytes") != 0);   /* E3 (byte order: "Za..." first) */
  CHECK(uf.row[0].check_ms == 700 && uf.row[0].ft_used == 123456);
  tcase = "E4";
  clock_ms += 300; ck_end(CK_EXIT70); step();
  CHECK(strstr(test_log, "fonts from the USB stick: a.ttf: no valid check after 300 ms (exit 70, signal 0)") != 0 && row_why("a.ttf") == UB_FW_CHECK_FAILED);   /* E4 */
  run_scan(40); CHECK(uf.phase == UF_DONE);
  tcase = "E5";
  ub_bus_json_init(&j, (uint8_t *)dump, 0, sizeof dump - 1); ub_bus_json_begin(&j, 0); bus_dump(&ub_module_external_subtitles, &j); ub_bus_json_end(&j);
  dump[j.pos < sizeof dump ? j.pos : sizeof dump - 1] = 0;
  CHECK(strstr(dump, "\"user_fonts\":{\"started\":true,\"unavailable\":false,\"phase\":3,") != 0 && strstr(dump, "\"list_ms\":1234") != 0);
  CHECK(strstr(dump, "\"index_published\":true,\"index_state\":3,\"index_rows\":3,\"index_more\":0,\"rows\":[") != 0);   /* E5 */
  ub_font_id_of(id, uf.row[0].sha);
  snprintf(want, sizeof want, "{\"file\":\"Za\xc5\xbc\xc3\xb3\xc5\x82\xc4\x87.ttf\",\"why\":0,\"size\":3000,\"id\":\"%s\",\"name\":\"Fam Bold\",\"read_ms\":2500,\"check_ms\":700,\"ft_used\":123456}", id);
  CHECK(strstr(dump, want) != 0);
  CHECK(strstr(dump, "{\"file\":\"a.ttf\",\"why\":10,\"size\":1000,\"name\":\"\",\"read_ms\":2500,\"check_ms\":300,\"ft_used\":0}") != 0);
 }

 /* T1b: the checker's limits as uf_os_launch sets them before exec: one process for its uid (no fork or clone once it
  * dropped to UB_UF_CHECK_UID), no core, its address space, CPU, file size and descriptors */
 tcase = "T1b";
 { static const struct { int res; rlim_t v; } want[] = {{RLIMIT_AS, UB_UF_CHECK_AS}, {RLIMIT_CPU, UB_UF_CHECK_CPU_S},
    {RLIMIT_FSIZE, UB_UF_CHECK_FSIZE}, {RLIMIT_CORE, 0}, {RLIMIT_NOFILE, UB_UF_CHECK_NOFILE}, {RLIMIT_NPROC, 1}};
  unsigned found = 0;
  for (unsigned i = 0; i < sizeof want / sizeof want[0]; i++)
   for (unsigned k = 0; k < sizeof uf_check_limits / sizeof uf_check_limits[0]; k++)
    if (uf_check_limits[k].res == want[i].res && uf_check_limits[k].v == want[i].v) { found++; break; }
  CHECK(found == sizeof want / sizeof want[0] && sizeof uf_check_limits / sizeof uf_check_limits[0] == found);
 }
 /* E6: a name with bytes that are not UTF-8 (a CP932 stick): the log carries the display-safe form, as the index */
 tcase = "E6";
 world(); stick(UB_STORE_M_READABLE, 42);
 { static const struct sfile f[] = {{"x\xff\x81.ttf", 10, 0, 'x'}, {"y\xff.ttf", 10, 0, 'y'}};
  files(f, 2); test_log[0] = 0; step(); list_done(42); step(); reads_done(42, 0); step();
  ck_end(CK_EXIT0); step(); ck_end(CK_EXIT70); step();
  CHECK(strstr(test_log, "fonts from the USB stick: x??.ttf checked in ") != 0 && strstr(test_log, "fonts from the USB stick: y?.ttf: no valid check after ") != 0);
  CHECK(!strstr(test_log, "\xff"));
 }

 }   /* the T group */

 /* R1: the font list opened (FONTS_REFRESH): the folder listed again while the rows stay shown; unchanged fonts keep
  * their verdict and RAM copy (no read, no check), a new one is checked, a removed one leaves RAM; a resized one is
  * checked again; the module's action asks for it and ends at once */
 if (wanted("R1")) {
  uint8_t b[UB_FONT_INDEX_MAX]; struct ub_font_index_hdr h; uint32_t retry = 0;
  tcase = "R1";
  world(); files(F3, 3); stick(UB_STORE_M_READABLE, 50); step(); run_scan(50);
  CHECK(uf.phase == UF_DONE && hex_files() == 3);
  {
   static const struct sfile f2[] = {{"a.ttf", 1000, 0, 'a'}, {"c.ttf", 3000, 0, 'c'}, {"d.ttf", 4000, 0, 'd'}};   /* b gone, d new */
   unsigned launched = nck;
   files(f2, 3);
   CHECK(ub_module_external_subtitles.bus->action_count == 1 && ub_module_external_subtitles.bus->actions[0] == UB_SYS_A_FONTS_REFRESH);
   CHECK(ub_module_external_subtitles.bus->action(&ub_module_external_subtitles, UB_SYS_A_FONTS_REFRESH, 0, &retry) == 0);
   CHECK(ub_module_external_subtitles.bus->action(&ub_module_external_subtitles, UB_SYS_A_FONTS_REFRESH, 7, 0) == 0);
   CHECK(fx.act[UB_SYS_A_FONTS_REFRESH].act == 7 && fx.act[UB_SYS_A_FONTS_REFRESH].outcome == UB_SYS_OC_OK);   /* ended at once */
   step();
   CHECK(uf.relist && uf.phase == UF_DONE && newest(UB_UFS_OP_LIST));       /* listed again, the rows still shown */
   CHECK(!index_get(b, &h) && h.state == UB_FS_DONE && h.count == 3);
   list_done(50); step();
   CHECK(row_why("a.ttf") == UB_FW_OK && row_why("c.ttf") == UB_FW_OK && row_why("d.ttf") == UB_FW_PENDING && row_why("b.otf") == 0xee);
   run_scan(50);
   CHECK(uf.phase == UF_DONE && nck == launched + 1u);                       /* one check: the new font */
   CHECK(row_why("d.ttf") == UB_FW_OK && hex_files() == 3);                  /* b's RAM copy gone, d's in */
   CHECK(!index_get(b, &h) && h.state == UB_FS_DONE && h.count == 3);
  }
  {
   static const struct sfile f3[] = {{"a.ttf", 1500, 0, 'A'}, {"c.ttf", 3000, 0, 'c'}, {"d.ttf", 4000, 0, 'd'}};   /* a resized */
   unsigned launched = nck;
   files(f3, 3); uf_refresh(); step(); list_done(50); step();
   CHECK(row_why("a.ttf") == UB_FW_PENDING && row_why("c.ttf") == UB_FW_OK);
   run_scan(50);
   CHECK(uf.phase == UF_DONE && nck == launched + 1u && row_why("a.ttf") == UB_FW_OK && hex_files() == 3);
  }
  no_leftovers();
 }

 /* R2: a refresh asked during a scan runs after it (one listing at a time); a failed attachment is scanned again from
  * the start; nothing scanned yet: no listing beyond the scan's own */
 if (wanted("R2")) {
  tcase = "R2";
  world(); files(F3, 3); stick(UB_STORE_M_READABLE, 51); step();          /* the scan's listing in flight */
  { unsigned jobs = fx.job_count; uf_refresh(); step(); CHECK(fx.job_count == jobs && !uf.relist); }
  run_scan(51); CHECK(uf.phase == UF_DONE);
  tick(100); CHECK(uf.relist && newest(UB_UFS_OP_LIST));                   /* then the asked re-list */
  list_done(51); step(); run_scan(51);
  CHECK(uf.phase == UF_DONE && !uf.relist && !uf.refresh_due && hex_files() == 3);
  world(); files(F3, 3); stick(UB_STORE_M_READABLE, 52); step();
  { static const unsigned d[4] = {5, 15, 60, 60};
   for (unsigned a = 0; a < 5; a++) { list_fail(52); step(); if (a < 4) tick(d[a] * 1000u + 100u); }
  }
  CHECK(uf.phase == UF_FAILED);
  uf_refresh(); step(); CHECK(uf.phase == UF_LISTING && newest(UB_UFS_OP_LIST));   /* scanned again */
  world(); stick(UB_STORE_M_NONE, 0);
  { unsigned jobs = fx.job_count; uf_refresh(); step(); tick(1000); CHECK(fx.job_count == jobs && !uf.refresh_due); }
 }

 printf(fails ? "user_fonts_test FAILED (%d)\n" : "user_fonts_test passed%.0d (T1-T25: start, one scan per attachment, states, filter and order, "
        "listing retries, batches, handler renames, OK and SAME_AS, checker failures, retirement in every phase, deadline, "
        "rows and the install sweep per generation, no leftovers, failed puts, restart, per-op classes, another stick, "
        "the library at start, zero-run receipts, a retired child, SAME_AS backwards; W1 the look's generation kept; E1-E5 the "
        "evidence: job and check times, overdue, FreeType's memory, a failed check's exit, the dump; T5b the backoff per "
        "attachment; T1b the checker's limits; E6 display-safe names in the log; R1, R2 the refresh when the font list opens)\n", fails);
 return fails != 0;
}
