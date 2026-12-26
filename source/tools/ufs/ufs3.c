/* ufs, version 3: the store's stick tool (ABI: platform/store/ufs_abi.h;
 * record grammar:
 * platform/store/ufs_grammar.h).
 *
 *   ufs v3 <mode r|v> <token:8 hex> <expect:64 hex> <op>[!] <args>... (<= 4 ops)
 *
 * One run = one process = the ops below, all against the attachment named by the expected
 * identity. Every path-resolved provider call is preceded by a check.
 *
 * Three structural rules make the tool's records and exits correct by construction:
 *   - every record goes out through record(), which steps the shared grammar on the tool's own copy
 *     of the run first: a record the grammar refuses is never written (the run ends as if it were
 *     lost); a record that cannot be delivered ends the run at once: leave(), no further provider
 *     call and no further record;
 *   - every op ends through op_end(), which runs the post-check whenever a provider call happened
 *     since the last passing check (pv_* mark it), then writes P_END: a failed post-check makes the
 *     class 13 before the op's first target rename, 10 after it, and CLEANUP_UNVERIFIED after a
 *     verified replacement;
 *   - every exit after argv and descriptors were accepted goes through leave(), which settles the
 *     exit code by the grammar's rule (ub_ufs_gram_exit), 3 for a failed UFS_Init (no record), and
 *     10 or 14 after a lost record. tests/platform/store/ufs3_exit_scan.py enforces it on the source.
 * A handle is closed before its failure is recorded. fd 4 is the job's usb_owner.lock. The tool
 * never kills, never waits for anyone, never retries a call (the store's job backoff is the retry)
 * and is never killed by the store.
 *
 * Presence: "may this exact name exist" is never asked by enumerating a folder through
 * libufs (stock directory handles are shared, leak with their process and block
 * renames). It is one bracketed step: in mode v check, one raw walk of the parent folder on the
 * pinned volume, UFS_Stat of the name and of its .old, check; in mode r check, the two Stats, check.
 * A name counts as possibly present when either view shows it (stock Stat reports a malformed folder
 * as "no such name"). Writes and folders go only to owned destinations (ub_ufs_owned). Every
 * terminal failure prints one line on stderr (at most 8 per run) with the call's native code; an
 * expected absence prints none.
 * Only the list op enumerates, one user folder the store never writes: its handle lives inside that op
 * and is closed before any record and before any other provider call.
 *
 * All raw disk reads of the store happen here (tools/ufs/ufs3_disk.c): mode v compares the full
 * identity (sysfs plus the raw volume record) at every check; a mode-v probe whose expected
 * identity names no volume discovers it and reports it (P_VOLUME right before P_PROBE). Mode r
 * compares the sysfs identity only and never opens /dev/sdX.
 *
 * Built against the stock libc 2.20 and libufs.so, no libc headers, its own _start; with
 * platform/store/{writer,block_io,tie,raw,volume,ident}.c and tools/ufs/ufs3_{disk,os}.c. It is the one ufs tool the
 * store runs (generated/tools.c embeds it).
 */
#include <stddef.h>
#include <stdint.h>
#include "platform/store/ufs_abi.h"
#include "platform/store/ufs_grammar.h"
#include "platform/store/ident.h"
#include "platform/store/volume.h"
#include "platform/store/ufs_names.h"
#include "tools/ufs/ufs3_disk.h"
#include "tools/ufs/ufs3_os.h"

#include "platform/store/libufs_wrap.h"
#include "platform/store/usb_lock.h"
#include "platform/store/writer.h"

typedef unsigned int u32;
typedef unsigned long long u64;
extern int open(const char *path, int flags, ...);
extern long read(int fd, void *buf, unsigned long n);
extern long write(int fd, const void *buf, unsigned long n);
extern int close(int fd);
extern int rename(const char *from, const char *to);
extern int unlink(const char *path);
extern int flock(int fd, int op);
extern int *__errno_location(void);
extern void (*signal(int sig, void (*handler)(int)))(int);
/* exit_group: the _start block below on the player; the host test supplies its own */
extern void ufs3_exit(int code) __attribute__((noreturn));

#define T_O_RDONLY 0
#define T_O_WRONLY 1
#define T_O_CREAT 0x40
#define T_O_TRUNC 0x200
#define T_O_NONBLOCK 0x800
#define T_LOCK_EX 2
#define T_LOCK_NB 4
#define T_EINTR 4
#define T_EPIPE 32
#define T_SIGPIPE 13
#define U_RDONLY 0u
#define U_WRONLY 1u
#define U_CREAT 0x40u
#define U_TRUNC 0x200u
#define CHUNK 4096u

/* host tests point the identity at a directory standing for "/" */
#ifdef UB_HOST_TEST
const char *ufs3_root = "";
#else
static const char *const ufs3_root = "";
#endif

/* ---- run state --------------------------------------------------------------------------- */
struct run {
 struct ub_block_io io;
 char mode;
 u32 token;
 struct ub_ufs_media expect;  /* a discovering probe fills the volume in */
 struct ub_ufs_gram g;        /* the run as the store will parse it */
 uint8_t no_reader;           /* EPIPE seen: nobody classifies, records are no longer written */
 uint8_t op, op_code;         /* current op index and its enum ub_ufs_op */
 uint8_t renamed;             /* this op issued a target rename */
 uint8_t replaced;            /* this op recorded P_REPLACED */
 uint8_t check_failed;        /* a check failed: no further provider call in this run */
 uint8_t unchecked;           /* a provider call since the last passing check */
 uint8_t last_call;           /* that call */
 uint8_t inited;              /* UFS_Init done */
 uint8_t diags;               /* stderr lines written (at most DIAG_MAX) */
 u32 user_bytes;              /* user-file bytes this run staged (at most UB_UFS_USER_RUN_MAX) */
};
static struct run R;
struct ub_block_io *ub_writer_io(void) { return &R.io; }
static uint8_t src_buf[UB_UFS_FILE_MAX + 1], cmp_buf[UB_UFS_FILE_MAX + 1];
static uint8_t raw_buf[UB_UFS_ANCHOR_BYTES], lib_buf[UB_UFS_ANCHOR_BYTES];
static uint8_t provider_buf[1024] __attribute__((aligned(8)));   /* GetMediaInfo output (unused) */
static uint8_t stat_buf[UB_UFS_STAT_BYTES] __attribute__((aligned(8)));   /* UFS_Stat output, read byte-wise */
static uint8_t dirent_buf[UB_UFS_DIRENT_BYTES] __attribute__((aligned(8)));   /* UFS_ReadDir output, read byte-wise */

static unsigned slen(const char *s) { unsigned n = 0; while (s[n]) n++; return n; }
static int same(const char *a, const char *b) { while (*a && *a == *b) { a++; b++; } return *a == *b; }
static int prefix(const char *s, const char *p) { while (*p) if (*s++ != *p++) return 0; return 1; }
static int suffixed(char *out, unsigned cap, const char *a, const char *b) {
 unsigned n = slen(a), k = slen(b);
 if (n + k >= cap) return -1;
 for (unsigned i = 0; i < n; i++) out[i] = a[i];
 for (unsigned i = 0; i <= k; i++) out[n + i] = b[i];
 return 0;
}

/* ---- the one exit ----------------------------------------------------------------------------- */
enum { LEAVE_RUN = 0, LEAVE_LOST, LEAVE_NO_LAYER };
static int op_end(int cls, u32 aux);
/* Every exit after argv and descriptors were accepted. RUN: an op left open is ended first (its
 * post-check runs in op_end), then the code is the grammar's rule over the recorded ends; LOST: a
 * record could not be delivered or was refused: 10 after a target rename, else 14, nothing more;
 * NO_LAYER: UFS_Init failed (no record of this op). */
static void leave(int how) __attribute__((noreturn));
static void leave(int how) {
 if (how == LEAVE_LOST) ufs3_exit(R.renamed ? UB_UFS_UNKNOWN : UB_UFS_FAILED);
 if (how == LEAVE_NO_LAYER) ufs3_exit(UB_UFS_NO_LAYER);
 if (R.g.in_op) op_end(R.renamed ? UB_UFS_UNKNOWN : UB_UFS_FAILED, 0);
 ufs3_exit(ub_ufs_gram_exit(&R.g));
}

/* One record, whole, through the grammar, before the call it announces. Returns only when it was
 * written (or nobody reads any more: EPIPE). */
static void record(uint8_t phase, uint8_t call, int32_t rc, u32 aux) {
 struct ub_ufs_record r;
 uint8_t b[UB_UFS_RECORD_BYTES];
 long w;
 r.token = R.token; r.n = R.g.n; r.op = R.op; r.phase = phase; r.call = call; r.rc = rc; r.aux = aux;
 if (ub_ufs_gram_step(&R.g, &r)) leave(LEAVE_LOST);        /* never emit what the grammar refuses */
 if (R.no_reader) return;
 ub_ufs_record_put(b, &r);
 for (;;) {
  w = write(UB_UFS_FD_RECORDS, b, UB_UFS_RECORD_BYTES);
  if (w == (long)UB_UFS_RECORD_BYTES) return;
  if (w < 0 && *__errno_location() == T_EINTR) continue;
  if (w < 0 && *__errno_location() == T_EPIPE) { R.no_reader = 1; return; }
  leave(LEAVE_LOST);
 }
}
/* ---- diagnostics: one stderr line per terminal failure, at most DIAG_MAX ------------------------ */
#define DIAG_MAX 8u
static const char *const op_names[7] = {"?", "probe", "read", "load", "write", "mkdir", "list"};
static const char *const call_names[UB_UFS_C_COUNT] = {
 "NONE", "INIT", "MEDIAINFO", "ANCHOR_OPEN", "ANCHOR_READ", "ANCHOR_CLOSE", "OPENDIR", "READDIR", "CLOSEDIR",
 "OPEN_SRC", "READ", "CLOSE_SRC", "OPEN_OLD", "OPEN_NEW", "WRITE", "CLOSE_NEW", "OPEN_BACK", "READ_BACK",
 "CLOSE_BACK", "UNLINK_NEW", "ASIDE", "SYNC", "HOLD", "RENAME_R1", "RENAME_R2", "RENAME_BACK",
 "UNLINK_OLD", "MKDIR", "STAT", "RAW"};
static const char *const raw_kinds[6] = {"io", "io", "struct", "mirror", "cap", "identity"};   /* enum ub_vol_err */
struct line { unsigned n; char b[UB_UFS_PATH_MAX + 96]; };
static void put_s(struct line *l, const char *s) { while (*s && l->n < sizeof l->b - 1) l->b[l->n++] = *s++; }
static void put_u(struct line *l, u32 v) {                /* decimal without a division (no libgcc helper) */
 static const u32 pow10[10] = {1000000000u, 100000000u, 10000000u, 1000000u, 100000u, 10000u, 1000u, 100u, 10u, 1u};
 int started = 0;
 for (int i = 0; i < 10; i++) {
  char d = '0';
  while (v >= pow10[i]) { v -= pow10[i]; d++; }
  if (d != '0' || started || i == 9) { started = 1; if (l->n < sizeof l->b - 1) l->b[l->n++] = d; }
 }
}
static void put_hex(struct line *l, u32 v) {
 for (int i = 28; i >= 0 && l->n < sizeof l->b - 1; i -= 4) l->b[l->n++] = "0123456789abcdef"[(v >> i) & 15u];
}
/* "ufs3: op<i> <op> " (0 when the run's lines are spent) */
static int diag_begin(struct line *l) {
 if (R.diags >= DIAG_MAX) return 0;
 R.diags++;
 l->n = 0;
 put_s(l, "ufs3: op"); put_u(l, R.op); put_s(l, " "); put_s(l, op_names[R.op_code <= UB_UFS_OP_LIST ? R.op_code : 0]); put_s(l, " ");
 return 1;
}
static void diag_end(struct line *l, const char *path) {
 put_s(l, " "); put_s(l, path);
 l->b[l->n++] = '\n';
 if (write(2, l->b, l->n) < 0) {}                         /* best effort: stderr may be gone */
}
/* "ufs3: op<i> <op> <CALL> rc=<dec> (0x<hex>) <path>": the call's own native code */
static void diag_call(uint8_t call, int32_t rc, const char *path) {
 struct line l;
 if (!diag_begin(&l)) return;
 put_s(&l, call_names[call]); put_s(&l, " rc=");
 if (rc < 0) { put_s(&l, "-"); put_u(&l, 0u - (u32)rc); } else put_u(&l, (u32)rc);
 put_s(&l, " (0x"); put_hex(&l, (u32)rc); put_s(&l, ")");
 diag_end(&l, path);
}
/* "ufs3: op<i> <op> <what> <path>": a terminal failure without a failing call (a read-back that
 * differs, a RAM file that cannot be read or published) */
static void diag_note(const char *what, const char *path) {
 struct line l;
 if (diag_begin(&l)) { put_s(&l, what); diag_end(&l, path); }
}
/* A failed call without a proved refusal has aux 0. */
static void call_fail(uint8_t call, int32_t rc, const char *path) {
 diag_call(call, rc, path);
 record(UB_UFS_P_CALL_FAIL, call, -1, 0);
}
/* A raw volume read inside an op failed: "ufs3: op<i> <op> RAW <io|struct|mirror|cap|identity> <path>",
 * then its record. No check follows inside the step: nothing happened on the stick since its check. */
static void raw_fail(int kind, const char *path) {
 struct line l;
 if (diag_begin(&l)) { put_s(&l, "RAW "); put_s(&l, raw_kinds[kind >= 1 && kind <= 5 ? kind : 0]); diag_end(&l, path); }
 record(UB_UFS_P_CALL_FAIL, UB_UFS_C_RAW, -1, 0);
}
/* UFS_Init once, when the first op needs the provider. Failing: no record, exit 3. */
static void provider(void) {
 if (R.inited) return;
 for (unsigned k=0;k<R.g.c.count;k++) if (ub_ufs_op_writes(R.g.c.opc[k])) {
  if (!ub_usb_clear(UB_UFS_FD_LOCK) || ub_writer_prepare()!=UB_APPLIED) leave(LEAVE_NO_LAYER);
  break;
 }
 if (UB_TRANSFER(UFS_Init())) leave(LEAVE_NO_LAYER);
 R.inited = 1;
}

/* ---- provider calls of the ops (each marks that a check is owed) --------------------------------- */
static void owe(uint8_t call) { R.unchecked = 1; R.last_call = call; }
static int pv_open(uint8_t call, const char *p, u32 fl, u32 mode, u32 *h) { owe(call); return UB_ACQUIRE(UFS_Open(p, fl, mode, h),UFS_Close(*h)); }
static int pv_read(uint8_t call, u32 h, void *b, u64 n, u64 *d) { owe(call); return UB_TRANSFER(UFS_Read(h, b, n, d)); }
static int pv_write(u32 h, const void *b, u64 n, u64 *d) { owe(UB_UFS_C_WRITE); return UB_TRANSFER(UFS_Write(h, b, n, d)); }
static int pv_close(uint8_t call, u32 h) { owe(call); return UB_TRANSFER(UFS_Close(h)); }
static int pv_sync(void) { owe(UB_UFS_C_SYNC); return UB_TRANSFER(UFS_SyncMedia("/mnt/usb")); }
static int pv_stat(const char *p, void *st) { owe(UB_UFS_C_STAT); return UB_TRANSFER(UFS_Stat(p, st)); }
static int pv_rename(uint8_t call, const char *a, const char *b) { owe(call); return UB_TRANSFER(UFS_Rename(a, b)); }
static int pv_unlink(uint8_t call, const char *p) { owe(call); return UB_TRANSFER(UFS_Unlink(p)); }
static int pv_mkdir(const char *p) { owe(UB_UFS_C_MKDIR); return UB_TRANSFER(UFS_MkDir(p, 0700u)); }
static int pv_opendir(const char *p, u32 *h) { owe(UB_UFS_C_OPENDIR); return UB_ACQUIRE(UFS_OpenDir(p, h),UFS_CloseDir(*h)); }
static int pv_readdir(u32 h, void *e, void **res) { owe(UB_UFS_C_READDIR); return UB_TRANSFER(UFS_ReadDir(h, e, res)); }
static int pv_closedir(u32 h) { owe(UB_UFS_C_CLOSEDIR); return UB_TRANSFER(UFS_CloseDir(h)); }

/* ---- checks -------------------------------------------------------- */
/* The identity now against the expected one: mode r the sysfs part, mode v the full identity.
 * 1 same; else *mm. */
static int same_identity(int *mm) {
 struct ub_ufs_media k;
 int raw_ok = 1, st;
 if (R.mode == UB_UFS_MODE_VERIFIED && (R.expect.flags & UB_UFS_ID_VOLUME)) st = ufs3_identity(ufs3_root, &k, &raw_ok);
 else st = ub_ident_sysfs(ufs3_root, &k);
 if (st == UB_IDENT_NONE || st == UB_IDENT_AMBIGUOUS) { *mm = UB_UFS_MM_DISKS; return 0; }
 if (st != UB_IDENT_READABLE || !ub_ident_sysfs_same(&R.expect, &k)) { *mm = UB_UFS_MM_KERNEL; return 0; }
 if (!raw_ok) { *mm = UB_UFS_MM_RAW; return 0; }
 if ((R.expect.flags & UB_UFS_ID_VOLUME) && R.mode == UB_UFS_MODE_VERIFIED && !ub_ufs_media_same(&R.expect, &k)) {
  *mm = UB_UFS_MM_KERNEL; return 0;
 }
 return 1;
}
/* A discovering probe: the volume of the disk the sysfs sample named. 0 found (R.expect now names
 * it), else a mismatch code (a raw read error MM_RAW, retried; a structure without exactly one
 * supported volume MM_UNVERIFIABLE). */
static int discover(void) {
 struct ub_ufs_media k;
 int raw_ok, st = ufs3_identity(ufs3_root, &k, &raw_ok);
 if (st == UB_IDENT_NONE || st == UB_IDENT_AMBIGUOUS) return UB_UFS_MM_DISKS;
 if (st != UB_IDENT_READABLE || !ub_ident_sysfs_same(&R.expect, &k)) return UB_UFS_MM_KERNEL;
 if (!raw_ok) return UB_UFS_MM_RAW;
 if (!ub_ufs_media_verifiable(&k)) return UB_UFS_MM_UNVERIFIABLE;
 R.expect = k;
 return 0;
}
/* The check before or after `call`: 1 passed. The run's first check is its probe: in mode v the
 * full tie (discovering the volume first when the expected identity names none); it records
 * P_PROBE (a probe op: P_VOLUME right before it). A failure records P_CHECK_FAIL; the run then
 * makes no further provider call. */
static int check(uint8_t call) {
 int mm = 0;
 u32 compared = 0;
 int full = !R.g.probe_seen && R.mode == UB_UFS_MODE_VERIFIED;
 if (R.check_failed) return 0;
 if (!same_identity(&mm)) goto fail;                       /* K1 (sysfs only while discovering) */
 if (full && !(R.expect.flags & UB_UFS_ID_VOLUME) && (mm = discover()) != 0) goto fail;
 if (UB_TRANSFER(UFS_GetMediaInfo("/mnt/usb", provider_buf))) { mm = UB_UFS_MM_VENDOR; goto fail; }
 if (full && (mm = ub_raw_tie(ufs3_workspace(),ufs3_root,&R.expect,raw_buf,lib_buf,&compared)) != 0) goto fail;
 if (!same_identity(&mm)) { if (mm == UB_UFS_MM_KERNEL || mm == UB_UFS_MM_DISKS) mm = UB_UFS_MM_BRACKET; goto fail; }
 if (!R.g.probe_seen) {
  if (full && R.op_code == UB_UFS_OP_PROBE) record(UB_UFS_P_VOLUME, UB_UFS_C_NONE, (int32_t)R.expect.vol_lba, R.expect.vbr_digest);
  record(UB_UFS_P_PROBE, call, full ? (int32_t)R.expect.fs : 0, full ? compared : 0);
 }
 R.unchecked = 0;
 return 1;
fail:
 R.check_failed = 1;
 record(UB_UFS_P_CHECK_FAIL, call, 0, (u32)mm);
 return 0;
}
/* The class when the op stops on a failed check: 13 before its first target rename, 10 after. */
static int lost(void) { return R.renamed ? UB_UFS_UNKNOWN : UB_UFS_CONTINUITY; }
/* Every op ends here: the post-check of any provider call since the last passing check, then P_END. */
static int op_end(int cls, u32 aux) {
 if (R.unchecked && !R.check_failed && !check(R.last_call)) {
  if (R.replaced) aux = UB_UFS_END_CLEANUP_UNVERIFIED;   /* DONE stays: the replacement was verified */
  else cls = lost();
 }
 R.unchecked = 0;
 record(UB_UFS_P_END, UB_UFS_C_NONE, cls, aux);
 return cls;
}

/* ---- names: platform/store/ufs_names.h (shared with tools/sftp) ---------------------------------- */
/* ---- presence ----------------------------------------------------------------------------------- */
struct seen { const char *name; int bits; };
/* The raw walk's leaf matcher: the display name (the valid long name, else the 8.3 name: what a
 * listing shows) through matching_names, and the 8.3 name exactly. Never touches the volume. */
static int raw_name(void *ctx, const char *lfn, size_t lfn_len, const char *sfn, size_t sfn_len, const struct ub_vol_entry *e) {
 struct seen *m = ctx;
 (void)sfn_len; (void)e;
 m->bits |= lfn_len ? ub_un_exact_names(lfn, m->name) | ub_un_exact_names(sfn, m->name) : ub_un_matching_names(sfn, m->name);
 return 0;
}
/* Stat of one name: rc 0 sets bit (*mode its type bits), UB_UFS_ENOENT sets nothing, anything else is
 * a failure (recorded; -1). */
static int stat_bits(const char *path, int bit, int *bits, u32 *mode) {
 int rc;
 for (unsigned i = 0; i < sizeof stat_buf; i++) stat_buf[i] = 0;
 rc = pv_stat(path, stat_buf);
 if (rc == UB_UFS_ENOENT) return 0;
 if (rc) { call_fail(UB_UFS_C_STAT, rc, path); return -1; }
 *bits |= bit;
 if (mode) *mode = ub_ufs_get32(stat_buf + UB_UFS_STAT_MODE_OFF) & UB_UFS_S_IFMT;
 return 0;
}
/* The folder of a stick path relative to /mnt/usb ("" the root) and its last name. */
static int split(const char *path, char *dir, const char **name) {
 unsigned n = slen(path), i, base = sizeof UB_UFS_STICK_PREFIX - 1;
 for (i = n; i > base && path[i - 1] != '/'; i--) {}
 if (i < base || i >= n || i - base > UB_UFS_PATH_MAX) return -1;
 for (unsigned j = base; j + 1 < i; j++) dir[j - base] = path[j];
 dir[i > base ? i - base - 1 : 0] = 0;
 *name = path + i;
 return 0;
}
/* The presence line: "ufs3: op<i> presence <path> raw=<bits> stat=<bits>" */
static void diag_views(const char *path, int raw, int st) {
 struct line l;
 l.n = 0;
 if (R.diags >= DIAG_MAX) return;
 R.diags++;
 put_s(&l, "ufs3: op"); put_u(&l, R.op); put_s(&l, " presence "); put_s(&l, path);
 put_s(&l, " raw="); put_u(&l, (u32)raw); put_s(&l, " stat="); put_u(&l, (u32)st);
 l.b[l.n++] = '\n';
 if (write(2, l.b, l.n) < 0) {}
}
/* May path exist? *bits = raw view | Stat view (UB_UN_TARGET, UB_UN_PREVIOUS; UB_UN_PARKED from the raw view only);
 * *prev_mode: the type bits Stat gave n.old (0 when absent). 0 decided; -1 a call failed (recorded:
 * a Stat failure owes the caller's op_end its check, a raw failure owes nothing);
 * -2 a check failed (recorded). The presence line goes out when the views disagree, or when
 * the answer shows a bit of `blocking` (the caller must refuse: the line is why). */
static int presence(const char *path, int blocking, int *bits, u32 *prev_mode) {
 char old[UB_UFS_PATH_MAX + 1], dir[UB_UFS_PATH_MAX + 1];
 const char *name;
 struct seen raw = {0, 0};
 int st = 0;
 *bits = 0; *prev_mode = 0;
 if (suffixed(old, sizeof old, path, ".old") || split(path, dir, &name)) return -1;   /* fit: checked by parse */
 raw.name = name;
 if (R.mode == UB_UFS_MODE_VERIFIED) {
  struct ufs3_raw dev;
  struct ub_vol vol;
  int kind, rc;
  if (!check(UB_UFS_C_RAW)) return -2;
  kind = ufs3_vol_open(0,ufs3_root, &R.expect, &dev, &vol);
  if (kind) { raw_fail(kind, path); return -1; }
  rc = ub_vol_walk_path(&vol, dir, raw_name, &raw);
  kind = vol.err;
  ufs3_raw_close(&dev);
  if (rc == -1) { raw_fail(kind, path); return -1; }      /* -2: the folder is a file: no names under it */
 } else if (!check(UB_UFS_C_STAT)) return -2;
 if (stat_bits(path, UB_UN_TARGET, &st, 0) || stat_bits(old, UB_UN_PREVIOUS, &st, prev_mode)) return -1;
 if (!check(UB_UFS_C_STAT)) return -2;
 *bits = raw.bits | st;
 if (R.mode == UB_UFS_MODE_VERIFIED && ((raw.bits & (UB_UN_TARGET | UB_UN_PREVIOUS)) != st || (*bits & blocking))) diag_views(path, raw.bits, st);
 return 0;
}
/* W1b's raw read-back: the staged file on the raw volume. 0 equal to src_buf, 1 absent, not a
 * regular file, another size or other bytes, -1 a raw error (*kind). Reads into cmp_buf. */
static int raw_readback(const char *temp, u32 len, int *kind) {
 struct ufs3_raw dev;
 struct ub_vol vol;
 struct ub_vol_entry e;
 u32 got = 0;
 int rc;
 *kind = ufs3_vol_open(0,ufs3_root, &R.expect, &dev, &vol);
 if (*kind) return -1;
 rc = ub_vol_lookup_path(&vol, temp + sizeof UB_UFS_STICK_PREFIX - 1, &e);
 if (rc == 0 && !e.dir && e.size == len) rc = vol.fs->read(&vol, &e, cmp_buf, len, &got) ? -1 : 0;
 else if (rc == 0) rc = 1;
 *kind = vol.err;
 ufs3_raw_close(&dev);
 if (rc) return rc < 0 ? -1 : 1;
 if (got != len) return 1;
 for (u32 i = 0; i < len; i++) if (cmp_buf[i] != src_buf[i]) return 1;
 return 0;
}

/* ---- RAM side ------------------------------------------------------------------------------ */
/* W1a: the RAM source whole, before the stick and before UFS_Init: a regular file (a FIFO, device
 * or folder is refused without reading), at most 1 MiB by its 64-bit size; the read stays bounded
 * whatever the size said. Bytes, or -1 unreadable / not a regular file, -2 over the limit. */
static long ram_load(const char *path, uint8_t *buf) {
 int fd = open(path, T_O_RDONLY | T_O_NONBLOCK);      /* a FIFO never blocks the open */
 struct ufs3_stat st;
 long n, total = 0;
 if (fd < 0) return -1;
 if (ufs3_fstat(fd, &st) || (st.mode & UFS3_S_IFMT) != UFS3_S_IFREG) { close(fd); return -1; }
 if (st.size > (int64_t)UB_UFS_FILE_MAX) { close(fd); return -2; }
 while ((n = read(fd, buf + total, (unsigned long)(UB_UFS_FILE_MAX + 1 - (u32)total))) > 0) {
  total += n;
  if (total > (long)UB_UFS_FILE_MAX) { close(fd); return -2; }
 }
 close(fd);
 return n < 0 ? -1 : total;
}
#ifdef UB_HOST_TEST
u32 ufs3_ram_write_cap;                                   /* host tests: each RAM write() at most this many bytes */
int ufs3_ram_eintr;                                       /* host tests: the next RAM write()s fail with EINTR */
static long ram_write(int fd, const uint8_t *b, u32 n) {
 if (ufs3_ram_eintr > 0) { ufs3_ram_eintr--; *__errno_location() = T_EINTR; return -1; }
 return write(fd, b, ufs3_ram_write_cap && n > ufs3_ram_write_cap ? ufs3_ram_write_cap : n);
}
#else
static long ram_write(int fd, const uint8_t *b, u32 n) { return write(fd, b, n); }
#endif
/* All n bytes to fd: EINTR retried, a positive short write completed. 0 ok, -1 failed. */
static int ram_write_all(int fd, const uint8_t *buf, u32 n) {
 u32 done = 0;
 while (done < n) {
  long w = ram_write(fd, buf + done, n - done);
  if (w < 0 && *__errno_location() == T_EINTR) continue;
  if (w <= 0) return -1;
  done += (u32)w;
 }
 return 0;
}
/* Publishes buf as path (<path>.ufs, then rename). 0 ok. */
static int ram_store(const char *path, const uint8_t *buf, u32 n) {
 char temp[UB_UFS_PATH_MAX + 8];
 int fd;
 if (suffixed(temp, sizeof temp, path, ".ufs")) return -1;
 fd = ufs3_open_ram_temp(temp);
 if (fd < 0) return -1;
 if (ram_write_all(fd, buf, n)) { close(fd); unlink(temp); return -1; }
 if (close(fd) || rename(temp, path)) { unlink(temp); return -1; }
 return 0;
}

/* ---- ops: each ends only through op_end ---------------------------------------------------------- */
/* Streams the open stick file to fd in chunks of at most UB_UFS_READ_CHUNK (through cmp_buf): 0
 * copied (*n bytes), 1 more than max, -1 a read error (*native: the read's code), -2 a RAM write
 * failed. Records nothing: the caller closes the handle first, then records. */
static int stick_copy(u32 h, int fd, u32 max, u32 *n, int *native) {
 u64 done;
 *n = 0;
 *native = 0;
 for (;;) {
  u32 want = max + 1u - *n;                                 /* *n <= max here: at least 1 */
  if (want > UB_UFS_READ_CHUNK) want = UB_UFS_READ_CHUNK;
  done = 0;
  if ((*native = pv_read(UB_UFS_C_READ, h, cmp_buf, (u64)want, &done)) != 0) return -1;
  if (!done) return 0;
  if (done > (u64)want) return -1;
  *n += (u32)done;
  if (*n > max) return 1;
  if (ram_write_all(fd, cmp_buf, (u32)done)) return -2;
 }
}
/* Reads the whole open stick file into cmp_buf (write's read-back). 0 ok (*n), 1 too large, -1 error
 * (*native: the read's code). Records nothing: the caller closes the handle first, then records. */
static int stick_read(uint8_t call, u32 h, u32 *n, int *native) {
 u64 done;
 *n = 0;
 *native = 0;
 for (;;) {
  done = 0;
  u32 want=UB_UFS_FILE_MAX+1-*n;
  if (want>UB_UFS_READ_CHUNK) want=UB_UFS_READ_CHUNK;
  if ((*native = pv_read(call, h, cmp_buf + *n, want, &done)) != 0) return -1;
  if (!done) return 0;
  if (done > want) return -1;
  *n += (u32)done;
  if (*n > UB_UFS_FILE_MAX) return 1;
 }
}
/* Same READ records and continuity brackets as a mounted read. This variant
 * only addresses an exact key in the pinned raw volume. The bounded prefix
 * stays private until the full post-check has passed. */
static int exact_read(const char *key, u32 len, u64 size, const char *to, int sync) {
 struct ufs3_raw raw;
 struct ub_vol vol;
 struct ub_vol_entry file;
 u32 got = 0;
 int kind = ufs3_vol_open(0,ufs3_root,&R.expect,&raw,&vol);
 if (kind) { raw_fail(kind,"metadata"); return UB_UFS_FAILED; }
 int found = sync ? ub_vol_lookup_sync(&vol,key,len,&file) : ub_vol_lookup_path_utf8(&vol,key,len,&file);
 int cls = UB_UFS_FAILED;
 if (found < 0) kind = vol.err;
 else if (found) cls = UB_UFS_ABSENT;
 else if (file.dir || !file.vdl_ok || (!sync && file.size != size)) kind = UB_VOL_E_STRUCT;
 else if (sync && file.size > UB_UFS_SYNC_MAX) cls = UB_UFS_TOO_LARGE;
 else {
  u32 want = file.size < UB_UFS_READ_CHUNK ? (u32)file.size : UB_UFS_READ_CHUNK;
  if (vol.fs->read(&vol,&file,cmp_buf,want,&got) || got != want) kind = vol.err ? vol.err : UB_VOL_E_IO;
  else cls = UB_UFS_DONE;
 }
 ufs3_raw_close(&raw);
 if (kind) { raw_fail(kind,"metadata"); return UB_UFS_FAILED; }
 if (!check(UB_UFS_C_CLOSE_SRC)) return lost();
 if (cls == UB_UFS_DONE && ram_store(to,cmp_buf,got)) return UB_UFS_FAILED;
 return cls;
}

/* A mounted Stat and a complete raw observation refer to one unchanged name.
 * No sector survives a mutation. Every caller already owns LOCK_EX. */
struct file_view { int kind; struct ub_vol_name name; };
static int view(const char *path, struct file_view *f) {
 struct ufs3_raw raw;
 struct ub_vol v;
 int rc, kind;
 if (!check(UB_UFS_C_STAT)) return 0;
 for (unsigned i=0; i<sizeof stat_buf; i++) stat_buf[i]=0;
 rc = pv_stat(path,stat_buf);
 if (rc && rc!=UB_UFS_ENOENT) { call_fail(UB_UFS_C_STAT,rc,path); return 0; }
 if (!check(UB_UFS_C_STAT)) return 0;
 kind = ufs3_vol_open(1,ufs3_root,&R.expect,&raw,&v);
 if (kind) { raw_fail(kind,path); return 0; }
 f->kind = ub_vol_inspect(&v,path+sizeof UB_UFS_STICK_PREFIX-1,rc,
                          ub_ufs_get32(stat_buf+UB_UFS_STAT_MODE_OFF),
                          ub_ufs_get64(stat_buf+UB_UFS_STAT_SIZE_OFF),0,&f->name);
 ufs3_raw_close(&raw);
 if (f->kind==UB_VOL_UNKNOWN) { raw_fail(v.err,path); return 0; }
 return 1;
}
static int regular(const struct file_view *f) {
 return f->kind==UB_VOL_LOCAL || f->kind==UB_VOL_EMPTY || f->kind==UB_VOL_SHARED;
}
/* read and load: streamed to <to>.ufs (opened right after the stick file opened), renamed to <to>
 * only after the handle was closed and the check after it passed; any other end removes <to>.ufs.
 * The limit: a user file ub_ufs_read_max and the run's remaining UB_UFS_USER_RUN_MAX, every other
 * path UB_UFS_FILE_MAX. A RAM failure without a provider failure ends 14 with the "RAM" line only. */
static int op_read(const char *from, const char *to, int load, unsigned exact, u32 len, u64 size) {
 char old[UB_UFS_PATH_MAX + 1], temp[UB_UFS_PATH_MAX + 8];
 const char *src = from;
 u32 h, n = 0, prev_mode, max = UB_UFS_FILE_MAX;
 int rc, closed, native = 0, bits, p, fd = -1, cls, user = !exact && !load && ub_ufs_user_file(from), temp_ok, published = 0;
 if (!check(UB_UFS_C_OPEN_SRC)) return op_end(lost(), 0);
 if (exact) return op_end(exact_read(from,len,size,to,exact == UB_UFS_SYNC),0);
 if (!load) max = ub_ufs_read_max(from);                  /* one rule per path class (ufs_abi.h) */
 if ((rc = pv_open(UB_UFS_C_OPEN_SRC, from, U_RDONLY, 0, &h)) != 0) {
  if (rc==(int)0xffffd7bdu) {
   diag_call(UB_UFS_C_OPEN_SRC,rc,from);
   if (!check(UB_UFS_C_STAT)) return op_end(lost(),0);
   return op_end(UB_UFS_FAILED,0);
  }
  p = presence(from, 0, &bits, &prev_mode);              /* its check is the open's post-check */
  if (p == -2) return op_end(lost(), 0);
  if (p == -1) return op_end(UB_UFS_FAILED, 0);
  if (!bits) return op_end(UB_UFS_ABSENT, 0);
  if (!load || R.mode != UB_UFS_MODE_VERIFIED || bits != UB_UN_PREVIOUS || prev_mode != UB_UFS_S_IFREG ||
      suffixed(old, sizeof old, from, ".old")) {
   diag_call(UB_UFS_C_OPEN_SRC, rc, from);                 /* it may be there and did not open */
   return op_end(UB_UFS_FAILED, 0);
  }
  struct file_view target, prior, stage;
  if (suffixed(temp,sizeof temp,from,".new") || !view(from,&target) || target.kind!=UB_VOL_ABSENT ||
      !view(old,&prior) || !regular(&prior) || !view(temp,&stage)) return op_end(R.check_failed ? lost() : UB_UFS_FAILED,0);
  if (stage.kind==UB_VOL_ABSENT) return op_end(UB_UFS_ABSENT,0);
  if (!regular(&stage)) return op_end(UB_UFS_FAILED,0);
  if (!check(UB_UFS_C_OPEN_OLD)) return op_end(lost(), 0);
  record(UB_UFS_P_FROM_OLD, UB_UFS_C_OPEN_OLD, 0, 0);
  src = old;
  if ((rc = pv_open(UB_UFS_C_OPEN_OLD, old, U_RDONLY, 0, &h)) != 0) { call_fail(UB_UFS_C_OPEN_OLD, rc, old); return op_end(UB_UFS_FAILED, 0); }
 }
 if (user && max > UB_UFS_USER_RUN_MAX - R.user_bytes) max = UB_UFS_USER_RUN_MAX - R.user_bytes;   /* the run's budget */
 temp_ok = !suffixed(temp, sizeof temp, to, ".ufs");          /* fits: checked by parse */
 if (temp_ok) fd = ufs3_open_ram_temp(temp);
 rc = fd >= 0 ? stick_copy(h, fd, max, &n, &native) : -2;
 closed = pv_close(UB_UFS_C_CLOSE_SRC, h);                 /* the handle first, then its records */
 if (rc == -1) call_fail(UB_UFS_C_READ, native, src);
 if (closed) call_fail(UB_UFS_C_CLOSE_SRC, closed, src);
 if (!check(UB_UFS_C_CLOSE_SRC)) { cls = lost(); goto out; }
 if (rc == -1 || closed) { if (rc == -2) diag_note("RAM", to); cls = UB_UFS_FAILED; goto out; }
 if (rc == 1) { cls = UB_UFS_TOO_LARGE; goto out; }
 if (rc == -2) { diag_note("RAM", to); cls = UB_UFS_FAILED; goto out; }
 rc = close(fd);
 fd = -1;
 if (rc || rename(temp, to)) { diag_note("RAM", to); cls = UB_UFS_FAILED; goto out; }
 published = 1;
 if (user) R.user_bytes += n;
 cls = UB_UFS_DONE;
out:
 if (fd >= 0) close(fd);
 if (temp_ok && !published) unlink(temp);
 return op_end(cls, 0);
}
/* list (a user folder, mode r or v): its entries into a UFSL listing at <to> (ufs_abi.h). The
 * directory handle lives inside the enumeration alone: it is closed before any record and before
 * any Stat (stock directory slots are shared by path, without an owner, and leak with a process that
 * ends holding one). A folder that is not there (OpenDir failed and Stat says no such name) is a
 * complete, empty listing. Every entry is validated before it is used; "." and ".." are dropped. */
static int op_list(const char *dir, const char *to) {
 struct ub_ufs_list_hdr hd = {0, 0, 0, 0, 0};
 char path[UB_UFS_PATH_MAX + 1];
 const char *name;
 uint8_t *out = cmp_buf, *p;
 u32 h, calls = 0, dlen = slen(dir), len, nl;
 int rc, closed;
 if (!check(UB_UFS_C_OPENDIR)) return op_end(lost(), 0);
 if ((rc = pv_opendir(dir, &h)) != 0) {
  int st;
  if (!check(UB_UFS_C_STAT)) return op_end(lost(), 0);
  for (unsigned i = 0; i < sizeof stat_buf; i++) stat_buf[i] = 0;
  st = pv_stat(dir, stat_buf);
  if (st == UB_UFS_ENOENT && rc!=(int)0xffffd7bdu) {           /* no such folder: nothing listed */
   if (!check(UB_UFS_C_STAT)) return op_end(lost(), 0);
   ub_ufs_list_put_header(out, &hd);
   if (ram_store(to, out, UB_UFS_LIST_HDR)) { diag_note("RAM", to); return op_end(UB_UFS_FAILED, 0); }
   return op_end(UB_UFS_DONE, 0);
  }
  call_fail(UB_UFS_C_OPENDIR, rc, dir);                         /* the folder may be there: op_end checks */
  if (st) diag_call(UB_UFS_C_STAT, st, dir);
  else if ((ub_ufs_get32(stat_buf + UB_UFS_STAT_MODE_OFF) & UB_UFS_S_IFMT) != UB_UFS_S_IFDIR) diag_note("is a file", dir);
  return op_end(UB_UFS_FAILED, 0);
 }
 for (;;) {
  void *res = 0;
  if (calls == UB_UFS_LIST_SCAN_MAX) { hd.truncated = 1; break; }   /* bounded under the lock */
  calls++;
  for (unsigned i = 0; i < sizeof dirent_buf; i++) dirent_buf[i] = 0;
  rc = pv_readdir(h, dirent_buf, &res);
  if (rc == UB_UFS_READDIR_SKIP && hd.skipped < UB_UFS_LIST_SKIPS) { hd.skipped++; continue; }
  if (rc) {                                                      /* the handle first, then its records */
   closed = pv_closedir(h);
   call_fail(UB_UFS_C_READDIR, rc, dir);
   if (closed) call_fail(UB_UFS_C_CLOSEDIR, closed, dir);
   return op_end(UB_UFS_FAILED, 0);
  }
  if (!res) break;
  name = (const char *)dirent_buf + UB_UFS_DIRENT_NAME_OFF;
  len = (u32)dirent_buf[UB_UFS_DIRENT_LEN_OFF] | ((u32)dirent_buf[UB_UFS_DIRENT_LEN_OFF + 1] << 8);
  for (nl = 0; nl < UB_UFS_DIRENT_BYTES - UB_UFS_DIRENT_NAME_OFF && name[nl]; nl++) {}
  if (name[0] == '.' && (nl == 1 || (nl == 2 && name[1] == '.'))) continue;
  hd.seen++;
  if (len < 1 || len >= UB_UFS_LIST_NAME || nl != len) { hd.unusable++; continue; }   /* length and name disagree */
  if (hd.count == UB_UFS_LIST_MAX) continue;
  {
   struct ub_ufs_list_entry e;
   e.size = 0;
   e.kind = dirent_buf[UB_UFS_DIRENT_TYPE_OFF] == UB_UFS_DIRENT_DIR ? UB_UFS_LK_DIR : UB_UFS_LK_FILE;   /* a file pending its Stat */
   e.name_len = (uint16_t)len;
   for (u32 k = 0; k < len; k++) e.name[k] = name[k];
   ub_ufs_list_put_entry(out + UB_UFS_LIST_HDR + hd.count * UB_UFS_LIST_ENTRY, &e);
   hd.count++;
  }
 }
 if ((closed = pv_closedir(h)) != 0) { call_fail(UB_UFS_C_CLOSEDIR, closed, dir); return op_end(UB_UFS_FAILED, 0); }
 if (!check(UB_UFS_C_CLOSEDIR)) return op_end(lost(), 0);       /* the handle-bound sequence's post-check */
 if (hd.seen - hd.unusable > hd.count) hd.truncated = 1;
 for (u32 i = 0; i < hd.count; i++) {                          /* one Stat per listed file, no handle open */
  int st;
  u64 size;
  p = out + UB_UFS_LIST_HDR + i * UB_UFS_LIST_ENTRY;
  if (p[8] != UB_UFS_LK_FILE) continue;
  nl = (u32)p[10] | ((u32)p[11] << 8);
  if (dlen + 1u + nl > UB_UFS_PATH_MAX) { p[8] = UB_UFS_LK_OTHER; continue; }
  for (u32 k = 0; k < dlen; k++) path[k] = dir[k];
  path[dlen] = '/';
  for (u32 k = 0; k < nl; k++) path[dlen + 1 + k] = (char)p[12 + k];
  path[dlen + 1 + nl] = 0;
  for (unsigned k = 0; k < sizeof stat_buf; k++) stat_buf[k] = 0;
  st = pv_stat(path, stat_buf);
  if (st && st != UB_UFS_ENOENT) { call_fail(UB_UFS_C_STAT, st, path); return op_end(UB_UFS_FAILED, 0); }
  size = ub_ufs_get64(stat_buf + UB_UFS_STAT_SIZE_OFF);
  if (st || (ub_ufs_get32(stat_buf + UB_UFS_STAT_MODE_OFF) & UB_UFS_S_IFMT) != UB_UFS_S_IFREG || size > (1ull << 63)) {
   p[8] = UB_UFS_LK_OTHER;
   continue;
  }
  ub_ufs_put64(p, size);
 }
 if (R.unchecked && !check(UB_UFS_C_STAT)) return op_end(lost(), 0);   /* check after the last Stat, if any */
 ub_ufs_list_put_header(out, &hd);
 if (ram_store(to, out, UB_UFS_LIST_HDR + hd.count * UB_UFS_LIST_ENTRY)) { diag_note("RAM", to); return op_end(UB_UFS_FAILED, 0); }
 return op_end(UB_UFS_DONE, 0);
}
static int still(const char *path, const struct file_view *want) {
 struct file_view f;
 if (!view(path,&f)) return 0;
 if (want ? regular(&f) && f.kind==want->kind && f.name.entry.first==want->name.entry.first &&
            f.name.entry.size==want->name.entry.size : f.kind==UB_VOL_ABSENT) return 1;
 raw_fail(UB_VOL_E_STRUCT,path);
 return 0;
}
#ifdef UB_HOST_TEST
int (*ufs3_hold_hook)(void);
#endif
static int clear_now(void) {
#ifdef UB_HOST_TEST
 if (ufs3_hold_hook && ufs3_hold_hook()) return 0;
#endif
 return ub_usb_clear(UB_UFS_FD_LOCK);
}
static int writable(const char *path) {
 if (clear_now()) return 1;
 call_fail(UB_UFS_C_HOLD,-1,path);
 return 0;
}
static int drain(const char *path) {
 int rc;
 if (!check(UB_UFS_C_SYNC) || !writable(path)) return 0;
 rc=pv_sync();
 if (rc) { call_fail(UB_UFS_C_SYNC,rc,path); return 0; }
 return check(UB_UFS_C_SYNC);
}
/* The only retries of a rename are the caller's explicit, verified reverse.
 * Return 1 for a confirmed move, 0 for a proved refusal, -1 for uncertainty. */
static int move_file(uint8_t call, const char *a, const char *b, const struct file_view *src) {
 if (!still(a,src) || !still(b,0) || !check(UB_UFS_C_STAT) || !writable(a)) return -1;
 if (!R.renamed && call!=UB_UFS_C_ASIDE) {
  record(UB_UFS_P_REPLACE_INTENT,call,0,0);
  R.renamed=1;
 }
 int rc=pv_rename(call,a,b);
 if (rc) {
  if (call!=UB_UFS_C_ASIDE && ub_rename_refused(rc)) {
   if (!still(a,src) || !still(b,0) || !check(UB_UFS_C_STAT)) return -1;
   diag_call(call,rc,a);
   record(UB_UFS_P_CALL_FAIL,call,-1,1);
   return 0;
  }
  call_fail(call,rc,a);
  return -1;
 }
 if (!drain(b) || !still(a,0) || !still(b,src) || !check(UB_UFS_C_STAT)) return -1;
 return 1;
}
static int dispose(uint8_t call, const char *path, const struct file_view *owned) {
 if (owned->kind==UB_VOL_SHARED) { raw_fail(UB_VOL_E_STRUCT,path); return 0; }
 if (!still(path,owned) || !check(UB_UFS_C_STAT) || !writable(path)) return 0;
 int rc=pv_unlink(call,path);
 if (rc) { call_fail(call,rc,path); return 0; }
 return drain(path) && still(path,0) && check(UB_UFS_C_STAT);
}
typedef char stick_path[UB_UFS_PATH_MAX + 1];
/* Reserve all names before the first move. An interrupted pair stays loadable
 * until its successor is published. Its stage then frees one of the two spares. */
static int spares(const char *to, stick_path out[2], unsigned need) {
 unsigned n=0;
 for (unsigned i=0; i<10 && n<need; i++) {
  char ext[]=".0.new";
  struct file_view f;
  ext[1]+=(char)i;
  if (suffixed(out[n],sizeof *out,to,ext) || !view(out[n],&f)) return 0;
  if (f.kind==UB_VOL_ABSENT) n++;
 }
 if (n<need) diag_note("no free staging name",to);
 return n==need;
}
static int op_write(const char *to, long len) {
 stick_path fresh, old, spare[2];
 struct file_view target, prior, left, staged;
 u32 h, n, done32=0, prev_mode;
 u64 done;
 int bits, rc;
 suffixed(fresh,sizeof fresh,to,".new"); suffixed(old,sizeof old,to,".old");
 if (!check(UB_UFS_C_OPEN_NEW)) return op_end(lost(),0);
 if (presence(to,UB_UN_PARKED,&bits,&prev_mode) || (bits & UB_UN_PARKED) ||
     !view(to,&target) || !view(old,&prior) || !view(fresh,&left)) goto failed;
 int exists=regular(&target), had=regular(&prior);
 if ((bits & UB_UN_TARGET)!=exists || !!(bits & UB_UN_PREVIOUS)!=had ||
     target.kind==UB_VOL_DIR || prior.kind==UB_VOL_DIR || left.kind==UB_VOL_DIR) {
  diag_note("ambiguous destination",to); goto failed;
 }
 int pair=!exists && had && regular(&left);
 int aside=regular(&left) && (pair || left.kind!=UB_VOL_EMPTY);
 if (!spares(to,spare,(unsigned)(had+aside))) goto failed;
 const char *temp=pair ? spare[0] : fresh;
 if (!pair) {
  if (had && move_file(UB_UFS_C_ASIDE,old,spare[0],&prior)!=1) goto failed;
  if (aside && move_file(UB_UFS_C_ASIDE,fresh,spare[had],&left)!=1) goto failed;
 }
 if (!still(temp,!pair && left.kind==UB_VOL_EMPTY ? &left : 0) || !check(UB_UFS_C_STAT) || !writable(temp)) goto failed;
 if ((rc=pv_open(UB_UFS_C_OPEN_NEW,temp,U_WRONLY|U_CREAT|U_TRUNC,0644,&h))!=0) {
  call_fail(UB_UFS_C_OPEN_NEW, rc, temp);
  return op_end(UB_UFS_FAILED, 0);
 }
 while (done32<(u32)len) {
  u32 part=(u32)len-done32 < CHUNK ? (u32)len-done32 : CHUNK;
  int held=!clear_now();
  done=0;
  rc=held ? -1 : pv_write(h,src_buf+done32,part,&done);
  if (rc || done!=part) {
   int closed=pv_close(UB_UFS_C_CLOSE_NEW,h);
   call_fail(held ? UB_UFS_C_HOLD : UB_UFS_C_WRITE,rc,temp);
   if (closed) call_fail(UB_UFS_C_CLOSE_NEW,closed,temp);
   goto failed;
  }
  done32+=part;
 }
 if ((rc=pv_close(UB_UFS_C_CLOSE_NEW,h))) { call_fail(UB_UFS_C_CLOSE_NEW,rc,temp); goto failed; }
 if (!drain(temp)) goto failed;
 if (!check(UB_UFS_C_OPEN_BACK)) return op_end(lost(), 0);
 if ((rc=pv_open(UB_UFS_C_OPEN_BACK,temp,U_RDONLY,0,&h))) { call_fail(UB_UFS_C_OPEN_BACK,rc,temp); goto failed; }
 int native,kind;
 rc=stick_read(UB_UFS_C_READ_BACK,h,&n,&native);
 int closed=pv_close(UB_UFS_C_CLOSE_BACK,h);
 if (rc<0) call_fail(UB_UFS_C_READ_BACK,native,temp);
 if (closed) call_fail(UB_UFS_C_CLOSE_BACK,closed,temp);
 if (rc<0 || closed) goto failed;
 if (rc || n!=(u32)len) { diag_note("READ_BACK differs",temp); goto failed; }
 for (u32 i=0;i<n;i++) if (cmp_buf[i]!=src_buf[i]) { diag_note("READ_BACK differs",temp); goto failed; }
 if (!check(UB_UFS_C_CLOSE_BACK)) goto failed;
 rc=raw_readback(temp,n,&kind);
 if (rc<0) { raw_fail(kind,temp); goto failed; }
 if (rc) { diag_note("RAW differs",temp); goto failed; }
 if (!check(UB_UFS_C_CLOSE_BACK) || !view(temp,&staged) ||
     (staged.kind!=UB_VOL_EMPTY && staged.kind!=UB_VOL_LOCAL) || staged.name.entry.size!=n) goto failed;
 record(UB_UFS_P_STAGED,UB_UFS_C_CLOSE_BACK,0,n);
 if (exists) {
  rc=move_file(UB_UFS_C_RENAME_R1,to,old,&target);
  if (rc<0) goto failed;
  if (!rc) goto refused;
 }
 rc=move_file(UB_UFS_C_RENAME_R2,temp,to,&staged);
 if (rc<0) goto failed;
 if (!rc) {
  if (exists) {
   rc=move_file(UB_UFS_C_RENAME_BACK,old,to,&target);
   if (rc<0) goto failed;
   if (!rc) {
    if (!still(temp,&staged) || !check(UB_UFS_C_STAT)) goto failed;
    return op_end(UB_UFS_RESTORED,0);
   }
  }
  goto refused;
 }
 record(UB_UFS_P_REPLACED,UB_UFS_C_RENAME_R2,0,0);
 R.replaced=1;
 if ((exists && !dispose(UB_UFS_C_UNLINK_OLD,old,&target)) ||
     (pair && (move_file(UB_UFS_C_ASIDE,old,spare[1],&prior)!=1 ||
               move_file(UB_UFS_C_ASIDE,fresh,spare[0],&left)!=1)))
  return op_end(UB_UFS_DONE,UB_UFS_END_CLEANUP_UNVERIFIED);
 return op_end(UB_UFS_DONE,0);
refused:
 if (!dispose(UB_UFS_C_UNLINK_NEW,temp,&staged)) goto failed;
 return op_end(exists ? UB_UFS_RESTORED : UB_UFS_FAILED,0);
failed:
 if (R.check_failed || R.renamed) return op_end(lost(),0);
 return op_end(UB_UFS_FAILED,0);
}
/* mkdir (mode v): UFS_MkDir; an error may mean "already there", so the folder is confirmed by both
 * views in one bracket: check, the raw lookup, UFS_Stat, check. DONE iff both show a folder. Every
 * FAILED end after a failed MkDir prints MkDir's own native code last: the record carries none. */
static int op_mkdir(const char *dir) {
 struct ufs3_raw dev;
 struct ub_vol vol;
 struct ub_vol_entry e;
 int kind, rc, mk, raw_dir, st_dir;
 if (!check(UB_UFS_C_MKDIR)) return op_end(lost(), 0);
 if (!writable(dir)) return op_end(UB_UFS_FAILED,0);
 mk=pv_mkdir(dir);
 if (mk && mk!=(int)0xffffd825u) { call_fail(UB_UFS_C_MKDIR,mk,dir); return op_end(UB_UFS_FAILED,0); }
 if (!mk && !drain(dir)) return op_end(R.check_failed ? lost() : UB_UFS_FAILED,0);
 if (!check(UB_UFS_C_RAW)) return op_end(lost(), 0);
 kind = ufs3_vol_open(0,ufs3_root, &R.expect, &dev, &vol);
 if (kind) { raw_fail(kind, dir); diag_call(UB_UFS_C_MKDIR, mk, dir); return op_end(UB_UFS_FAILED, 0); }
 rc = ub_vol_lookup_path(&vol, dir + sizeof UB_UFS_STICK_PREFIX - 1, &e);
 kind = vol.err;
 ufs3_raw_close(&dev);
 if (rc < 0) { raw_fail(kind, dir); diag_call(UB_UFS_C_MKDIR, mk, dir); return op_end(UB_UFS_FAILED, 0); }
 raw_dir = rc == 0 && e.dir;
 for (unsigned i = 0; i < sizeof stat_buf; i++) stat_buf[i] = 0;
 rc = pv_stat(dir, stat_buf);
 if (rc && rc != UB_UFS_ENOENT) { call_fail(UB_UFS_C_STAT, rc, dir); diag_call(UB_UFS_C_MKDIR, mk, dir); return op_end(UB_UFS_FAILED, 0); }
 st_dir = !rc && (ub_ufs_get32(stat_buf + UB_UFS_STAT_MODE_OFF) & UB_UFS_S_IFMT) == UB_UFS_S_IFDIR;
 if (!check(UB_UFS_C_STAT)) return op_end(lost(), 0);
 if (raw_dir != st_dir) diag_views(dir, raw_dir, st_dir);
 if (!raw_dir || !st_dir) diag_call(UB_UFS_C_MKDIR, mk, dir);              /* not confirmed: why MkDir failed */
 return op_end(raw_dir && st_dir ? UB_UFS_DONE : UB_UFS_FAILED, 0);
}

/* ---- argv and descriptors -------------------------------------------------------------------- */
static int hex8(const char *s, u32 *v) {
 u32 x = 0;
 for (int i = 0; i < 8; i++) {
  char c = s[i];
  x <<= 4;
  if (c >= '0' && c <= '9') x |= (u32)(c - '0'); else if (c >= 'a' && c <= 'f') x |= (u32)(c - 'a' + 10); else return -1;
 }
 if (s[8]) return -1;
 *v = x;
 return 0;
}
/* fd 3: a FIFO open for writing. fd 4: the lock file's inode (device and inode equal those of a
 * fresh no-follow open of UB_UFS_LOCK_PATH, so a replaced path or another file fails), held by
 * someone (the fresh description's flock fails with EWOULDBLOCK, any other error refuses), and that
 * someone is fd 4's description (flock on it succeeds). */
static int descriptors_ok(void) {
 struct ufs3_stat a, b;
 int fresh, other, err;
 if (ufs3_fstat(UB_UFS_FD_RECORDS, &a) || (a.mode & UFS3_S_IFMT) != UFS3_S_IFIFO) return 0;
 if (ufs3_access_mode(UB_UFS_FD_RECORDS) != 1) return 0;
 if (ufs3_fstat(UB_UFS_FD_LOCK, &a) || (a.mode & UFS3_S_IFMT) != UFS3_S_IFREG) return 0;
 fresh = ufs3_open_nofollow_rw(UB_UFS_LOCK_PATH);
 if (fresh < 0) return 0;
 if (ufs3_fstat(fresh, &b) || a.dev != b.dev || a.ino != b.ino) { close(fresh); return 0; }
 other = flock(fresh, T_LOCK_EX | T_LOCK_NB);
 err = other ? ufs3_errno() : 0;
 close(fresh);
 if (other == 0 || err != UFS3_EWOULDBLOCK) return 0;    /* nobody held it, or it could not be asked */
 return flock(UB_UFS_FD_LOCK, T_LOCK_EX | T_LOCK_NB) == 0;
}
static int ends_old(const char *p) {
 unsigned n = slen(p);
 return n >= 4 && ub_un_upper(p[n - 4]) == '.' && ub_un_upper(p[n - 3]) == 'O' && ub_un_upper(p[n - 2]) == 'L' && ub_un_upper(p[n - 1]) == 'D';
}
struct parsed { uint8_t op, stop, exact; const char *a, *b; u32 len; u64 size; };
static int parse(int argc, char **argv, struct parsed *ops, unsigned *count) {
 uint8_t raw[UB_UFS_MEDIA_BYTES];
 int i = 5;
 if (argc < 6 || !same(argv[1], "v3") || (argv[2][0] != 'r' && argv[2][0] != 'v') || argv[2][1] ||
     hex8(argv[3], &R.token) || slen(argv[4]) != UB_UFS_MEDIA_HEX || ub_ufs_hex_get(raw, argv[4])) return -1;
 R.mode = argv[2][0];
 ub_ufs_media_get(raw, &R.expect);
 if (!ub_ufs_media_readable(&R.expect)) return -1;
 if (same(argv[5],"readh") || same(argv[5],"reads")) {
  u32 len, hi, lo;
  if (argc != 11 || R.mode != UB_UFS_MODE_VERIFIED || !ub_ufs_media_pinned(&R.expect) ||
      hex8(argv[6],&len) || hex8(argv[7],&hi) || hex8(argv[8],&lo) || len != slen(argv[9]) ||
      !ub_ufs_exact_path((const uint8_t *)argv[9],len) || !ub_ufs_ram_path_ok(argv[10])) return -1;
  int sync = same(argv[5],"reads");
  if (sync != !(hi || lo)) return -1;
  *ops = (struct parsed){UB_UFS_OP_READ,0,sync ? UB_UFS_SYNC : UB_UFS_HEAD,argv[9],argv[10],len,((u64)hi << 32)|lo};
  *count = 1;
  return 0;
 }
 *count = 0;
 while (i < argc) {
  struct parsed *p = &ops[*count];
  const char *name = argv[i];
  unsigned n = slen(name);
  if (*count == UB_UFS_OPS_MAX) return -1;
  p->stop = n && name[n - 1] == '!';
  p->a = p->b = 0;
  p->exact = 0; p->len = 0; p->size = 0;
  {
   static const struct { const char *name; uint8_t op, args; } known[] = {
    {"probe", UB_UFS_OP_PROBE, 0}, {"read", UB_UFS_OP_READ, 2}, {"load", UB_UFS_OP_LOAD, 2},
    {"write", UB_UFS_OP_WRITE, 2}, {"mkdir", UB_UFS_OP_MKDIR, 1}, {"list", UB_UFS_OP_LIST, 2}};
   unsigned k;
   for (k = 0; k < 6; k++) if (prefix(name, known[k].name) && n == slen(known[k].name) + p->stop) break;
   if (k == 6 || i + known[k].args >= argc) return -1;
   p->op = known[k].op;
   if (known[k].args >= 1) p->a = argv[i + 1];
   if (known[k].args >= 2) p->b = argv[i + 2];
   i += 1 + known[k].args;
  }
  if (ub_ufs_op_writes(p->op) && R.mode != UB_UFS_MODE_VERIFIED) return -1;
  if (R.mode != UB_UFS_MODE_VERIFIED && p->a && ends_old(p->a)) return -1;     /* .old is read only in mode v */
  /* one grammar with the store (ufs_abi.h): a read or list output in RAM, a write's source in RAM */
  if (ub_ufs_op_outputs(p->op) && (!ub_ufs_stick_path_ok(p->op, p->a) || !ub_ufs_ram_path_ok(p->b))) return -1;
  if (p->op == UB_UFS_OP_WRITE && (!ub_ufs_ram_path_ok(p->a) || !ub_ufs_stick_path_ok(p->op, p->b))) return -1;   /* owned destinations only */
  if (p->op == UB_UFS_OP_MKDIR && !ub_ufs_stick_path_ok(p->op, p->a)) return -1;
  (*count)++;
 }
 /* mode v without a known volume: only a run that discovers it first (its op 0 a probe) */
 if (R.mode == UB_UFS_MODE_VERIFIED && !(R.expect.flags & UB_UFS_ID_VOLUME) && (!*count || ops[0].op != UB_UFS_OP_PROBE)) return -1;
 return *count ? 0 : -1;
}

int ufs3_main(int argc, char **argv) {
 struct parsed ops[UB_UFS_OPS_MAX];
 struct ub_ufs_gram_ctx gc;
 unsigned count = 0;
 uint8_t *z = (uint8_t *)&R;
 for (unsigned i = 0; i < sizeof R; i++) z[i] = 0;
 signal(T_SIGPIPE, (void (*)(int))1);                                  /* SIG_IGN */
 if (parse(argc, argv, ops, &count) || !descriptors_ok()) return UB_UFS_USAGE;
 z = (uint8_t *)&gc;
 for (unsigned i = 0; i < sizeof gc; i++) z[i] = 0;
 gc.mode = (uint8_t)R.mode; gc.count = (uint8_t)count; gc.known = (R.expect.flags & UB_UFS_ID_VOLUME) != 0;
 gc.pinned_fs = R.expect.fs; gc.pinned_lba = R.expect.vol_lba; gc.pinned_digest = R.expect.vbr_digest;
 gc.disk_sectors = R.expect.disk_sectors;
 for (unsigned i = 0; i < count; i++) { gc.opc[i] = ops[i].op; gc.stop[i] = ops[i].stop; }
 ub_ufs_gram_init(&R.g, &gc, R.token);
 for (unsigned i = 0; i < count; i++) {
  int cls;
  R.op = (uint8_t)i; R.op_code = ops[i].op; R.renamed = 0; R.replaced = 0;
  if (ops[i].op == UB_UFS_OP_WRITE) {
   /* W1a before the provider and before BEGIN: a source that cannot be written ends the op here */
   char t[UB_UFS_PATH_MAX + 1];
   long len = -3;
   if (!suffixed(t, sizeof t, ops[i].b, ".0.new") && !suffixed(t, sizeof t, ops[i].b, ".old")) len = ram_load(ops[i].a, src_buf);
   if (len < 0) {
    record(UB_UFS_P_BEGIN, UB_UFS_C_NONE, 0, ops[i].op);
    if (len == -1) diag_note("RAM", ops[i].a);                         /* unreadable, or not a regular file */
    cls = op_end(len == -2 ? UB_UFS_TOO_LARGE : len == -3 ? UB_UFS_USAGE : UB_UFS_FAILED, 0);
   } else {
    provider();
    record(UB_UFS_P_BEGIN, UB_UFS_C_NONE, 0, ops[i].op);
    cls = op_write(ops[i].b, len);
   }
  } else {
   provider();
   record(UB_UFS_P_BEGIN, UB_UFS_C_NONE, 0, ops[i].op);
   switch (ops[i].op) {
   case UB_UFS_OP_PROBE: cls = check(UB_UFS_C_MEDIAINFO) ? op_end(UB_UFS_DONE, 0) : op_end(lost(), 0); break;
   case UB_UFS_OP_READ: cls = op_read(ops[i].a, ops[i].b, 0, ops[i].exact, ops[i].len, ops[i].size); break;
   case UB_UFS_OP_LOAD: cls = op_read(ops[i].a, ops[i].b, 1, 0, 0, 0); break;
   case UB_UFS_OP_LIST: cls = op_list(ops[i].a, ops[i].b); break;
   default: cls = op_mkdir(ops[i].a); break;
   }
  }
  if (R.check_failed || ub_ufs_gram_stops(&gc, i, (uint8_t)cls, R.g.op[i].cleanup)) break;
 }
 leave(LEAVE_RUN);
}

/* Entry without libc start files, and the run's one exit (exit_group). */
#ifndef UB_HOST_TEST
__asm__(
 ".text\n.arm\n.align 2\n.global _start\n.type _start,%function\n"
 "_start:\n"
 " mov fp,#0\n"
 " mov lr,#0\n"
 " ldr r0,[sp]\n"
 " add r1,sp,#4\n"
 " bic sp,sp,#7\n"
 " blx ufs3_main\n"
 ".global ufs3_exit\n.type ufs3_exit,%function\n"
 "ufs3_exit:\n"
 " mov r7,#248\n"
 " svc #0\n"
);
#endif
