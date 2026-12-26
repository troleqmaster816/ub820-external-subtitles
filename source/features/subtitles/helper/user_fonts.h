/* The user's fonts from the stick (UB_ST_USER_FONT_DIR), with Helper: engage's one owner of their scan, their RAM
 * copies and their index. Included by module.c after style_owner.h; needs ID, style_module(), style_publish() and the
 * engine library's name (generated/libraries.h). Limits, vocabulary and byte formats: features/subtitles/model/
 * font_index.h.
 *
 * Again when the room's font list opens (SYSTEM action FONTS_REFRESH, uf_refresh): a finished scan lists the folder
 * once more while its rows stay shown; every row whose (name, size) is unchanged keeps its verdict and RAM copy (no
 * read, no check), only new or resized fonts are read and checked, and the install drops the RAM copies of rows that
 * are gone. A failed attachment is scanned again from the start. A refresh asked during a scan runs after it.
 *
 * Once per attachment (the store's media_gen), as soon as reads may run and the engine library is published: one
 * store job lists the folder (UB_UFS_OP_LIST); its entries become rows (filtered and ordered by name); the candidate
 * fonts are read in batches (at most 4 files, UB_UF_BATCH_MAX listed bytes), and each batch is checked before the next
 * is read: one font checker (tools/fontcheck/fontcheck.c, this directory's `check`) per font, a child of engage
 * started from the step and reaped with WNOHANG. A font that passed is renamed to UB_ST_USER_FONT_RAM_DIR/<16 hex> (its
 * SHA-256's first 16 digits, the look's family user:<id>) only when no such name exists, and is never written again.
 * The RAM set belongs to the attachment: a new or removed stick drops it (a bdplay that mapped a font keeps its pages).
 * The index (a bus blob) rides in the STYLE topic as its fonts ref; a fonts-only change never moves the look's
 * generation.
 *
 * One context (uf), reset at start. Every piece of evidence is bound to the scan that asked for it: store jobs by id
 * and media_gen, staging and listing names by <engage pid>.<seq>, a checker's record by (seq, row) and the staged
 * file's inode, device and size. The store's JOB_DONE handler only records and renames the job's outputs (they live
 * only inside it); the 1 s step does everything else, in this order: retire a dead attachment, reap the checker,
 * its deadline, the listing, then new work, then the index. Nothing here blocks: no font is read or hashed by engage;
 * the step opens, renames, unlinks, fstats, reads at most a listing and a record, forks and reaps without waiting.
 *
 * Evidence (the log and engage's dump, uf_dump): every store job of the owner, its time from submit to its receipt and
 * whether the store called it overdue; every reaped check of the current scan, its time from launch to reap and, with a
 * record, its verdict and FreeType's memory; the rows with those numbers and the index as published. */
#ifndef UB_USER_FONTS_H
#define UB_USER_FONTS_H
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include "features/subtitles/model/font_index.h"
#include "platform/store/ufs_abi.h"
#include "platform/supervisor/engage_bus.h"
#include "platform/bus/blob.h"
#include "platform/os/sys.h"
#include "generated/tools.h"

_Static_assert(UB_UF_FILE_MAX <= UB_UFS_USER_FILE_MAX, "a user font is a user file the store reads");
_Static_assert(UB_UF_ROWS <= 255u && UB_UFS_OPS_MAX <= 4u, "rows and ops fit their bytes");

#define UF_DIR UB_CHILD_JAIL_PARENT
#define UF_STICK_DIR UB_UFS_STICK_PREFIX UB_ST_USER_FONT_DIR
#define UF_TRIES 3u                      /* reads of one file, and launches of its checker */
#define UF_LIST_ATTEMPTS 5u              /* listings per attachment */
static const unsigned uf_list_delay_s[UF_LIST_ATTEMPTS - 1u] = {5u, 15u, 60u, 60u};
static const unsigned uf_try_delay_s[UF_TRIES - 1u] = {5u, 15u};
#define UF_INDEX_RETRY_MS 1000ull

enum { UF_IDLE = 0, UF_LISTING, UF_READING, UF_DONE, UF_FAILED };
enum { UF_JOB_LIST = 1, UF_JOB_READ = 2 };
struct uf_row {
 char leaf[UB_UFS_LIST_NAME];         /* the bytes the listing gave, NUL-terminated (passed back unchanged) */
 uint16_t leaf_n;
 uint64_t size;                       /* listed */
 uint8_t why;                         /* enum ub_font_why; UB_FW_PENDING while a candidate is not final */
 uint8_t tries, check_tries, staged;  /* failed reads, failed checker launches; its bytes in new.<pid>.<seq>.<row> */
 unsigned long long retry_at;         /* the next read or launch of this row, not before */
 uint8_t sha[32];                     /* OK and SAME_AS: the full digest the checker reported */
 char name[UB_FONT_NAME_BYTES];       /* the font's own name (family and style) */
 uint32_t read_ms, check_ms, ft_used; /* evidence: its read job's and its check's time, FreeType's memory (0: none yet) */
};
/* The checker's descriptors and the process calls, one table (host tests replace it). */
struct uf_os {
 pid_t (*launch)(int font, int report, char *const argv[]);
 pid_t (*wait)(pid_t pid, int *status);   /* WNOHANG */
 int (*kill)(pid_t pid);
 int (*root)(void);
 unsigned long long (*now)(void);         /* ms, monotonic */
};
static struct uf_owner {
 const struct uf_os *os;
 uint8_t started, unavailable, phase;
 uint8_t refresh_due, relist;          /* a refresh asked; its listing in flight (phase stays DONE, the rows shown) */
 uint32_t seq, gen, done_gen, failed_gen;
 unsigned attempts;
 unsigned long long retry_at;
 struct { struct ub_engage_job hook; uint32_t id, gen, seq; uint8_t live, kind, n, row[UB_UFS_OPS_MAX]; unsigned long long at; } job;   /* at: submitted */
 uint32_t list_ms;                   /* evidence: the last listing's time from submit to receipt */
 uint8_t list_ready; int list_cls;   /* the listing's JOB_DONE: renamed into place, or its class (-1 none) */
 struct uf_row row[UB_UF_ROWS];
 unsigned nrows, more;
 struct { pid_t pid; uint32_t seq, gen; uint8_t k, retired, killed; uint64_t dev, ino, size; unsigned long long deadline, at; } child;   /* at: launched */
 struct { struct ub_bus_blob_ref ref; uint32_t gen; uint8_t due; unsigned long long retry_at; uint32_t n; uint8_t bytes[UB_FONT_INDEX_MAX]; } index;
 uint8_t list[UB_UFS_LIST_BYTES_MAX];
 struct ub_dir dir;
} uf;

/* ---- names -------------------------------------------------------------------------------------------------- */
static void uf_name(char *out, size_t cap, const char *what, uint32_t seq, int k) {
 if (k < 0) snprintf(out, cap, "%s/%s.%ld.%u", UF_DIR, what, (long)getpid(), (unsigned)seq);
 else snprintf(out, cap, "%s/%s.%ld.%u.%d", UF_DIR, what, (long)getpid(), (unsigned)seq, k);
}
static void uf_font_path(char *out, size_t cap, const uint8_t sha[32]) {
 char id[UB_FONT_ID_HEX + 1];
 ub_font_id_of(id, sha);
 snprintf(out, cap, "%s/%s", UF_DIR, id);
}
static void uf_unlink_name(const char *what, uint32_t seq, int k) { char p[160]; uf_name(p, sizeof p, what, seq, k); (void)unlink(p); }
static int uf_library(char *path, size_t cap) {   /* the engine library engage publishes for TEXT: 1 when it is in place */
 struct stat st;
 snprintf(path, cap, "%s/%s", UB_TEXT_DIR, ub_library_subtext_file);
 return !lstat(path, &st) && S_ISREG(st.st_mode) && (uint64_t)st.st_size == (uint64_t)ub_library_subtext_size;
}

/* ---- the process calls ---------------------------------------------------------------------------------------- */
/* The checker's limits, set in its child before exec and kept across it. RLIMIT_NPROC 1: the kernel counts processes
 * per real uid and checks the count at fork/clone (Linux 4.4 copy_process; root, uid 0, is exempt, so neither this
 * fork nor the checker's root phase is touched, and the checker neither forks nor makes threads: libc, libdl and ld
 * are its only NEEDED, fontcheck_build.py). After its setresuid to UB_UF_CHECK_UID, which no account of the player's
 * passwd has (v182 and v185 rootfs/etc/passwd: nobody is 99) and only the one checker at a time uses, it is that
 * uid's one process, so any fork or clone of code running in it fails (EAGAIN) and nothing outlives the kill of its
 * pid. set_user only flags an excess for a later execve, which the checker never makes. */
static const struct { int res; rlim_t v; } uf_check_limits[] = {
 {RLIMIT_AS, UB_UF_CHECK_AS}, {RLIMIT_CPU, UB_UF_CHECK_CPU_S}, {RLIMIT_FSIZE, UB_UF_CHECK_FSIZE},
 {RLIMIT_CORE, 0}, {RLIMIT_NOFILE, UB_UF_CHECK_NOFILE}, {RLIMIT_NPROC, 1}};
/* The checker's child: fd 0 the font, fd 1 the report, nothing else; its own session, nice 19, the limits; any step
 * failing ends it before exec (no record: CHECK_FAILED). */
static pid_t uf_os_launch(int font, int report, char *const argv[]) {
 static char *const env[] = {0};
 pid_t pid = fork();
 if (pid) return pid;
 {
  if (dup2(font, 0) < 0 || dup2(report, 1) < 0 || ub_child_sanitize(3u) || setsid() < 0 || setpriority(PRIO_PROCESS, 0, 19)) _exit(126);
  for (size_t i = 0; i < sizeof uf_check_limits / sizeof uf_check_limits[0]; i++) {
   struct rlimit r;
   r.rlim_cur = r.rlim_max = uf_check_limits[i].v;
   if (setrlimit(uf_check_limits[i].res, &r)) _exit(126);
  }
  execve(UF_DIR "/check", argv, env);
  _exit(126);
 }
}
static pid_t uf_os_wait(pid_t pid, int *status) { return waitpid(pid, status, WNOHANG); }
static int uf_os_kill(pid_t pid) { return kill(pid, SIGKILL); }
static int uf_os_root(void) { return geteuid() == 0; }
static const struct uf_os uf_os_real = {uf_os_launch, uf_os_wait, uf_os_kill, uf_os_root, ub_now_ms};

/* ---- start: the directory, swept; the checker and its empty root ------------------------------------------------ */
static int uf_write_all(int fd, const unsigned char *b, size_t n) {
 while (n) { ssize_t w = write(fd, b, n); if (w < 0 && errno == EINTR) continue; if (w <= 0) return -1; b += w; n -= (size_t)w; }
 return 0;
}
static void uf_unavailable(const char *why) { int e = errno; uf.unavailable = 1; ub_log(ID, UB_ALWAYS, "fonts from the USB stick: %s (errno %d); not offered", why, e); }
static void uf_start(void) {
 struct stat st;
 const char *e;
 int fd;
 const struct uf_os *os = uf.os ? uf.os : &uf_os_real;
 memset(&uf, 0, sizeof uf);
 uf.os = os; uf.list_cls = -1;
 if (!uf.os->root()) { uf_unavailable("they need Helper's font checker, which needs root"); return; }
 if (mkdir(UF_DIR, 0700) && errno != EEXIST) { uf_unavailable("no RAM directory"); return; }
 if ((fd = open(UF_DIR, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC)) < 0) { uf_unavailable("the RAM directory is not a directory"); return; }
 if (fstat(fd, &st) || !S_ISDIR(st.st_mode) || st.st_uid != geteuid() || (st.st_mode & 07777) != 0700) {
  close(fd); uf_unavailable("the RAM directory is not engage's private one"); return;
 }
 /* an earlier engage's fonts, staging, reports, listing, checker and its root */
 if (!ub_dir_open(&uf.dir, UF_DIR)) {
  while ((e = ub_dir_next(&uf.dir))) {
   if (!strcmp(e, ".") || !strcmp(e, "..")) continue;
   if (!strcmp(e, UB_CHILD_JAIL_NAME)) { (void)unlinkat(fd, e, AT_REMOVEDIR); continue; }   /* empty: never written */
   (void)unlinkat(fd, e, 0);
  }
  ub_dir_close(&uf.dir);
 }
 {
  int c = openat(fd, "check", O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0500);
  int bad = c < 0 || uf_write_all(c, ub_tool_fontcheck, ub_tool_fontcheck_size);
  if (c >= 0 && close(c)) bad = 1;
  if (bad || ub_child_prepare_jail()) { close(fd); uf_unavailable("the font checker could not be put in RAM"); return; }
 }
 close(fd);
 uf.started = 1;
}

/* ---- the store's events: record and rename only ----------------------------------------------------------------- */
static void uf_retry(struct uf_row *r, uint8_t *count, unsigned long long now, uint8_t fail_why) {
 if (++*count >= UF_TRIES) { r->why = fail_why; return; }
 r->retry_at = now + 1000ull * uf_try_delay_s[*count - 1u];
}
/* evidence: one line per receipt of the owner's job, its time from submit (queue and run) and the store's lateness */
static uint32_t uf_ms(unsigned long long from, unsigned long long now) { return now <= from ? 0u : now - from > 0xffffffffull ? 0xffffffffu : (uint32_t)(now - from); }
static void uf_job_log(const struct ub_store_result *res, uint32_t ms) {
 uint64_t bytes = 0;
 if (uf.job.kind == UF_JOB_LIST) {
  ub_log(ID, UB_ALWAYS, "fonts from the USB stick: listing receipt after %u ms (class %u, runs %u%s)", (unsigned)ms, (unsigned)res->op_class[0][0],
         (unsigned)res->runs, res->late ? ", overdue" : "");
  return;
 }
 for (unsigned k = 0; k < uf.job.n; k++) bytes += uf.row[uf.job.row[k]].size;
 ub_log(ID, UB_ALWAYS, "fonts from the USB stick: read of %u files, %llu bytes: receipt after %u ms (runs %u%s)", (unsigned)uf.job.n,
        (unsigned long long)bytes, (unsigned)ms, (unsigned)res->runs, res->late ? ", overdue" : "");
}
static void uf_job_event(struct ub_engage_job *job, const struct ub_store_event *ev) {
 const struct ub_store_result *res = &ev->u.job.res;
 unsigned long long now = uf.os->now();
 uint32_t ms;
 int ours;
 (void)job;
 if (ev->kind == UB_STORE_EV_JOB_BETWEEN) { ub_store_continue(ub_engage_store(), ev->u.job.job_id, UB_STORE_CONT_DONE, 0, 0); return; }
 if (ev->kind != UB_STORE_EV_JOB_DONE || !uf.job.live || ev->u.job.job_id != uf.job.id) return;
 uf.job.live = 0;
 ms = uf_ms(uf.job.at, now);
 uf_job_log(res, ms);
 ours = res->runs >= 1 && res->media_gen == uf.job.gen && uf.job.gen == uf.gen && uf.job.seq == uf.seq;
 if (uf.job.kind == UF_JOB_LIST) {
  char ram[UB_UFS_PATH_MAX + 1], dst[160];
  if (!ours) { uf.list_cls = res->runs ? res->op_class[0][0] : 0xff; return; }   /* 0xff: no run (a zero-run receipt) */
  uf.list_ms = ms;
  if (res->op_class[0][0] != UB_UFS_DONE) { uf.list_cls = res->op_class[0][0]; return; }
  snprintf(ram, sizeof ram, UB_UFS_RAM_PREFIX "uf.l.%u", (unsigned)uf.job.seq);
  uf_name(dst, sizeof dst, "list", uf.seq, -1);
  if (rename(ram, dst)) uf.list_cls = UB_UFS_FAILED; else uf.list_ready = 1;
  return;
 }
 if (!res->runs && !res->media_gen) {   /* a zero-run receipt (NOT_RUN, W_LATE, W_CONTINUITY) while the scan stays */
  for (unsigned k = 0; k < uf.job.n; k++) { struct uf_row *r = &uf.row[uf.job.row[k]]; if (r->why == UB_FW_PENDING) uf_retry(r, &r->tries, now, UB_FW_UNREADABLE); }
  return;
 }
 if (!ours) return;                     /* another attachment: the scan is retired by the step */
 for (unsigned k = 0; k < uf.job.n; k++) {
  struct uf_row *r = &uf.row[uf.job.row[k]];
  uint8_t c = res->op_class[0][k];
  char ram[UB_UFS_PATH_MAX + 1], dst[160];
  if (r->why != UB_FW_PENDING) continue;
  r->read_ms = ms;
  if (c == UB_UFS_TOO_LARGE) { r->why = UB_FW_TOO_LARGE; continue; }
  if (c == UB_UFS_DONE) {
   snprintf(ram, sizeof ram, UB_UFS_RAM_PREFIX "uf.%u.%u", (unsigned)uf.job.seq, k);
   uf_name(dst, sizeof dst, "new", uf.seq, uf.job.row[k]);
   if (!rename(ram, dst)) { r->staged = 1; continue; }
  }
  uf_retry(r, &r->tries, now, UB_FW_UNREADABLE);
 }
}

/* ---- retiring: a scan whose attachment is gone, and the owner's names of it ---------------------------------------- */
static void uf_index_zero(void);
static void uf_drop_scan(void) {
 for (unsigned i = 0; i < uf.nrows; i++) {
  struct uf_row *r = &uf.row[i];
  if (r->staged) uf_unlink_name("new", uf.seq, (int)i);
  if (r->why == UB_FW_OK) { char p[160]; uf_font_path(p, sizeof p, r->sha); (void)unlink(p); }
 }
 uf_unlink_name("list", uf.seq, -1);
 memset(uf.row, 0, sizeof uf.row); uf.nrows = uf.more = 0;
 uf.list_ready = 0; uf.list_cls = -1;
}
static void uf_retire(void) {
 uf.job.live = 0;                       /* its JOB_DONE is ignored by id; the store deletes its outputs */
 if (uf.child.pid && !uf.child.retired) { uf.child.retired = 1; (void)uf.os->kill(uf.child.pid); }
 uf_drop_scan();
 uf.phase = UF_IDLE; uf.gen = 0;
 uf.refresh_due = uf.relist = 0;        /* a new attachment is listed anyway */
 uf.retry_at = 0;                       /* a listing's backoff is its attachment's: the next stick is listed at once */
 uf_index_zero();
}

/* ---- the checker: reaped, its record taken; its deadline --------------------------------------------------------- */
/* a row's file name as the log shows it: display-safe, as the index and the dump carry it (ub_font_file_put) */
static const char *uf_shown(const struct uf_row *r, char out[UB_FONT_FILE_BYTES]) { ub_font_file_put(out, (const uint8_t *)r->leaf, r->leaf_n); return out; }
static int uf_same_family(const struct uf_row *a, const uint8_t sha[32]) {
 char x[UB_FONT_ID_HEX + 1], y[UB_FONT_ID_HEX + 1];
 ub_font_id_of(x, a->sha); ub_font_id_of(y, sha);
 return !strcmp(x, y);
}
static void uf_checked(struct uf_row *r, unsigned k, const struct ub_fc_record *rec) {
 char from[160], to[160];
 struct stat st;
 if (rec->verdict == UB_FC_NOT_FONT) { r->why = UB_FW_NOT_FONT; return; }
 if (rec->verdict != UB_FC_OK) { r->why = UB_FW_CHECK_FAILED; return; }
 for (unsigned i = 0; i < uf.nrows; i++) {
  const struct uf_row *o = &uf.row[i];
  if (i == k || (o->why != UB_FW_OK && o->why != UB_FW_SAME_AS)) continue;
  if (!memcmp(o->sha, rec->sha256, 32)) { memcpy(r->sha, rec->sha256, 32); r->why = UB_FW_SAME_AS; return; }   /* the same bytes */
  if (uf_same_family(o, rec->sha256)) { r->why = UB_FW_CHECK_FAILED; return; }                              /* one id, two fonts */
 }
 uf_name(from, sizeof from, "new", uf.seq, (int)k);
 uf_font_path(to, sizeof to, rec->sha256);
 if (!lstat(to, &st) || errno != ENOENT || chmod(from, 0400) || rename(from, to)) {
  r->why = UB_FW_UNREADABLE;
  { char f[UB_FONT_FILE_BYTES]; ub_log(ID, UB_ALWAYS, "fonts from the USB stick: %s could not be kept in RAM", uf_shown(r, f)); }
  return;
 }
 r->staged = 0;
 memcpy(r->sha, rec->sha256, 32);
 {
  char fam[UB_FC_FAMILY_BYTES + UB_FC_STYLE_BYTES + 2];
  if (rec->style[0] && strcmp(rec->style, "Regular")) snprintf(fam, sizeof fam, "%s %s", rec->family, rec->style);
  else snprintf(fam, sizeof fam, "%s", rec->family);
  ub_font_ascii_put(r->name, sizeof r->name, fam);
 }
 r->why = UB_FW_OK;
}
static void uf_reap(void) {
 int status = 0, use;
 pid_t got;
 char rep[160];
 if (!uf.child.pid) return;
 got = uf.os->wait(uf.child.pid, &status);
 if (!got || (got < 0 && errno == EINTR)) return;   /* still running; next step */
 uf_name(rep, sizeof rep, "report", uf.child.seq, uf.child.k);
 use = !uf.child.retired && uf.child.gen == uf.gen && uf.child.seq == uf.seq && uf.child.k < uf.nrows;
 if (use) {
  struct uf_row *r = &uf.row[uf.child.k];
  struct ub_fc_record rec;
  uint8_t b[UB_FC_RECORD_BYTES + 1];
  char f[UB_FONT_FILE_BYTES];
  ssize_t n = -1;
  if (got == uf.child.pid && !uf.child.killed && WIFEXITED(status) && !WEXITSTATUS(status)) {   /* killed: whatever it wrote */
   int fd = open(rep, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
   if (fd >= 0) { do n = read(fd, b, sizeof b); while (n < 0 && errno == EINTR); close(fd); }
  }
  r->check_ms = uf_ms(uf.child.at, uf.os->now());
  if (n == (ssize_t)UB_FC_RECORD_BYTES && !ub_fc_record_get(b, (uint32_t)n, uf.child.seq, uf.child.k, &rec) &&
      rec.ino_lo == (uint32_t)uf.child.ino && rec.dev_lo == (uint32_t)uf.child.dev && rec.bytes == uf.child.size) {
   r->ft_used = rec.ft_used;
   ub_log(ID, UB_ALWAYS, "fonts from the USB stick: %s checked in %u ms: verdict %u, FreeType %u bytes", uf_shown(r, f), (unsigned)r->check_ms,
          (unsigned)rec.verdict, (unsigned)rec.ft_used);
   uf_checked(r, uf.child.k, &rec);
  } else {
   r->why = UB_FW_CHECK_FAILED;                      /* a signal, another exit, no or another record, the kill */
   ub_log(ID, UB_ALWAYS, "fonts from the USB stick: %s: no valid check after %u ms (exit %d, signal %d%s)", uf_shown(r, f), (unsigned)r->check_ms,
          got == uf.child.pid && WIFEXITED(status) ? WEXITSTATUS(status) : -1, got == uf.child.pid && WIFSIGNALED(status) ? WTERMSIG(status) : 0,
          uf.child.killed ? ", killed at its deadline" : "");
  }
  if (r->why != UB_FW_OK) { uf_unlink_name("new", uf.child.seq, uf.child.k); r->staged = 0; }
 }
 (void)unlink(rep);
 memset(&uf.child, 0, sizeof uf.child);
}
static void uf_deadline(unsigned long long now) {
 if (uf.child.pid && !uf.child.retired && !uf.child.killed && now >= uf.child.deadline) { uf.child.killed = 1; (void)uf.os->kill(uf.child.pid); }   /* reaped later: no record counts */
}

/* ---- the listing: rows ------------------------------------------------------------------------------------------ */
static int uf_ext(const char *name, size_t n, const char *ext) {   /* ASCII case-insensitive ".ext" at the end */
 size_t e = strlen(ext);
 if (n <= e + 1u || name[n - e - 1u] != '.') return 0;
 for (size_t i = 0; i < e; i++) { char c = name[n - e + i]; if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a'); if (c != ext[i]) return 0; }
 return 1;
}
static void uf_rows(const struct ub_ufs_list_hdr *h) {
 static struct ub_ufs_list_entry ent[UB_UFS_LIST_MAX];
 unsigned order[UB_UFS_LIST_MAX], n = h->count, fonts = 0;
 uint64_t total = 0;
 for (unsigned i = 0; i < n; i++) {
  unsigned j = i;
  ub_ufs_list_entry(uf.list, i, &ent[i]);
  while (j && strcmp(ent[order[j - 1]].name, ent[i].name) > 0) { order[j] = order[j - 1]; j--; }
  order[j] = i;
 }
 uf.nrows = 0; uf.more = h->truncated ? h->seen - h->unusable - h->count : 0u;   /* entries the listing did not carry */
 for (unsigned i = 0; i < n; i++) {
  const struct ub_ufs_list_entry *e = &ent[order[i]];
  struct uf_row *r;
  char path[UB_UFS_PATH_MAX + 64];
  int coll = uf_ext(e->name, e->name_len, "ttc") || uf_ext(e->name, e->name_len, "otc");
  int web = uf_ext(e->name, e->name_len, "woff") || uf_ext(e->name, e->name_len, "woff2");
  if (e->kind == UB_UFS_LK_DIR || e->name[0] == '.') continue;
  if (!coll && !web && !uf_ext(e->name, e->name_len, "ttf") && !uf_ext(e->name, e->name_len, "otf")) continue;
  if (uf.nrows == UB_UF_ROWS) { uf.more++; continue; }
  r = &uf.row[uf.nrows++];
  memset(r, 0, sizeof *r);
  memcpy(r->leaf, e->name, e->name_len); r->leaf[e->name_len] = 0; r->leaf_n = e->name_len; r->size = e->size;
  snprintf(path, sizeof path, UF_STICK_DIR "/%s", e->name);
  if (!ub_ufs_user_file(path)) r->why = UB_FW_NAME;
  else if (e->kind != UB_UFS_LK_FILE) r->why = UB_FW_UNREADABLE;
  else if (!e->size) r->why = UB_FW_EMPTY;
  else if (coll) r->why = UB_FW_COLLECTION;
  else if (web) r->why = UB_FW_WEBFONT;
  else if (e->size > UB_UF_FILE_MAX) r->why = UB_FW_TOO_LARGE;
  else if (fonts == UB_UF_FONTS_MAX) r->why = UB_FW_TOO_MANY;
  else if (total + e->size > UB_UF_TOTAL_MAX) r->why = UB_FW_OVER_BUDGET;   /* first fit: a later, smaller one may fit */
  else { r->why = UB_FW_PENDING; fonts++; total += e->size; }
 }
}
static int uf_listing(void) {   /* the listing renamed into place: read, rows made, unlinked. 0, or -1 malformed */
 char p[160];
 struct ub_ufs_list_hdr h;
 ssize_t n = -1;
 int fd;
 uf_name(p, sizeof p, "list", uf.seq, -1);
 if ((fd = open(p, O_RDONLY | O_NOFOLLOW | O_CLOEXEC)) >= 0) {
  do n = read(fd, uf.list, sizeof uf.list); while (n < 0 && errno == EINTR);
  close(fd);
 }
 (void)unlink(p);
 uf.list_ready = 0;
 if (n < 0 || ub_ufs_list_get(uf.list, (uint32_t)n, &h)) return -1;
 uf_rows(&h);
 return 0;
}

/* A re-list's listing in place: the rows made again, and every new row that is a candidate (PENDING) with the same
 * name and size as a row before that passed its check (OK) or was no font (NOT_FONT) keeps that verdict, its digest,
 * name and evidence; its RAM copy was never dropped. 0, or -1 malformed (the old rows kept). */
static int uf_relisting(void) {
 static struct uf_row prev[UB_UF_ROWS];
 unsigned nprev = uf.nrows;
 memcpy(prev, uf.row, sizeof prev);
 if (uf_listing()) { memcpy(uf.row, prev, sizeof prev); uf.nrows = nprev; return -1; }
 for (unsigned i = 0; i < uf.nrows; i++) {
  struct uf_row *r = &uf.row[i];
  if (r->why != UB_FW_PENDING) continue;
  for (unsigned k = 0; k < nprev; k++) {
   const struct uf_row *o = &prev[k];
   if ((o->why != UB_FW_OK && o->why != UB_FW_NOT_FONT) || o->leaf_n != r->leaf_n || o->size != r->size ||
       memcmp(o->leaf, r->leaf, r->leaf_n)) continue;
   r->why = o->why; memcpy(r->sha, o->sha, sizeof r->sha); memcpy(r->name, o->name, sizeof r->name);
   r->read_ms = o->read_ms; r->check_ms = o->check_ms; r->ft_used = o->ft_used;
   break;
  }
 }
 return 0;
}
/* The room's font list opened (SYSTEM action FONTS_REFRESH): the folder is listed again at the next step that may. */
static void uf_refresh(void) { uf.refresh_due = 1; }

/* ---- new work: a listing, a batch of reads, a checker ------------------------------------------------------------- */
static void uf_list_failed(unsigned long long now) {
 uf.list_ready = 0; uf.list_cls = -1;
 if (++uf.attempts >= UF_LIST_ATTEMPTS) { uf.failed_gen = uf.gen; uf.phase = UF_FAILED; return; }
 uf.retry_at = now + 1000ull * uf_list_delay_s[uf.attempts - 1u]; uf.phase = UF_IDLE;
}
static void uf_submit_list(uint32_t gen, unsigned long long now, int relist) {
 struct ub_store_job_spec sp;
 static char ram[UB_UFS_PATH_MAX + 1];
 if (gen != uf.gen) { uf.attempts = 0; uf.gen = gen; }
 snprintf(ram, sizeof ram, UB_UFS_RAM_PREFIX "uf.l.%u", (unsigned)(uf.seq + 1u));
 memset(&sp, 0, sizeof sp);
 sp.kind = UB_STORE_J_READ; sp.run_count = 1; sp.op_count = 1;
 sp.ops[0].op = UB_UFS_OP_LIST; sp.ops[0].stick = UF_STICK_DIR; sp.ops[0].ram = ram;
 uf.job.hook.on_event = uf_job_event;
 if (ub_engage_submit(&sp, &uf.job.hook, &uf.job.id)) return;   /* refused (pool full): the next step tries again */
 uf.seq++;
 uf.job.live = 1; uf.job.kind = UF_JOB_LIST; uf.job.gen = gen; uf.job.seq = uf.seq; uf.job.n = 1; uf.job.at = now;
 if (relist) uf.relist = 1; else uf.phase = UF_LISTING;
}
static void uf_submit_reads(unsigned long long now) {
 struct ub_store_job_spec sp;
 static char stick[UB_UFS_OPS_MAX][UB_UFS_PATH_MAX + 64], ram[UB_UFS_OPS_MAX][UB_UFS_PATH_MAX + 1];
 uint64_t bytes = 0;
 uint8_t rows[UB_UFS_OPS_MAX];
 unsigned n = 0;
 memset(&sp, 0, sizeof sp);
 for (unsigned i = 0; i < uf.nrows && n < UB_UFS_OPS_MAX; i++) {
  struct uf_row *r = &uf.row[i];
  if (r->why != UB_FW_PENDING || r->staged || now < r->retry_at) continue;
  if (n && bytes + r->size > UB_UF_BATCH_MAX) break;
  snprintf(stick[n], sizeof stick[n], UF_STICK_DIR "/%s", r->leaf);
  snprintf(ram[n], sizeof ram[n], UB_UFS_RAM_PREFIX "uf.%u.%u", (unsigned)uf.seq, n);
  sp.ops[n].op = UB_UFS_OP_READ; sp.ops[n].stick = stick[n]; sp.ops[n].ram = ram[n];
  rows[n++] = (uint8_t)i; bytes += r->size;
 }
 if (!n) return;
 sp.kind = UB_STORE_J_READ; sp.run_count = 1; sp.op_count = (uint8_t)n;
 uf.job.hook.on_event = uf_job_event;
 if (ub_engage_submit(&sp, &uf.job.hook, &uf.job.id)) return;   /* refused: nothing counted, the next step tries again */
 uf.job.live = 1; uf.job.kind = UF_JOB_READ; uf.job.gen = uf.gen; uf.job.seq = uf.seq; uf.job.n = (uint8_t)n; uf.job.at = now;
 memcpy(uf.job.row, rows, n);
}
static void uf_launch(unsigned long long now) {
 char lib[192], newp[160], rep[160], seq[12], k[12];
 char *argv[] = {"fontcheck", "v1", lib, (char *)ub_library_subtext_sha256, seq, k, 0};
 for (unsigned i = 0; i < uf.nrows; i++) {
  struct uf_row *r = &uf.row[i];
  struct stat st;
  int font = -1, report = -1;
  pid_t pid;
  if (r->why != UB_FW_PENDING || !r->staged || now < r->retry_at) continue;
  if (!uf_library(lib, sizeof lib)) return;
  uf_name(newp, sizeof newp, "new", uf.seq, (int)i);
  uf_name(rep, sizeof rep, "report", uf.seq, (int)i);
  snprintf(seq, sizeof seq, "%u", (unsigned)uf.seq); snprintf(k, sizeof k, "%u", i);
  if ((font = open(newp, O_RDONLY | O_NOFOLLOW | O_CLOEXEC)) < 0 || fstat(font, &st) || !S_ISREG(st.st_mode) || (uint64_t)st.st_size != r->size) {
   if (font >= 0) close(font);
   r->why = UB_FW_UNREADABLE; r->staged = 0; (void)unlink(newp);    /* its size changed, or the copy is gone */
   continue;
  }
  (void)unlink(rep);
  report = open(rep, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
  pid = report < 0 ? -1 : uf.os->launch(font, report, argv);
  close(font);
  if (report >= 0) close(report);
  if (pid <= 0) {
   (void)unlink(rep);
   uf_retry(r, &r->check_tries, now, UB_FW_CHECK_FAILED);
   if (r->why != UB_FW_PENDING) { uf_unlink_name("new", uf.seq, (int)i); r->staged = 0; }
   return;
  }
  uf.child.pid = pid; uf.child.seq = uf.seq; uf.child.gen = uf.gen; uf.child.k = (uint8_t)i; uf.child.retired = 0; uf.child.killed = 0;
  uf.child.dev = (uint64_t)st.st_dev; uf.child.ino = (uint64_t)st.st_ino; uf.child.size = (uint64_t)st.st_size;
  uf.child.deadline = now + UB_UF_CHECK_MS; uf.child.at = now;
  return;
 }
}
/* every candidate final, nothing running: the RAM set is exactly this scan's OK rows */
static void uf_install(void) {
 const char *e;
 if (!ub_dir_open(&uf.dir, UF_DIR)) {
  while ((e = ub_dir_next(&uf.dir))) {
   int keep = 0;
   if (strlen(e) != UB_FONT_ID_HEX || !ub_font_id_ok(e)) continue;
   for (unsigned i = 0; i < uf.nrows && !keep; i++) {
    char id[UB_FONT_ID_HEX + 1];
    if (uf.row[i].why != UB_FW_OK) continue;
    ub_font_id_of(id, uf.row[i].sha); keep = !strcmp(id, e);
   }
   if (!keep) { char p[160]; snprintf(p, sizeof p, "%s/%s", UF_DIR, e); (void)unlink(p); }
  }
  ub_dir_close(&uf.dir);
 }
 uf.done_gen = uf.gen; uf.phase = UF_DONE;
}

/* ---- the index ---------------------------------------------------------------------------------------------- */
static void uf_index_zero(void) {
 if (!ub_bus_blob_none(&uf.index.ref)) ub_bus_blob_drop(&uf.index.ref);
 memset(&uf.index.ref, 0, sizeof uf.index.ref);
 uf.index.n = 0; uf.index.due = 0; uf.index.gen = 0;
 style_publish();
}
static uint8_t uf_state(struct ub_store_state_hdr *st, int lib) {
 int readable = st->media_state == UB_STORE_M_READABLE || st->media_state == UB_STORE_M_VERIFIED;
 if (uf.unavailable || !uf.started) return UB_FS_UNAVAILABLE;
 if (!readable) return UB_FS_NO_STICK;
 if (uf.phase == UF_FAILED || (uf.failed_gen && uf.failed_gen == st->media_gen)) return UB_FS_FAILED;
 if (uf.phase == UF_DONE) return UB_FS_DONE;
 if (!lib) return UB_FS_NO_ENGINE;
 if (uf.phase == UF_READING && uf.child.pid && !uf.child.retired) return UB_FS_CHECKING;
 return UB_FS_READING;
}
/* The rows as the room shows them: SAME_AS resolved over the final rows, each digest's lowest OK-or-same row the font. */
static uint32_t uf_index_build(uint8_t *out, uint8_t state) {
 struct ub_font_index_hdr h;
 unsigned n = 0;
 int rows = (uf.phase == UF_READING || uf.phase == UF_DONE) && ub_engage_gen_current(uf.gen);
 if (rows) n = uf.nrows;
 h.state = state; h.count = (uint8_t)n; h.more = (uint8_t)(rows ? (uf.more > 255u ? 255u : uf.more) : 0u);
 ub_font_index_put_hdr(out, &h);
 for (unsigned i = 0; i < n; i++) {
  const struct uf_row *r = &uf.row[i];
  struct ub_font_row w;
  memset(&w, 0, sizeof w);
  w.why = r->why;
  if (r->why == UB_FW_OK || r->why == UB_FW_SAME_AS) {
   unsigned first = i;
   for (unsigned j = 0; j < i; j++)
    if ((uf.row[j].why == UB_FW_OK || uf.row[j].why == UB_FW_SAME_AS) && !memcmp(uf.row[j].sha, r->sha, 32)) { first = j; break; }
   w.why = first == i ? UB_FW_OK : UB_FW_SAME_AS; w.same_as = (uint8_t)(first == i ? 0u : first);
   ub_font_id_of(w.id, r->sha);
   memcpy(w.name, uf.row[first].why == UB_FW_OK ? uf.row[first].name : r->name, sizeof w.name);
   if (!w.name[0]) for (unsigned j = 0; j < uf.nrows; j++) if (!memcmp(uf.row[j].sha, r->sha, 32) && uf.row[j].name[0]) { memcpy(w.name, uf.row[j].name, sizeof w.name); break; }
  }
  ub_font_file_put(w.file, (const uint8_t *)r->leaf, r->leaf_n);
  ub_font_index_put_row(out, i, &w);
 }
 return ub_font_index_bytes(n);
}
static void uf_index_step(unsigned long long now, struct ub_store_state_hdr *st, int lib) {
 static uint8_t b[UB_FONT_INDEX_MAX];
 struct ub_bus_blob_ref ref;
 uint32_t n = uf_index_build(b, uf_state(st, lib));
 if (n == uf.index.n && !memcmp(b, uf.index.bytes, n) && !uf.index.due) return;
 if (uf.index.due && now < uf.index.retry_at && n == uf.index.n && !memcmp(b, uf.index.bytes, n)) return;
 if (ub_bus_blob_put(b, n, &ref)) {   /* no slot: the published ref stays (this attachment's), tried again each second */
  if (!uf.index.due) ub_log(ID, UB_ALWAYS, "fonts from the USB stick: their list could not be published; tried again every second");
  memcpy(uf.index.bytes, b, n); uf.index.n = n;
  uf.index.due = 1; uf.index.retry_at = now + UF_INDEX_RETRY_MS;
  return;
 }
 if (!ub_bus_blob_none(&uf.index.ref)) ub_bus_blob_drop(&uf.index.ref);
 uf.index.ref = ref; uf.index.gen = uf.gen; uf.index.due = 0;
 memcpy(uf.index.bytes, b, n); uf.index.n = n;
 style_publish();
}
static void uf_topic_fonts(struct ub_bus_blob_ref *out) { *out = uf.index.ref; }
/* engage's dump (module.c bus_dump): the owner's state, the index as last built (its header through the codec) and
 * every row with its evidence; file names display-safe (ub_font_file_put), as the index carries them. */
static void uf_dump(struct ub_bus_json *j) {
 struct ub_font_index_hdr h;
 int have = uf.index.n && !ub_font_index_get(uf.index.bytes, uf.index.n, &h);
 ub_bus_json_begin(j, "user_fonts");
 ub_bus_json_bool(j, "started", uf.started); ub_bus_json_bool(j, "unavailable", uf.unavailable);
 ub_bus_json_u32(j, "phase", uf.phase); ub_bus_json_u32(j, "gen", uf.gen); ub_bus_json_u32(j, "seq", uf.seq);
 ub_bus_json_u32(j, "list_attempts", uf.attempts); ub_bus_json_u32(j, "list_ms", uf.list_ms); ub_bus_json_u32(j, "more", uf.more);
 ub_bus_json_bool(j, "index_published", !ub_bus_blob_none(&uf.index.ref));
 if (have) { ub_bus_json_u32(j, "index_state", h.state); ub_bus_json_u32(j, "index_rows", h.count); ub_bus_json_u32(j, "index_more", h.more); }
 ub_bus_json_array(j, "rows");
 for (unsigned i = 0; i < uf.nrows; i++) {
  const struct uf_row *r = &uf.row[i];
  char file[UB_FONT_FILE_BYTES], id[UB_FONT_ID_HEX + 1];
  ub_font_file_put(file, (const uint8_t *)r->leaf, r->leaf_n);
  ub_bus_json_begin(j, 0);
  ub_bus_json_str(j, "file", file); ub_bus_json_u32(j, "why", r->why); ub_bus_json_u64(j, "size", r->size);
  if (r->why == UB_FW_OK || r->why == UB_FW_SAME_AS) { ub_font_id_of(id, r->sha); ub_bus_json_str(j, "id", id); }
  ub_bus_json_str(j, "name", r->name);
  ub_bus_json_u32(j, "read_ms", r->read_ms); ub_bus_json_u32(j, "check_ms", r->check_ms); ub_bus_json_u32(j, "ft_used", r->ft_used);
  ub_bus_json_end(j);
 }
 ub_bus_json_end(j);
 ub_bus_json_end(j);
}

/* ---- the step (1 s) ------------------------------------------------------------------------------------------ */
static void uf_step(void) {
 struct ub_store_state_hdr st;
 char lib[192];
 unsigned long long now = uf.os->now();
 int libok, live;
 ub_engage_status(&st);
 if (!uf.started) { if (uf.unavailable) uf_index_step(now, &st, 0); return; }   /* the room says why: nothing else runs */
 libok = uf_library(lib, sizeof lib);
 /* 1: a scan whose attachment is gone (DONE and FAILED too) */
 if ((uf.phase != UF_IDLE || uf.gen) && !ub_engage_gen_current(uf.gen)) uf_retire();
 /* 2: the checker, reaped whatever the phase; its deadline */
 uf_reap();
 uf_deadline(now);
 /* 3: the listing */
 if (uf.phase == UF_LISTING && !uf.job.live) {
  if (uf.list_ready && !uf_listing()) uf.phase = UF_READING;
  else uf_list_failed(now);
 }
 /* 3b: a re-list's answer (the rows stayed shown meanwhile); a refresh asked: a finished scan listed again, a
  * failed attachment scanned again; during a scan it waits for the scan's end */
 if (uf.relist && !uf.job.live) {
  uf.relist = 0;
  if (uf.list_ready && !uf_relisting()) uf.phase = UF_READING;
  else { uf.list_ready = 0; uf.list_cls = -1; ub_log(ID, UB_ALWAYS, "fonts from the USB stick: listed again without an answer; the list stays"); }
 }
 if (uf.refresh_due && !uf.job.live && !uf.child.pid) {
  if (uf.phase == UF_DONE && ub_engage_gen_current(uf.gen)) { uf.refresh_due = 0; uf_submit_list(uf.gen, now, 1); }
  else if (uf.phase == UF_FAILED) { uf.refresh_due = 0; uf.failed_gen = 0; uf.attempts = 0; uf.retry_at = 0; uf.phase = UF_IDLE; }
  else if (uf.phase == UF_IDLE && !uf.gen) uf.refresh_due = 0;   /* nothing scanned yet: the scan lists anyway */
 }
 /* 4: new work */
 live = ub_engage_gen_current(uf.gen);
 if (uf.phase == UF_READING && live && !uf.child.pid) {
  int staged = 0, unread = 0;
  for (unsigned i = 0; i < uf.nrows; i++) {
   if (uf.row[i].why != UB_FW_PENDING) continue;
   if (uf.row[i].staged) staged = 1; else unread = 1;
  }
  if (staged) uf_launch(now);
  else if (unread && !uf.job.live) uf_submit_reads(now);
  else if (!unread && !uf.job.live) uf_install();
 }
 if (uf.phase == UF_IDLE && !uf.job.live && libok && now >= uf.retry_at &&
     (st.media_state == UB_STORE_M_READABLE || st.media_state == UB_STORE_M_VERIFIED) && st.media_gen &&
     st.media_gen != uf.done_gen && st.media_gen != uf.failed_gen)
  uf_submit_list(st.media_gen, now, 0);
 /* 5: the index */
 uf_index_step(now, &st, libok);
}
#ifdef UB_HOST_TEST
/* Tests: the process calls (launch, wait, kill, root) of the test, before uf_start. */
static void uf_test_os(const struct uf_os *os) { uf.os = os; }
#endif
#endif
