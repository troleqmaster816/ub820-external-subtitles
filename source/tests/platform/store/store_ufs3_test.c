/* tools/ufs/ufs3.c against a fake libufs (U1-U10; discovery, the sysfs-only
 * mode r, the absolute stop after a lost record (R-6), descriptors and W1a by the kernel's stat (R-8);
 * P1-P6 presence by Stat and the raw walk, the parking families, W1b's raw read-back, owned
 * destinations, stderr lines; P7 every terminal failure's line; G3 mkdir's
 * confirmation, G4 mode r; R1 the raw read rule).
 * Also built static for ARM and run under qemu-arm (run_tests.py job store_ufs3_arm).
 *
 * The world: /tmp/ufs3t/sys/block/sda/{device,size} and /tmp/ufs3t/dev/sda stand for the kernel side;
 * /tmp/ufs3t/mnt stands for the libufs mount at /mnt/usb. The raw image is rebuilt from the mount
 * (fake_stick.h) after every change the fake libufs makes, so the two views agree unless a test sets
 * overrides (SH->ov) or changes the mount behind the image's back. Built with UB_FAKE_STICK_EXFAT (job
 * store_ufs3_exfat) the stick is an exFAT volume and every case runs again on it (XU1), with the cases
 * that only FAT32 has (8.3 aliases, a second FAT) asserted as exFAT's answer, plus XU2 (a mount's marks
 * in the boot sector), XU3 (a refused volume beside the stick's) and XU4's STRUCT case. The fake encodes the stock facts the
 * tool relies on: UFS_Stat's and UFS_Unlink's "no such name" is 0xffffd886, a
 * folder does not open as a file, and UFS_OpenDir/ReadDir/CloseDir abort the tool unless a list test
 * allows them (dir_ok: presence never enumerates; the list op's tests U-L* script ReadDir).
 * The real tool runs (ufs3_main) in a forked child with fd 3 = a pipe and fd 4 = the job's
 * usb_owner.lock, as the store's runner gives it. The fake libufs logs every call in shared
 * memory and can (a) change the kernel identity right before or right after call i (the stick
 * re-plugged) and (b) fail call i, before or after its effect. Runs in a private /tmp (bwrap). */
#define _GNU_SOURCE
#define _FILE_OFFSET_BITS 64                  /* the 32-bit ARM build: sizes above 4 GiB (U-L1) */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include "tests/platform/store/fat32_image.h"
#include "tests/platform/store/fake_stick.h"
#include "platform/store/libufs_wrap.h"   /* the fake libufs below is checked against the player's prototypes */
#include "platform/store/ident.h"
#include "tools/ufs/ufs3_disk.h"
#include "platform/store/ufs_grammar.h"
#include <sys/syscall.h>

int ufs3_main(int argc, char **argv);
/* the tool's one exit (its _start block on the player) */
void ufs3_exit(int code) __attribute__((noreturn));
void ufs3_exit(int code) { _exit(code); }
extern const char *ufs3_root;

static int failures;
#define CHECK(c) do { if (!(c)) { printf("FAIL store_ufs3_test: case %s: line %d: %s\n", \
 ub_case_now, __LINE__, #c); failures++; if (getenv("UB820_TEST_FAILFAST")) exit(1); } } while (0)
/* cases: UB820_TEST_CASE runs only the named ones (the mutation runner), each under a watchdog (generous: the ARM
 * run under qemu is slow) */
#define UB_CASE_TEST "store_ufs3_test"
#define UB_CASE_LIMIT_S 600u
#include "tests/ub_test_case.h"
#define ROOT "/tmp/ufs3t"
#define MNT ROOT "/mnt"
#define JOB "/tmp/.ub820/store/job/"
#define VOL_SECTORS 70000u

/* ---- the fake libufs (state shared with the forked tool) ---------------------------------- */
enum { F_OPEN = 1, F_READ, F_WRITE, F_CLOSE, F_OPENDIR, F_READDIR, F_CLOSEDIR, F_RENAME, F_UNLINK, F_MKDIR, F_MEDIA, F_STAT, F_SYNC };
struct call { int fn, records; char a[96], b[96]; };
struct shared {
 int init_calls, n;
 struct call log[512];
 int replug_before, replug_after;         /* call index (1-based) around which the identity changes */
 int fail_at, fail_after_effect;          /* call index that returns an error */
 int fail_at2;                            /* a second failing call (before its effect) */
 int unmounted;                           /* GetMediaInfo fails */
 int flock_enolck;                        /* the tool's flock calls (not fd 4) fail with ENOLCK */
 pid_t parent;
 int corrupt_read_at;                     /* this UFS_Read call returns its bytes with the first one flipped */
 int replugged;
 int init_fail;                           /* UFS_Init fails */
 int fail_code;                           /* the native code a failing call returns (0: -1) */
 int fail_fn;                             /* every call of this function fails before its effect */
 char open_fail[64];                      /* UFS_Open of a path ending in this fails before its effect */
 int dir_calls;                           /* UFS_OpenDir/ReadDir/CloseDir calls (each aborts the tool without dir_ok) */
 int dir_ok;                              /* list tests: the directory calls work */
 int opendir_calls, open_dirs;            /* OpenDir calls; handles open now (0 at every tool exit) */
 int rd_calls;                            /* ReadDir calls (1-based numbers below) */
 int rd_skip[4];                          /* these ReadDir calls return the skip code (nothing consumed) */
 int rd_skip_all;                         /* every ReadDir returns the skip code */
 int rd_fail_at;                          /* this ReadDir call fails (-1) */
 int rd_bogus_at, rd_bogus;               /* this ReadDir call returns rc 0 and a bogus entry, nothing consumed:
                                           * 1 an empty name with length 5, 2 a length that differs */
 char stat_dir[64];                       /* UFS_Stat of a path ending in this says "folder" */
 int pipe_at_closedir, pipe_at_close;     /* bytes in the record pipe when CloseDir / Close was called */
 unsigned long long max_read_req;         /* the largest size one UFS_Read asked for */
 int rd_script_n;                         /* E1: ReadDir serves these recorded entries, then the end */
 struct { uint16_t len; uint8_t type; char name[64]; } rd_script[4];
 int vol_opens, vol_fail;                 /* the tool's in-op raw views opened; fail the next vol_fail */
 int nosync;                              /* mutations do not reach the raw image */
 int media_change;                        /* XU4: at the next GetMediaInfo (between the check's sample and the
                                           * tie) the raw disk changes: 1 another volume's boot sector at vol_lba,
                                           * 2 the boot sector unreadable, 3 (exFAT) the allocation bitmap's
                                           * own bit cleared, the boot sector unchanged */
 struct fs_ovs ov;                        /* the raw view's differences from the mount */
};
static struct shared *SH;
static void replug(void) {
 if (SH->replugged) return;
 SH->replugged = 1;
 unlink(ROOT "/sys/block/sda/device");
 if (symlink("../../../9:0:0:0", ROOT "/sys/block/sda/device")) perror("symlink");
}
/* Every provider call: logs, applies the hooks; returns 1 if it must fail (before its effect),
 * 2 if it must fail after its effect. */
static int pipe_bytes(void);
static int hook(int fn, const char *a, const char *b) {
 int i = ++SH->n;
 if (i <= 512) {
  SH->log[i - 1].fn = fn;
  SH->log[i - 1].records=pipe_bytes();
  snprintf(SH->log[i - 1].a, sizeof SH->log[0].a, "%s", a ? a : "");
  snprintf(SH->log[i - 1].b, sizeof SH->log[0].b, "%s", b ? b : "");
 }
 if (SH->replug_before == i) replug();
 if (SH->fail_at == i) return SH->fail_after_effect ? 2 : 1;
 if (SH->fail_at2 == i || SH->fail_fn == fn) return 1;
 if (fn == F_OPEN && SH->open_fail[0] && a && strlen(a) >= strlen(SH->open_fail) &&
     !strcmp(a + strlen(a) - strlen(SH->open_fail), SH->open_fail)) return 1;
 return 0;
}
static int failed(void) { return SH->fail_code ? SH->fail_code : -1; }
/* the raw image follows the mount (the tool's own writes reach both views) */
static void sync_raw(void) { if (!SH->nosync && fs_sync(MNT, ROOT "/dev/sda", &SH->ov)) perror("fs_sync"); }
static void after(void) { if (SH->replug_after == SH->n) replug(); }
static int map(const char *path, char *out) {
 if (strncmp(path, "/mnt/usb", 8)) return -1;
 snprintf(out, 300, "%s%s", MNT, path + 8);
 return 0;
}
int UFS_Init(void) { SH->init_calls++; return SH->init_fail ? -1 : 0; }
int UFS_Open(const char *path, unsigned flags, unsigned mode, unsigned *h) {
 char p[300]; int f = hook(F_OPEN, path, flags ? "w" : "r"), fd;
 struct stat st;
 (void)mode;
 if (f == 1 || map(path, p)) { after(); return failed(); }
 if (!stat(p, &st) && S_ISDIR(st.st_mode)) { after(); return -1; }   /* a folder is no file */
 fd = open(p, flags ? (O_WRONLY | O_CREAT | O_TRUNC) : O_RDONLY, 0644);
 if (fd >= 0 && flags) sync_raw();
 after();
 if (fd < 0) return -1;
 if (f == 2) { close(fd); return failed(); }
 *h = (unsigned)fd;
 return 0;
}
static int pipe_bytes(void) { int n = -1; if (ioctl(3, FIONREAD, &n)) n = -1; return n; }
int UFS_Read(unsigned h, void *buf, unsigned long long n, unsigned long long *done) {
 int f = hook(F_READ, 0, 0); ssize_t r;
 if (n > SH->max_read_req) SH->max_read_req = n;
 if (f == 1) { after(); return -1; }
 r = read((int)h, buf, n > 4096 ? 4096 : n);
 after();
 if (r < 0 || f == 2) return -1;
 if (SH->corrupt_read_at == SH->n && r > 0) ((unsigned char *)buf)[0] ^= 0x20;
 *done = (unsigned long long)r;
 return 0;
}
int UFS_Write(unsigned h, const void *buf, unsigned long long n, unsigned long long *done) {
 int f = hook(F_WRITE, 0, 0); ssize_t r;
 if (f == 1) { after(); return failed(); }
 r = write((int)h, buf, n);
 sync_raw();
 after();
 if (r < 0 || f == 2) return -1;
 *done = (unsigned long long)r;
 return 0;
}
int UFS_Close(unsigned h) { int f = hook(F_CLOSE, 0, 0); int rc; SH->pipe_at_close = pipe_bytes(); rc = close((int)h); after(); return f ? failed() : rc ? -1 : 0; }
/* Presence never enumerates a folder: without dir_ok any directory call aborts the tool. With it
 * the calls follow the stock contract: a handle per OpenDir, ReadDir fills a zeroed 0x120-byte
 * record (+0x08 length, +0x0a type 4 a folder, +0x0b the name, "." and ".." included), *result NULL at
 * the end, untouched on an error. */
static DIR *fake_dirs[4];
int UFS_OpenDir(const char *path, unsigned *h) {
 char p[300]; int f; DIR *d; unsigned k;
 SH->dir_calls++;
 if (!SH->dir_ok) abort();
 SH->opendir_calls++;
 f = hook(F_OPENDIR, path, 0);
 if (f == 1 || map(path, p)) { after(); return failed(); }
 d = opendir(p);
 after();
 if (!d) return (int)0xffffd886u;
 for (k = 0; k < 4 && fake_dirs[k]; k++) {}
 if (k == 4) abort();
 fake_dirs[k] = d; *h = 100u + k; SH->open_dirs++;
 if (f == 2) { closedir(d); fake_dirs[k] = 0; SH->open_dirs--; return failed(); }
 return 0;
}
int UFS_ReadDir(unsigned h, void *rec, void **result) {
 uint8_t *e = rec; int f, n, skip = 0; struct dirent *de; struct stat st; size_t len;
 SH->dir_calls++;
 if (!SH->dir_ok || h < 100 || h > 103 || !fake_dirs[h - 100]) abort();
 f = hook(F_READDIR, 0, 0); n = ++SH->rd_calls;
 for (int k = 0; k < 4; k++) skip |= SH->rd_skip[k] == n;
 if (f == 1 || n == SH->rd_fail_at) { after(); return failed(); }
 if (skip || SH->rd_skip_all) { after(); return (int)0xffffd88bu; }
 memset(e, 0, 0x120);
 if (SH->rd_script_n) {
  int k = n - 1;
  after();
  if (k >= SH->rd_script_n) { *result = 0; return 0; }
  e[8] = (uint8_t)SH->rd_script[k].len; e[9] = (uint8_t)(SH->rd_script[k].len >> 8); e[10] = SH->rd_script[k].type;
  memcpy(e + 11, SH->rd_script[k].name, strlen(SH->rd_script[k].name));
  *result = e;
  return 0;
 }
 if (n == SH->rd_bogus_at) {
  if (SH->rd_bogus == 1) e[8] = 5; else { e[8] = 3; memcpy(e + 11, "abcd.ttf", 8); }
  *result = e; after(); return 0;
 }
 de = readdir(fake_dirs[h - 100]);
 after();
 if (!de) { *result = 0; return 0; }
 len = strlen(de->d_name);
 e[8] = (uint8_t)len; e[9] = (uint8_t)(len >> 8);
 e[10] = !fstatat(dirfd(fake_dirs[h - 100]), de->d_name, &st, AT_SYMLINK_NOFOLLOW) && S_ISDIR(st.st_mode) ? 4 : 8;
 memcpy(e + 11, de->d_name, len > 0xff ? 0xff : len);
 *result = e;
 return 0;
}
int UFS_CloseDir(unsigned h) {
 int f;
 SH->dir_calls++;
 if (!SH->dir_ok || h < 100 || h > 103 || !fake_dirs[h - 100]) abort();
 f = hook(F_CLOSEDIR, 0, 0);
 SH->pipe_at_closedir = pipe_bytes();
 closedir(fake_dirs[h - 100]); fake_dirs[h - 100] = 0; SH->open_dirs--;
 after();
 return f ? failed() : 0;
}
int UFS_SyncMedia(const char *p) { int f=hook(F_SYNC,p,0); after(); return f ? failed() : 0; }
int UFS_Rename(const char *a, const char *b) {
 char p[300], q[300]; int f = hook(F_RENAME, a, b), rc;
 if (f == 1 || map(a, p) || map(b, q)) { after(); return failed(); }
 rc = rename(p, q);
 sync_raw();
 after();
 return f == 2 ? failed() : rc ? -1 : 0;
}
/* stock: a name that is not there is 0xffffd886, as for UFS_Stat */
int UFS_Unlink(const char *a) {
 char p[300]; int f = hook(F_UNLINK, a, 0), rc, missing;
 if (f == 1 || map(a, p)) { after(); return failed(); }
 rc = unlink(p);
 missing = rc && errno == ENOENT;
 sync_raw();
 after();
 return f == 2 ? failed() : missing ? (int)0xffffd886u : rc ? -1 : 0;
}
int UFS_MkDir(const char *a, unsigned mode) {
 char p[300]; int f = hook(F_MKDIR, a, 0), rc;
 if (f == 1 || map(a, p)) { after(); return failed(); }
 rc = mkdir(p, mode);
 if (rc && errno==EEXIST) { after(); return (int)0xffffd825u; }
 sync_raw();
 after();
 return f == 2 ? failed() : rc ? -1 : 0;
}
/* UFS_Stat (stock): 104 bytes, mode at +0x10 (0x41ff a folder, 0x81ff a file), size at +0x30;
 * no such name: 0xffffd886. */
int UFS_Stat(const char *path, void *out) {
 char p[300]; int f = hook(F_STAT, path, 0);
 struct stat st;
 uint8_t *o = out;
 if (f == 1 || map(path, p)) { after(); return failed(); }
 after();
 if (stat(p, &st)) return (int)0xffffd886u;
 memset(o, 0xA5, 104);
 {
  size_t n = strlen(path), k = strlen(SH->stat_dir);
  int as_dir = S_ISDIR(st.st_mode) || (k && n >= k && !strcmp(path + n - k, SH->stat_dir));
  ub_ufs_put32(o + 0x10, as_dir ? 0x41ffu : 0x81ffu);
 }
 ub_ufs_put32(o + 0x30, (uint32_t)st.st_size); ub_ufs_put32(o + 0x34, (uint32_t)((uint64_t)st.st_size >> 32));
 return f == 2 ? failed() : 0;
}
static int vol_hook(int name) { (void)name; SH->vol_opens++; if (SH->vol_fail) { SH->vol_fail--; return 1; } return 0; }
/* exFAT: clears the allocation bit of the bitmap's first cluster (the 0x81 entry among the root's first 16) */
static void media_bitmap_bit(int fd) {
 uint8_t bs[512], root[512], b;
 off_t heap, at;
 uint32_t c = 0;
 if (pread(fd, bs, 512, 2048ll * 512) != 512) { perror("media"); return; }
 heap = (off_t)(2048u + fs_xget32(bs + 88));
 at = (heap + ((off_t)(fs_xget32(bs + 96) - 2u) << bs[109])) * 512;
 if (pread(fd, root, 512, at) != 512) { perror("media"); return; }
 for (unsigned i = 0; i < 16 && !c; i++) if (root[32 * i] == 0x81) c = fs_xget32(root + 32 * i + 20);
 at = (heap + ((off_t)(c - 2u) << bs[109])) * 512 + (off_t)((c - 2u) >> 3);
 if (!c || pread(fd, &b, 1, at) != 1 || (b &= (uint8_t)~(1u << ((c - 2u) & 7u)), pwrite(fd, &b, 1, at) != 1)) perror("media");
}
int UFS_GetMediaInfo(const char *path, void *out) {
 int f = hook(F_MEDIA, path, 0);
 (void)out;
 if (SH->media_change) {
  int fd = open(ROOT "/dev/sda", O_RDWR);
  uint8_t b = 0;
  if (SH->media_change == 1 && (pread(fd, &b, 1, 2048ll * 512 + 67) != 1 || (b ^= 0x5A, pwrite(fd, &b, 1, 2048ll * 512 + 67) != 1))) perror("media");
  if (SH->media_change == 2 && ftruncate(fd, 2048ll * 512)) perror("media");
  if (SH->media_change == 3) media_bitmap_bit(fd);
  close(fd);
  SH->media_change = 0;
 }
 after();
 return f ? failed() : SH->unmounted ? -1 : 0;
}

/* flock of the tool can be made to fail with another error than EWOULDBLOCK (R-8) */
int flock(int fd, int op) {
 if (SH && SH->flock_enolck && getpid() != SH->parent && fd != 4) { errno = ENOLCK; return -1; }
 return (int)syscall(SYS_flock, fd, op);
}

/* ---- the world ---------------------------------------------------------------------------------- */
static uint8_t engage_bytes[70000];
static struct ub_ufs_media EXPECT, SYSFS_ONLY;
static const struct ub_ufs_media *EXP = &EXPECT;
static void mnt_file(const char *rel, const void *data, size_t n) {
 char p[300]; int fd;
 snprintf(p, sizeof p, "%s/%s", MNT, rel);
 fd = open(p, O_WRONLY | O_CREAT | O_TRUNC, 0644);
 if (fd < 0 || write(fd, data, n) != (ssize_t)n) perror(p);
 close(fd);
}
/* a file on the stick: both views */
static void put_file(const char *rel, const void *data, size_t n) { mnt_file(rel, data, n); sync_raw(); }
static int sh(const char *cmd) { return system(cmd); }
/* Builds the stick: the image (raw side) and the same files in the mount; stale = 1 makes the
 * mount's menu file differ (a stale mount of another stick). */
static void world(int stale, int no_anchors) {
 int raw_ok, st;
 const char *menu = "[external_subtitles]\nposition=-8\n";
 sh("rm -rf " ROOT " /tmp/.ub820 && mkdir -p " ROOT "/sys/block/sda/queue " ROOT "/dev && echo 512 > " ROOT "/sys/block/sda/queue/logical_block_size && mkdir -p " ROOT "/dev " MNT "/sub /tmp/.ub820/store/job && chmod 700 /tmp/.ub820 /tmp/.ub820/store /tmp/.ub820/store/job");
 if (symlink("../../../0:0:0:0", ROOT "/sys/block/sda/device")) perror("symlink");
 {
  char n[32]; int fd = open(ROOT "/sys/block/sda/size", O_WRONLY | O_CREAT, 0644);
  snprintf(n, sizeof n, "%u\n", VOL_SECTORS + 4096u); if (write(fd, n, strlen(n)) < 0) perror("size"); close(fd);
 }
 for (unsigned i = 0; i < sizeof engage_bytes; i++) engage_bytes[i] = (uint8_t)(i * 13 + 1);
 if (!no_anchors) {
  mnt_file("sub/ub820_menu.cfg", stale ? "[external_subtitles]\nposition=+8\n" : menu, strlen(menu));
  mnt_file("sub/engage", engage_bytes, sizeof engage_bytes);
 }
 { pid_t parent = getpid(); memset(SH, 0, sizeof *SH); SH->parent = parent; }
 if (stale) {                                                  /* the raw volume holds the other stick's menu */
  fs_ov_add(&SH->ov, FS_CONTENT, "sub/ub820_menu.cfg", 0);
  SH->ov.o[0].len = (uint32_t)strlen(menu); memcpy(SH->ov.o[0].data, menu, strlen(menu));
 }
 sync_raw();
 st = ufs3_identity(ROOT, &EXPECT, &raw_ok);
 if (st != UB_IDENT_READABLE || !raw_ok) printf("world: identity not readable (%d %d)\n", st, raw_ok);
 ub_ident_sysfs(ROOT, &SYSFS_ONLY);
 EXP = &EXPECT;
 SH->ov.mounted = 1;                                          /* exFAT: every later image carries a mount's marks */
}

/* ---- running the tool ----------------------------------------------------------------------------- */
struct result { int status, exit_code, nrec, gap; struct ub_ufs_record rec[160]; char err[4096]; };
enum { FD_GOOD = 0, FD_OTHER_FILE, FD_NOT_PIPE, PIPE_CLOSED, PIPE_ROOM, FD_UNLOCKED, FD_NOBODY, FD_READ_END, FD_REPLACED };
static struct result run(int fdmode, int room, char mode, ...) {
 struct result r;
 char tok[9] = "0badc0de", hex[65], m[2] = {mode, 0};
 char *argv[24];
 int argc = 0, p[2], e[2], lock, fd4, fd3, other_holder = -1;
 uint8_t raw[32];
 va_list ap;
 pid_t pid;
 memset(&r, 0, sizeof r);
 ub_ufs_media_put(raw, EXP); ub_ufs_hex_put(hex, raw); hex[64] = 0;
 argv[argc++] = (char *)"ufs"; argv[argc++] = (char *)"v3"; argv[argc++] = m; argv[argc++] = tok; argv[argc++] = hex;
 va_start(ap, mode);
 for (char *a; (a = va_arg(ap, char *));) argv[argc++] = a;
 va_end(ap);
 argv[argc] = 0;
 lock = open(UB_UFS_LOCK_PATH, O_CREAT | O_RDWR, 0600);
 if (fdmode != FD_NOBODY) flock(lock, LOCK_EX | LOCK_NB);
 fd4 = lock;
 if (fdmode == FD_OTHER_FILE) fd4 = open(ROOT "/sys/block/sda/size", O_RDONLY);
 if (fdmode == FD_UNLOCKED || fdmode == FD_NOBODY) fd4 = open(UB_UFS_LOCK_PATH, O_RDWR);   /* right file, not the holder */
 if (fdmode == FD_REPLACED) {      /* fd 4 holds an inode that is no longer the lock path; another holds the new one */
  int n = open(UB_UFS_LOCK_PATH ".x", O_CREAT | O_RDWR, 0600);
  close(n); rename(UB_UFS_LOCK_PATH ".x", UB_UFS_LOCK_PATH);
  other_holder = open(UB_UFS_LOCK_PATH, O_RDWR);
  flock(other_holder, LOCK_EX | LOCK_NB);
 }
 if (pipe2(p, O_NONBLOCK)) perror("pipe");
 fd3 = p[1];
 if (fdmode == FD_NOT_PIPE) fd3 = open(ROOT "/sys/block/sda/size", O_RDONLY);
 if (fdmode == FD_READ_END) fd3 = dup(p[0]);
 if (fdmode == PIPE_ROOM) {
  static uint8_t fill[4096];
  fcntl(p[1], F_SETPIPE_SZ, 4096);
  if (write(p[1], fill, 4096 - (size_t)room * 16u) < 0) perror("fill");
 }
 if (fdmode == PIPE_CLOSED) { close(p[0]); p[0] = -1; }
 if (pipe(e)) perror("pipe");
 pid = fork();
 if (!pid) {
  int a = fcntl(fd3, F_DUPFD, 20), b = fcntl(fd4, F_DUPFD, 20);
  dup2(a, 3); dup2(b, 4); dup2(e[1], 2);
  ufs3_root = ROOT;
  _exit(ufs3_main(argc, argv));
 }
 close(p[1]); close(e[1]);
 if (fd4 != lock) close(fd4);
 if (fd3 != p[1]) close(fd3);
 {
  size_t got = 0; ssize_t k;
  while (got < sizeof r.err - 1 && (k = read(e[0], r.err + got, sizeof r.err - 1 - got)) > 0) got += (size_t)k;
  r.err[got] = 0;
  close(e[0]);
 }
 waitpid(pid, &r.status, 0);
 r.exit_code = WIFEXITED(r.status) ? WEXITSTATUS(r.status) : -1;
 if (SH->open_dirs) { printf("FAIL store_ufs3_test: %d directory handle(s) open at the tool's exit\n", SH->open_dirs); failures++; SH->open_dirs = 0; }
 if (p[0] >= 0) {
  uint8_t b[16];
  if (fdmode == PIPE_ROOM) { static uint8_t skip[4096]; if (read(p[0], skip, 4096 - (size_t)room * 16u) < 0) {} }
  while (read(p[0], b, 16) == 16 && r.nrec < 160) {
   if (ub_ufs_record_get(b, 0x0badc0deu, &r.rec[r.nrec]) || r.rec[r.nrec].n != r.nrec) r.gap = 1;
   r.nrec++;
  }
  close(p[0]);
 }
 close(lock);
 if (other_holder >= 0) close(other_holder);
 return r;
}
static int count_phase(const struct result *r, int op, int phase) { int n = 0; for (int i = 0; i < r->nrec; i++) if (r->rec[i].op == op && r->rec[i].phase == phase) n++; return n; }
static int end_of(const struct result *r, int op, uint32_t *aux) {
 for (int i = 0; i < r->nrec; i++) if (r->rec[i].op == op && r->rec[i].phase == UB_UFS_P_END) { if (aux) *aux = r->rec[i].aux; return r->rec[i].rc; }
 return -1;
}
static int callfail_rec(const struct result *r, int call);
static int mm_of(const struct result *r) { for (int i = 0; i < r->nrec; i++) if (r->rec[i].phase == UB_UFS_P_CHECK_FAIL) return (int)r->rec[i].aux; return 0; }
static void src(const char *name, const char *text) {
 char p[200]; int fd;
 snprintf(p, sizeof p, JOB "%s", name);
 fd = open(p, O_WRONLY | O_CREAT | O_TRUNC, 0600);
 if (fd < 0 || write(fd, text, strlen(text)) < 0) perror(p);
 close(fd);
}
static int mnt_has(const char *rel) { char p[300]; snprintf(p, sizeof p, "%s/%s", MNT, rel); return !access(p, F_OK); }
static int mnt_is(const char *rel, const char *text) {
 char p[300], b[512] = {0}; int fd; ssize_t n;
 snprintf(p, sizeof p, "%s/%s", MNT, rel);
 fd = open(p, O_RDONLY); if (fd < 0) return 0;
 n = read(fd, b, sizeof b - 1); close(fd);
 return n == (ssize_t)strlen(text) && !strcmp(b, text);
}

/* ---- U1-U3: identity, checks, the tie ------------------------------------------------------------- */
static void identity_and_tie(void) {
 struct result r;
 world(0, 0);
 CHECK(ub_ufs_media_verifiable(&EXPECT) && EXPECT.host_no == 0 && (EXPECT.flags & UB_UFS_ID_HOST) && EXPECT.vol_lba == 2048);
 r = run(FD_GOOD, 0, 'v', "probe", (char *)0);                                   /* U3: the tie passes */
 CHECK(r.exit_code == 0 && count_phase(&r, 0, UB_UFS_P_PROBE) == 1 && !r.gap);
 CHECK(r.nrec >= 3 && r.rec[1].phase == UB_UFS_P_VOLUME && (uint32_t)r.rec[1].rc == EXPECT.vol_lba && r.rec[1].aux == EXPECT.vbr_digest);
 CHECK(r.rec[2].phase == UB_UFS_P_PROBE && r.rec[2].aux == 2 && r.rec[2].rc == FS_FS_ID);   /* menu + engage compared */
 /* discovery: a sysfs-only expected identity; the probe finds the volume and reports it */
 EXP = &SYSFS_ONLY;
 r = run(FD_GOOD, 0, 'v', "probe", (char *)0);
 CHECK(r.exit_code == 0 && r.rec[1].phase == UB_UFS_P_VOLUME && (uint32_t)r.rec[1].rc == EXPECT.vol_lba && r.rec[1].aux == EXPECT.vbr_digest &&
       r.rec[2].phase == UB_UFS_P_PROBE && r.rec[2].rc == FS_FS_ID && EXPECT.fs == FS_FS_ID);
 src("w", "x\n"); SH->init_calls = 0;
 r = run(FD_GOOD, 0, 'v', "write", JOB "w", "/mnt/usb/sub/ub820_x.cfg", (char *)0);   /* mode v without a volume: only a probe */
 CHECK(r.exit_code == UB_UFS_USAGE && SH->init_calls == 0);
 r = run(FD_GOOD, 0, 'v', "read", "/mnt/usb/sub/ub820_menu.cfg", JOB "o", (char *)0);
 CHECK(r.exit_code == UB_UFS_USAGE);
 EXP = &EXPECT;
 /* raw sectors unreadable: mode r compares sysfs only and passes; mode v reports MM_RAW */
 unlink(ROOT "/dev/sda");
 r = run(FD_GOOD, 0, 'r', "probe", (char *)0);
 CHECK(r.exit_code == 0);
 r = run(FD_GOOD, 0, 'v', "probe", (char *)0);
 CHECK(r.exit_code == UB_UFS_CONTINUITY && mm_of(&r) == UB_UFS_MM_RAW);
 EXP = &SYSFS_ONLY;
 r = run(FD_GOOD, 0, 'v', "probe", (char *)0);
 CHECK(r.exit_code == UB_UFS_CONTINUITY && mm_of(&r) == UB_UFS_MM_RAW);
 EXP = &EXPECT;
 world(0, 0);
 world(1, 0);                                                                    /* a stale mount */
 r = run(FD_GOOD, 0, 'v', "probe", (char *)0);
 CHECK(r.exit_code == UB_UFS_CONTINUITY && mm_of(&r) == UB_UFS_MM_ANCHOR);
 r = run(FD_GOOD, 0, 'r', "probe", (char *)0);                                   /* mode r: no tie */
 CHECK(r.exit_code == 0);
 world(0, 1);                                                                    /* no anchors */
 r = run(FD_GOOD, 0, 'v', "probe", (char *)0);
 CHECK(r.exit_code == UB_UFS_CONTINUITY && mm_of(&r) == UB_UFS_MM_UNVERIFIABLE);
 /* a disk without a supported volume: discovery says MM_UNVERIFIABLE (mode r still reads) */
 world(0, 0);
 { int fd = open(ROOT "/dev/sda", O_WRONLY | O_TRUNC); if (fd < 0 || ftruncate(fd, (VOL_SECTORS + 4096) * 512ll)) perror("blank"); close(fd); }
 EXP = &SYSFS_ONLY;
 r = run(FD_GOOD, 0, 'v', "probe", (char *)0);
 CHECK(r.exit_code == UB_UFS_CONTINUITY && mm_of(&r) == UB_UFS_MM_UNVERIFIABLE);
 r = run(FD_GOOD, 0, 'r', "probe", (char *)0);
 CHECK(r.exit_code == 0);
 EXP = &EXPECT;
 world(0, 0); SH->unmounted = 1;                                                 /* U2: nothing mounted */
 r = run(FD_GOOD, 0, 'r', "probe", (char *)0);
 CHECK(r.exit_code == UB_UFS_CONTINUITY && mm_of(&r) == UB_UFS_MM_VENDOR);
 world(0, 0); SH->replug_before = 1;                                             /* identity changes inside the check */
 r = run(FD_GOOD, 0, 'r', "probe", (char *)0);
 CHECK(r.exit_code == UB_UFS_CONTINUITY && mm_of(&r) == UB_UFS_MM_BRACKET);
 world(0, 0); unlink(ROOT "/sys/block/sda/device");                               /* no disk */
 r = run(FD_GOOD, 0, 'r', "probe", (char *)0);
 CHECK(r.exit_code == UB_UFS_CONTINUITY && mm_of(&r) == UB_UFS_MM_DISKS);
}

/* XU4 (FAT32): the tie opens the pinned volume through the acceptance path; its failure is mapped by kind:
 * a read error MM_RAW (retried), another volume at vol_lba MM_KERNEL (a new identity). XV11: the raw view
 * exists only at a 512-byte logical block size: another size is no volume (MM_UNVERIFIABLE), an unreadable
 * one a raw failure (MM_RAW). */
static void xu4_tie_open(void) {
 struct result r;
 world(0, 0); SH->media_change = 1;
 r = run(FD_GOOD, 0, 'v', "probe", (char *)0);
 CHECK(r.exit_code == UB_UFS_CONTINUITY && mm_of(&r) == UB_UFS_MM_KERNEL && count_phase(&r, 0, UB_UFS_P_PROBE) == 0);
 world(0, 0); SH->media_change = 2;
 r = run(FD_GOOD, 0, 'v', "probe", (char *)0);
 CHECK(r.exit_code == UB_UFS_CONTINUITY && mm_of(&r) == UB_UFS_MM_RAW);
 if (FS_EXFAT) {                                               /* the same volume, refused by our rules: no retry */
  world(0, 0); SH->media_change = 3;
  r = run(FD_GOOD, 0, 'v', "probe", (char *)0);
  CHECK(r.exit_code == UB_UFS_CONTINUITY && mm_of(&r) == UB_UFS_MM_UNVERIFIABLE && count_phase(&r, 0, UB_UFS_P_PROBE) == 0);
 }
 world(0, 0);
 r = run(FD_GOOD, 0, 'v', "probe", (char *)0);
 CHECK(r.exit_code == 0);
}
/* provider calls that change the stick (a write open, a write, a rename, an unlink, a mkdir) since call n0 */
static int mutating_since(int n0) {
 int k = 0;
 for (int i = n0; i < SH->n && i < 512; i++) {
  int fn = SH->log[i].fn;
  k += fn == F_WRITE || fn == F_RENAME || fn == F_UNLINK || fn == F_MKDIR || (fn == F_OPEN && SH->log[i].b[0] == 'w');
 }
 return k;
}
/* XU2 (exFAT): the fake mount marks the boot sector (VolumeDirty, PercentInUse) at every change it makes;
 * the identity holds across them: two writes in a row end DONE, the probe reports the pinned digest. */
static void xu2_mount_marks(void) {
 struct result r;
 uint8_t a[512], b[512];
 int fd;
 if (!FS_EXFAT) return;
 world(0, 0); src("w", "payload\n");
 fd = open(ROOT "/dev/sda", O_RDONLY); if (fd < 0 || pread(fd, a, 512, 2048ll * 512) != 512) perror("xu2"); if (fd >= 0) close(fd);
 r = run(FD_GOOD, 0, 'v', "write", JOB "w", "/mnt/usb/sub/ub820_menu.cfg", (char *)0);
 CHECK(r.exit_code == 0 && end_of(&r, 0, 0) == UB_UFS_DONE);
 fd = open(ROOT "/dev/sda", O_RDONLY); if (fd < 0 || pread(fd, b, 512, 2048ll * 512) != 512) perror("xu2"); if (fd >= 0) close(fd);
 CHECK(!(a[106] & 2u) && (b[106] & 2u) && a[112] == 0xFF && b[112] != 0xFF);    /* the marks are there */
 b[106] = a[106]; b[112] = a[112];
 CHECK(!memcmp(a, b, 512));                                                     /* and nothing else changed */
 src("w", "second\n");
 r = run(FD_GOOD, 0, 'v', "write", JOB "w", "/mnt/usb/sub/ub820_menu.cfg", (char *)0);
 CHECK(r.exit_code == 0 && end_of(&r, 0, 0) == UB_UFS_DONE && mnt_is("sub/ub820_menu.cfg", "second\n"));
 r = run(FD_GOOD, 0, 'v', "probe", (char *)0);
 CHECK(r.exit_code == 0 && r.rec[1].phase == UB_UFS_P_VOLUME && r.rec[1].aux == EXPECT.vbr_digest && r.rec[2].rc == FS_FS_ID);
}
/* XU3: a volume stock would mount and the locator refuses (exFAT, its boot checksum broken), in a second
 * partition beside the stick's volume: no volume is verified; a mode v write ends 13 with no call that
 * changes the stick; a discovering probe says MM_UNVERIFIABLE. */
static void xu3_refused_beside(void) {
 struct result r;
 int n0;
 world(0, 0); src("w", "payload\n");
 SH->ov.refused_part = 1; sync_raw();
 n0 = SH->n;
 r = run(FD_GOOD, 0, 'v', "write", JOB "w", "/mnt/usb/sub/ub820_menu.cfg", (char *)0);
 CHECK(r.exit_code == UB_UFS_CONTINUITY && mm_of(&r) == UB_UFS_MM_KERNEL && mutating_since(n0) == 0 &&
       mnt_is("sub/ub820_menu.cfg", "[external_subtitles]\nposition=-8\n"));
 EXP = &SYSFS_ONLY;
 r = run(FD_GOOD, 0, 'v', "probe", (char *)0);
 CHECK(r.exit_code == UB_UFS_CONTINUITY && mm_of(&r) == UB_UFS_MM_UNVERIFIABLE && mutating_since(n0) == 0);
 EXP = &EXPECT;
 SH->ov.refused_part = 0; sync_raw();                                            /* without it: the stick verifies */
 r = run(FD_GOOD, 0, 'v', "write", JOB "w", "/mnt/usb/sub/ub820_menu.cfg", (char *)0);
 CHECK(r.exit_code == 0 && mnt_is("sub/ub820_menu.cfg", "payload\n"));
}
static void xv11_block_size(void) {
 struct result r;
 world(0, 0);
 EXP = &SYSFS_ONLY;
 sh("echo 4096 > " ROOT "/sys/block/sda/queue/logical_block_size");
 r = run(FD_GOOD, 0, 'v', "probe", (char *)0);
 CHECK(r.exit_code == UB_UFS_CONTINUITY && mm_of(&r) == UB_UFS_MM_UNVERIFIABLE);
 r = run(FD_GOOD, 0, 'r', "probe", (char *)0);                                   /* mode r: sysfs only */
 CHECK(r.exit_code == 0);
 sh("rm -f " ROOT "/sys/block/sda/queue/logical_block_size");
 r = run(FD_GOOD, 0, 'v', "probe", (char *)0);
 CHECK(r.exit_code == UB_UFS_CONTINUITY && mm_of(&r) == UB_UFS_MM_RAW);
 sh("echo 4294967808 > " ROOT "/sys/block/sda/queue/logical_block_size");       /* 2^32 + 512: not a u32 */
 r = run(FD_GOOD, 0, 'v', "probe", (char *)0);
 CHECK(r.exit_code == UB_UFS_CONTINUITY && mm_of(&r) == UB_UFS_MM_RAW);
 sh("echo 512 > " ROOT "/sys/block/sda/queue/logical_block_size");
 r = run(FD_GOOD, 0, 'v', "probe", (char *)0);
 CHECK(r.exit_code == 0);
 EXP = &EXPECT;
 sh("echo 4096 > " ROOT "/sys/block/sda/queue/logical_block_size");             /* a pinned volume: another identity now */
 r = run(FD_GOOD, 0, 'v', "probe", (char *)0);
 CHECK(r.exit_code == UB_UFS_CONTINUITY && mm_of(&r) == UB_UFS_MM_KERNEL);
 world(0, 0);
}

/* ---- U4: the write sequence; U5: the medium lost at every call boundary ----------------------------- */
static int first_rename_index(void) { for (int i = 0; i < SH->n; i++) if (SH->log[i].fn == F_RENAME) return i + 1; return 0; }
static int cleanup_index(const struct result *r) {
 for (int i=0;i<r->nrec;i++) if (r->rec[i].phase==UB_UFS_P_REPLACED)
  for (int j=0;j<SH->n;j++) if (SH->log[j].records >= (i+1)*(int)UB_UFS_RECORD_BYTES) return j+1;
 return 0;
}
static void write_sequences(void) {
 struct result r;
 int n_present, n_absent;
 world(0, 0); src("menu", "[ui]\nnew=1\n");
 r = run(FD_GOOD, 0, 'v', "write", JOB "menu", "/mnt/usb/sub/ub820_menu.cfg", (char *)0);
 CHECK(r.exit_code == 0 && end_of(&r, 0, 0) == 0 && mnt_is("sub/ub820_menu.cfg", "[ui]\nnew=1\n") && !mnt_has("sub/ub820_menu.cfg.old"));
 CHECK(count_phase(&r, 0, UB_UFS_P_STAGED) == 1 && count_phase(&r, 0, UB_UFS_P_REPLACE_INTENT) == 1 && count_phase(&r, 0, UB_UFS_P_REPLACED) == 1);
 CHECK(r.nrec <= (int)UB_UFS_RECORDS_PER_OP);
 {  /* the intent record was delivered before R1: its record number precedes REPLACED, and R1 is the first rename */
  int intent = -1; for (int i = 0; i < r.nrec; i++) if (r.rec[i].phase == UB_UFS_P_REPLACE_INTENT) intent = i;
  CHECK(intent > 0 && r.rec[intent].call == UB_UFS_C_RENAME_R1);
 }
 n_present = SH->n;
 world(0, 0); src("n", "fresh\n");
 r = run(FD_GOOD, 0, 'v', "write", JOB "n", "/mnt/usb/sub/ub820_new.cfg", (char *)0);     /* target absent: R2 is the first rename */
 CHECK(r.exit_code == 0 && mnt_is("sub/ub820_new.cfg", "fresh\n"));
 for (int i = 0; i < r.nrec; i++) if (r.rec[i].phase == UB_UFS_P_REPLACE_INTENT) CHECK(r.rec[i].call == UB_UFS_C_RENAME_R2);
 n_absent = SH->n;
 /* U5: every boundary, both targets, before and after each call */
 for (int absent = 0; absent < 2; absent++) {
  int N = absent ? n_absent : n_present, fails = 0;
  for (int i = 1; i <= N; i++)
   for (int when = 0; when < 2; when++) {
    int rn, cu, expect;
    uint32_t aux = 0;
    world(0, 0); src("w", "payload\n");
    /* the clean run's indices of this world */
    r = run(FD_GOOD, 0, 'v', "write", JOB "w", absent ? "/mnt/usb/sub/ub820_new.cfg" : "/mnt/usb/sub/ub820_menu.cfg", (char *)0);
    rn = first_rename_index(); cu = cleanup_index(&r);
    world(0, 0); src("w", "payload\n");
    if (when) SH->replug_after = i; else SH->replug_before = i;
    r = run(FD_GOOD, 0, 'v', "write", JOB "w", absent ? "/mnt/usb/sub/ub820_new.cfg" : "/mnt/usb/sub/ub820_menu.cfg", (char *)0);
    expect = (cu && i >= cu) ? UB_UFS_DONE : i >= rn ? UB_UFS_UNKNOWN : UB_UFS_CONTINUITY;
    if (end_of(&r, 0, &aux) != expect) { if (!fails++) printf("  U5 %s %s call %d: got %d want %d\n", absent ? "absent" : "present", when ? "after" : "before", i, end_of(&r, 0, 0), expect); }
    if (expect == UB_UFS_DONE && !(aux & UB_UFS_END_CLEANUP_UNVERIFIED)) fails++;
    /* no mutating call after the change (the call itself excepted, for "before"); reads inside the
     * detecting check (its vendor probe and the tie's anchor reads) are allowed */
    if (expect != UB_UFS_DONE) {
     int extra = 0;
     for (int k = i + (when ? 0 : 1); k < SH->n; k++) {
      int fn = SH->log[k].fn;
      /* path-resolved mutations; handle-bound staging writes run until the check
       * after their sequence and can only touch <to>.new */
      if (fn == F_RENAME || fn == F_UNLINK || fn == F_MKDIR || (fn == F_OPEN && strstr(SH->log[k].b, "w"))) extra++;
     }
     if (extra) { if (!fails++) printf("  U5: %d mutating calls after the change at call %d\n", extra, i); }
    }
   }
  CHECK(fails == 0);
 }
}
/* ---- U6: provider errors ---------------------------------------------------------------------------- */
static int index_of(int fn, const char *needle, int nth) {
 for (int i = 0; i < SH->n; i++) if (SH->log[i].fn == fn && (!needle || strstr(SH->log[i].a, needle)) && !nth--) return i + 1;
 return 0;
}
static void provider_errors(void) {
 struct result r;
 const char *T = "/mnt/usb/sub/ub820_menu.cfg";
 /* find indices in a clean run */
 world(0, 0); src("w", "payload\n"); r = run(FD_GOOD, 0, 'v', "write", JOB "w", T, (char *)0);
 {
  int r1 = index_of(F_RENAME, "ub820_menu.cfg", 0), r2, wr = index_of(F_WRITE, 0, 0), opn = index_of(F_OPEN, ".new", 0);
  for (r2 = r1 + 1; r2 <= SH->n && SH->log[r2 - 1].fn != F_RENAME; r2++) {}
  world(0, 0); src("w", "payload\n"); SH->fail_at = r1;
  r = run(FD_GOOD, 0, 'v', "write", JOB "w", T, (char *)0);
  CHECK(r.exit_code == UB_UFS_UNKNOWN && end_of(&r, 0, 0) == UB_UFS_UNKNOWN);               /* R1 error: 10 */
  world(0, 0); src("w", "payload\n"); SH->fail_at = r1; SH->fail_after_effect = 1;
  r = run(FD_GOOD, 0, 'v', "write", JOB "w", T, (char *)0);
  CHECK(r.exit_code == UB_UFS_UNKNOWN);                                                      /* R1 failed after moving: 10 */
  world(0, 0); src("w", "payload\n"); SH->fail_at = r2; SH->fail_code=(int)0xffffd75fu;
  r = run(FD_GOOD, 0, 'v', "write", JOB "w", T, (char *)0);
  CHECK(r.exit_code == UB_UFS_RESTORED && mnt_is("sub/ub820_menu.cfg", "[external_subtitles]\nposition=-8\n"));   /* rolled back */
  { /* An ambiguous R2 leaves the pair and never attempts rollback. */
   world(0, 0); src("w", "payload\n"); SH->fail_at=r2;
   r=run(FD_GOOD,0,'v',"write",JOB "w",T,(char *)0);
   CHECK(r.exit_code==UB_UFS_UNKNOWN && !index_of(F_RENAME,0,2) && !index_of(F_UNLINK,0,0));
  }
  world(0, 0); src("w", "payload\n"); SH->fail_at = wr;
  r = run(FD_GOOD, 0, 'v', "write", JOB "w", T, (char *)0);
  CHECK(r.exit_code == UB_UFS_FAILED && mnt_has("sub/ub820_menu.cfg.new") && mnt_is("sub/ub820_menu.cfg", "[external_subtitles]\nposition=-8\n"));
  world(0, 0); src("w", "payload\n"); SH->fail_at = opn;
  r = run(FD_GOOD, 0, 'v', "write", JOB "w", T, (char *)0);
  CHECK(r.exit_code == UB_UFS_FAILED);
 }
 /* read-back mismatch: the stick returned other bytes for .new -> 14, .new preserved, target untouched */
 {
  int rb;
  world(0, 0); src("w", "payload\n"); r = run(FD_GOOD, 0, 'v', "write", JOB "w", T, (char *)0);
  rb = index_of(F_OPEN, ".new", 1);                                 /* the read-back open */
  world(0, 0); src("w", "payload\n"); SH->fail_at = rb;
  r = run(FD_GOOD, 0, 'v', "write", JOB "w", T, (char *)0);
  CHECK(r.exit_code == UB_UFS_FAILED && mnt_has("sub/ub820_menu.cfg.new"));
  /* the read-back succeeds with different bytes */
  world(0, 0); src("w", "payload\n"); r = run(FD_GOOD, 0, 'v', "write", JOB "w", T, (char *)0);
  rb = index_of(F_OPEN, ".new", 1);
  for (int k = rb; k < SH->n; k++) if (SH->log[k].fn == F_READ) { rb = k + 1; break; }
  world(0, 0); src("w", "payload\n"); SH->corrupt_read_at = rb;
  r = run(FD_GOOD, 0, 'v', "write", JOB "w", T, (char *)0);
  CHECK(r.exit_code == UB_UFS_FAILED && first_rename_index() == 0 && mnt_has("sub/ub820_menu.cfg.new") &&
        mnt_is("sub/ub820_menu.cfg", "[external_subtitles]\nposition=-8\n"));
 }
 /* a presence step's failing Stat is followed by a check: 14; lost meanwhile 13 */
 {
  int od;
  world(0, 0); r = run(FD_GOOD, 0, 'v', "read", "/mnt/usb/sub/none.cfg", JOB "o", (char *)0);
  od = index_of(F_STAT, 0, 0);
  world(0, 0); SH->fail_at = od;
  r = run(FD_GOOD, 0, 'v', "read", "/mnt/usb/sub/none.cfg", JOB "o", (char *)0);
  CHECK(r.exit_code == UB_UFS_FAILED && SH->n > od && SH->log[SH->n - 1].fn == F_MEDIA && callfail_rec(&r, UB_UFS_C_STAT) > 0);
  world(0, 0); SH->fail_at = od; SH->replug_after = od;
  r = run(FD_GOOD, 0, 'v', "read", "/mnt/usb/sub/none.cfg", JOB "o", (char *)0);
  CHECK(r.exit_code == UB_UFS_CONTINUITY);
 }
 /* W1a: a FIFO as the RAM source is refused at once, never written as an empty file */
 {
  world(0, 0); unlink(JOB "fifo");
  if (mkfifo(JOB "fifo", 0600)) perror("mkfifo");
  r = run(FD_GOOD, 0, 'v', "write", JOB "fifo", T, (char *)0);
  CHECK(r.exit_code == UB_UFS_FAILED && SH->n == 0 && mnt_is("sub/ub820_menu.cfg", "[external_subtitles]\nposition=-8\n"));
  unlink(JOB "fifo");
 }
 /* target absent and R2 fails: 10 */
 {
  int r2;
  world(0, 0); src("n", "x\n"); r = run(FD_GOOD, 0, 'v', "write", JOB "n", "/mnt/usb/sub/ub820_new.cfg", (char *)0);
  r2 = index_of(F_RENAME, 0, 0);
  world(0, 0); src("n", "x\n"); SH->fail_at = r2;
  r = run(FD_GOOD, 0, 'v', "write", JOB "n", "/mnt/usb/sub/ub820_new.cfg", (char *)0);
  CHECK(r.exit_code == UB_UFS_UNKNOWN);
 }
 /* W1a: a source over 1 MiB ends 9 before any provider call */
 {
  int fd = open(JOB "big", O_WRONLY | O_CREAT | O_TRUNC, 0600);
  if (ftruncate(fd, UB_UFS_FILE_MAX + 1)) perror("big");
  close(fd);
  world(0, 0); fd = open(JOB "big", O_WRONLY | O_CREAT | O_TRUNC, 0600); if (ftruncate(fd, UB_UFS_FILE_MAX + 1)) perror("big"); close(fd);
  r = run(FD_GOOD, 0, 'v', "write", JOB "big", T, (char *)0);
  CHECK(r.exit_code == UB_UFS_TOO_LARGE && SH->n == 0 && SH->init_calls == 0);   /* not even UFS_Init */
 }
}
/* ---- U7: reading .old; reads under a changing medium ------------------------------------------------- */
static void old_reads(void) {
 struct result r;
 world(0, 0);
 rename(MNT "/sub/ub820_menu.cfg", MNT "/sub/ub820_menu.cfg.old");             /* an interrupted replacement */
 /* the tie needs an anchor present on both sides: engage remains */
 r = run(FD_GOOD, 0, 'v', "load", "/mnt/usb/sub/ub820_menu.cfg", JOB "out", (char *)0);
 /* raw still has the menu file (the raw side was not renamed): the tie fails on that anchor */
 CHECK(r.exit_code == UB_UFS_CONTINUITY);
 world(0, 0);
 put_file("sub/other.cfg.new", "pending",7); put_file("sub/other.cfg.old", "older\n", 6);
 r = run(FD_GOOD, 0, 'v', "load", "/mnt/usb/sub/other.cfg", JOB "out", (char *)0);
 CHECK(r.exit_code == 0 && count_phase(&r, 0, UB_UFS_P_FROM_OLD) == 1);
 {
  char b[16] = {0}; int fd = open(JOB "out", O_RDONLY); ssize_t n = fd >= 0 ? read(fd, b, sizeof b) : 0; if (fd >= 0) close(fd);
  CHECK(n == 6 && !memcmp(b, "older\n", 6));
 }
 unlink(JOB "out");
 r = run(FD_GOOD, 0, 'r', "load", "/mnt/usb/sub/other.cfg", JOB "out", (char *)0);  /* mode r: never .old */
 CHECK(r.exit_code == UB_UFS_FAILED && access(JOB "out", F_OK));
 r = run(FD_GOOD, 0, 'r', "read", "/mnt/usb/sub/nothing.cfg", JOB "out", (char *)0);
 CHECK(r.exit_code == 0 && end_of(&r, 0, 0) == UB_UFS_ABSENT);
 /* every boundary of the .old load: 13, no RAM output */
 {
  int N, fails = 0;
  world(0, 0); put_file("sub/other.cfg.new", "pending",7); put_file("sub/other.cfg.old", "older\n", 6);
  r = run(FD_GOOD, 0, 'v', "load", "/mnt/usb/sub/other.cfg", JOB "out", (char *)0);
  N = SH->n;
  for (int i = 1; i <= N; i++) for (int when = 0; when < 2; when++) {
   world(0, 0); put_file("sub/other.cfg.new", "pending",7); put_file("sub/other.cfg.old", "older\n", 6); unlink(JOB "out");
   if (when) SH->replug_after = i; else SH->replug_before = i;
   r = run(FD_GOOD, 0, 'v', "load", "/mnt/usb/sub/other.cfg", JOB "out", (char *)0);
   if (r.exit_code != UB_UFS_CONTINUITY || !access(JOB "out", F_OK)) fails++;
  }
  CHECK(fails == 0);
 }
}
/* ---- U8-U10: records, descriptors, argv, SIGPIPE ------------------------------------------------------ */
static void records_and_descriptors(void) {
 struct result r, clean;
 const char *T = "/mnt/usb/sub/ub820_menu.cfg";
 int intent_at = -1;
 world(0, 0); src("w", "payload\n");
 clean = run(FD_GOOD, 0, 'v', "write", JOB "w", T, (char *)0);
 for (int i = 0; i < clean.nrec; i++) if (clean.rec[i].phase == UB_UFS_P_REPLACE_INTENT) intent_at = i;
 /* room for every record before the intent: the intent write fails (EAGAIN) -> 14, no rename */
 world(0, 0); src("w", "payload\n");
 r = run(PIPE_ROOM, intent_at, 'v', "write", JOB "w", T, (char *)0);
 CHECK(r.exit_code == UB_UFS_FAILED && first_rename_index() == 0 && mnt_is("sub/ub820_menu.cfg", "[external_subtitles]\nposition=-8\n"));
 /* room up to the intent: a later record fails after the rename -> 10 */
 world(0, 0); src("w", "payload\n");
 r = run(PIPE_ROOM, intent_at + 1, 'v', "write", JOB "w", T, (char *)0);
 CHECK(r.exit_code == UB_UFS_UNKNOWN);
 /* every record index lost in turn */
 {
  int fails = 0, cn;
  static struct call clean_log[512];
  world(0, 0); src("w", "payload\n");
  r = run(FD_GOOD, 0, 'v', "write", JOB "w", T, (char *)0);
  cn = SH->n; memcpy(clean_log, SH->log, sizeof clean_log);
  for (int k = 0; k < clean.nrec; k++) {
   int prefix = 1;
   world(0, 0); src("w", "payload\n");
   r = run(PIPE_ROOM, k, 'v', "write", JOB "w", T, (char *)0);
   /* the tool stopped where the record was lost: its calls are the clean run's first ones, no other */
   for (int i = 0; i < SH->n && i < 512; i++) if (i >= cn || SH->log[i].fn != clean_log[i].fn || strcmp(SH->log[i].a, clean_log[i].a)) prefix = 0;
   if (r.nrec != k || !prefix) { if (!fails++) printf("  U8 lost record %d: %d records, prefix %d\n", k, r.nrec, prefix); }
   if (k <= intent_at) {
    if (r.exit_code != UB_UFS_FAILED || first_rename_index()) { if (!fails++) printf("  U8 lost record %d: exit %d\n", k, r.exit_code); }
   } else if (r.exit_code != UB_UFS_UNKNOWN) { if (!fails++) printf("  U8 lost record %d: exit %d\n", k, r.exit_code); }
  }
  CHECK(fails == 0);
 }
 /* a lost P_PROBE is 14, not 13; a lost P_END of op 0 ends the run before op 1 */
 world(0, 0); put_file("sub/a.cfg", "a\n", 2);
 r = run(PIPE_ROOM, 1, 'v', "read", "/mnt/usb/sub/a.cfg", JOB "a", "read", "/mnt/usb/sub/a.cfg", JOB "b", (char *)0);
 CHECK(r.exit_code == UB_UFS_FAILED && index_of(F_OPEN, "a.cfg", 0) == 0);
 world(0, 0); put_file("sub/a.cfg", "a\n", 2);
 r = run(FD_GOOD, 0, 'v', "read", "/mnt/usb/sub/a.cfg", JOB "a", "read", "/mnt/usb/sub/a.cfg", JOB "b", (char *)0);
 {
  int end0 = -1;
  for (int i = 0; i < r.nrec; i++) if (r.rec[i].op == 0 && r.rec[i].phase == UB_UFS_P_END) end0 = i;
  world(0, 0); put_file("sub/a.cfg", "a\n", 2);
  r = run(PIPE_ROOM, end0, 'v', "read", "/mnt/usb/sub/a.cfg", JOB "a", "read", "/mnt/usb/sub/a.cfg", JOB "b", (char *)0);
  CHECK(r.exit_code == UB_UFS_FAILED && index_of(F_OPEN, "a.cfg", 1) == 0);
 }
 /* EPIPE: nobody reads; the run completes */
 world(0, 0); src("w", "payload\n");
 r = run(PIPE_CLOSED, 0, 'v', "write", JOB "w", T, (char *)0);
 CHECK(r.exit_code == 0 && mnt_is("sub/ub820_menu.cfg", "payload\n"));
 /* P_PROBE exactly once in a multi-op run */
 world(0, 0); put_file("sub/a.cfg", "a\n", 2);
 r = run(FD_GOOD, 0, 'v', "read", "/mnt/usb/sub/a.cfg", JOB "a", "read", "/mnt/usb/sub/b.cfg", JOB "b", "probe", (char *)0);
 CHECK(r.exit_code == 0 && count_phase(&r, 0, UB_UFS_P_PROBE) + count_phase(&r, 1, UB_UFS_P_PROBE) + count_phase(&r, 2, UB_UFS_P_PROBE) == 1);
 CHECK(end_of(&r, 1, 0) == UB_UFS_ABSENT && end_of(&r, 2, 0) == 0);
 /* "!" stops the run on ABSENT */
 r = run(FD_GOOD, 0, 'v', "load!", "/mnt/usb/sub/b.cfg", JOB "b", "probe", (char *)0);
 CHECK(r.exit_code == 0 && end_of(&r, 1, 0) == -1);
 /* descriptors and argv refused before UFS_Init */
 world(0, 0); r = run(FD_OTHER_FILE, 0, 'v', "probe", (char *)0); CHECK(r.exit_code == UB_UFS_USAGE && SH->init_calls == 0);
 world(0, 0); r = run(FD_NOT_PIPE, 0, 'v', "probe", (char *)0); CHECK(r.exit_code == UB_UFS_USAGE && SH->init_calls == 0);
 world(0, 0); r = run(FD_READ_END, 0, 'v', "probe", (char *)0); CHECK(r.exit_code == UB_UFS_USAGE && SH->init_calls == 0);
 world(0, 0); r = run(FD_UNLOCKED, 0, 'v', "probe", (char *)0); CHECK(r.exit_code == UB_UFS_USAGE && SH->init_calls == 0);
 world(0, 0); r = run(FD_NOBODY, 0, 'v', "probe", (char *)0); CHECK(r.exit_code == UB_UFS_USAGE && SH->init_calls == 0);
 world(0, 0); r = run(FD_REPLACED, 0, 'v', "probe", (char *)0); CHECK(r.exit_code == UB_UFS_USAGE && SH->init_calls == 0);
 world(0, 0); SH->flock_enolck = 1;                                     /* a fresh flock fails, not with EWOULDBLOCK */
 r = run(FD_GOOD, 0, 'v', "probe", (char *)0); CHECK(r.exit_code == UB_UFS_USAGE && SH->init_calls == 0);
 SH->flock_enolck = 0;
 world(0, 0); put_file("sub/a.cfg.old", "o\n", 2);
 r = run(FD_GOOD, 0, 'r', "read", "/mnt/usb/sub/a.cfg.old", JOB "x", (char *)0); CHECK(r.exit_code == UB_UFS_USAGE);   /* .old only in mode v */
 world(0, 0); src("w", "x");
 r = run(FD_GOOD, 0, 'r', "write", JOB "w", T, (char *)0); CHECK(r.exit_code == UB_UFS_USAGE && SH->init_calls == 0);
 r = run(FD_GOOD, 0, 'v', "read", "/mnt/usb/../etc/passwd", JOB "x", (char *)0); CHECK(r.exit_code == UB_UFS_USAGE);
 r = run(FD_GOOD, 0, 'v', "read", "/mnt/usb/sub/a b", JOB "x", (char *)0); CHECK(r.exit_code == UB_UFS_USAGE);
 r = run(FD_GOOD, 0, 'v', "read", "/mnt/usb/sub/a.cfg", "/tmp/elsewhere", (char *)0); CHECK(r.exit_code == UB_UFS_USAGE);
 r = run(FD_GOOD, 0, 'v', "probe", "probe", "probe", "probe", "probe", (char *)0); CHECK(r.exit_code == UB_UFS_USAGE);
 r = run(FD_GOOD, 0, 'v', "read", "/mnt/usb/sub/a.cfg", (char *)0); CHECK(r.exit_code == UB_UFS_USAGE);
 CHECK(SH->init_calls == 0);
}
static void cleanup_stop(void) {
 struct result r;
 int cu;
 world(0, 0); src("w", "one\n"); src("v", "two\n");
 r = run(FD_GOOD, 0, 'v', "write", JOB "w", "/mnt/usb/sub/ub820_menu.cfg", "write", JOB "v", "/mnt/usb/sub/ub820_x.cfg", (char *)0);
 CHECK(r.exit_code == 0 && mnt_is("sub/ub820_x.cfg", "two\n"));
 cu = index_of(F_UNLINK, "ub820_menu.cfg.old", 0);              /* Only the displaced target. */
 world(0, 0); src("w", "one\n"); src("v", "two\n"); SH->replug_after = cu;
 r = run(FD_GOOD, 0, 'v', "write", JOB "w", "/mnt/usb/sub/ub820_menu.cfg", "write", JOB "v", "/mnt/usb/sub/ub820_x.cfg", (char *)0);
 {
  uint32_t aux = 0;
  int e0 = end_of(&r, 0, &aux);
  if (r.exit_code || e0) printf("  cleanup_stop: exit %d end0 %d aux %u n %d cu %d\n", r.exit_code, e0, aux, SH->n, cu);
  CHECK(r.exit_code == 0 && end_of(&r, 0, &aux) == UB_UFS_DONE && (aux & UB_UFS_END_CLEANUP_UNVERIFIED));
  CHECK(count_phase(&r, 1, UB_UFS_P_BEGIN) == 0 && !mnt_has("sub/ub820_x.cfg") && !index_of(F_RENAME,0,2));   /* at most the check's vendor call, nothing more */
 }
}
/* R-6: a provider call fails and the record of its failure is lost too: the handle was closed first,
 * nothing follows (no provider call, no record), 14 before the intent and 10 after. A cleanup's swap is
 * seen by the check after it; W6 never unlinks a .old that was not there. */
static int index_after(int fn, int from) { for (int i = from; i < SH->n; i++) if (SH->log[i].fn == fn) return i + 1; return 0; }
static int callfail_rec(const struct result *r, int call) { for (int i = 0; i < r->nrec; i++) if (r->rec[i].phase == UB_UFS_P_CALL_FAIL && r->rec[i].call == call) return i; return -1; }
static void r6_paired(void) {
 struct result r;
 const char *T = "/mnt/usb/sub/ub820_menu.cfg";
 int at, k, fails = 0;
 struct { const char *name; int fn, call, want, last_fn; } cases[] = {
  {"write W1", F_WRITE, UB_UFS_C_WRITE, UB_UFS_FAILED, F_CLOSE},
  {"close .new", F_CLOSE, UB_UFS_C_CLOSE_NEW, UB_UFS_FAILED, F_CLOSE},
  {"rename R2", F_RENAME, UB_UFS_C_RENAME_R2, UB_UFS_UNKNOWN, F_RENAME}};
 /* a read op's UFS_Read: the read after its own open (the tie reads anchors before) */
 world(0, 0); put_file("sub/a.cfg", "a\n", 2);
 r = run(FD_GOOD, 0, 'v', "read", "/mnt/usb/sub/a.cfg", JOB "a", (char *)0);
 at = index_after(F_READ, index_of(F_OPEN, "a.cfg", 0));
 world(0, 0); put_file("sub/a.cfg", "a\n", 2); SH->fail_at = at;
 r = run(FD_GOOD, 0, 'v', "read", "/mnt/usb/sub/a.cfg", JOB "a", (char *)0);
 k = callfail_rec(&r, UB_UFS_C_READ);
 CHECK(k > 0 && r.exit_code == UB_UFS_FAILED && SH->log[at].fn == F_CLOSE);     /* closed before the record */
 world(0, 0); put_file("sub/a.cfg", "a\n", 2); SH->fail_at = at;
 r = run(PIPE_ROOM, k, 'v', "read", "/mnt/usb/sub/a.cfg", JOB "a", (char *)0);
 CHECK(r.exit_code == UB_UFS_FAILED && SH->n == at + 1 && SH->log[at].fn == F_CLOSE);   /* the close, then nothing */
 for (unsigned c = 0; c < sizeof cases / sizeof cases[0]; c++) {
  world(0, 0); src("w", "payload\n");
  r = run(FD_GOOD, 0, 'v', "write", JOB "w", T, (char *)0);
  if (cases[c].fn == F_CLOSE) at = index_after(F_CLOSE, index_of(F_WRITE, 0, 0));   /* the .new close after W1 */
  else if (cases[c].fn == F_RENAME) at = index_of(F_RENAME, 0, 1);
  else at = index_of(cases[c].fn, 0, 0);
  world(0, 0); src("w", "payload\n"); SH->fail_at = at;
  r = run(FD_GOOD, 0, 'v', "write", JOB "w", T, (char *)0);
  k = callfail_rec(&r, cases[c].call);
  world(0, 0); src("w", "payload\n"); SH->fail_at = at;
  r = run(PIPE_ROOM, k, 'v', "write", JOB "w", T, (char *)0);
  {
   int last = SH->n ? SH->log[SH->n - 1].fn : 0;
   int expect_n = cases[c].fn == F_WRITE ? at + 1 : at;           /* a failed write: its handle's close follows */
   if (k <= 0 || r.exit_code != cases[c].want || SH->n != expect_n || last != cases[c].last_fn) {
    if (!fails++) printf("  R-6 %s: record %d exit %d calls %d (want %d) last %d\n", cases[c].name, k, r.exit_code, SH->n, expect_n, last);
   }
  }
 }
 CHECK(fails == 0);
 /* An uncertain write keeps the unverified .new file. A stick change noticed after it still decides the result. */
 world(0, 0); src("w", "payload\n");
 r = run(FD_GOOD, 0, 'v', "write", JOB "w", T, (char *)0);
 at = index_of(F_WRITE, 0, 0);
 world(0, 0); src("w", "payload\n"); SH->fail_at = at;
 r = run(FD_GOOD, 0, 'v', "write", JOB "w", T, (char *)0);
 k = index_of(F_UNLINK, ".new", 0);
 CHECK(r.exit_code == UB_UFS_FAILED && !k && mnt_has("sub/ub820_menu.cfg.new"));
 world(0, 0); src("w", "payload\n"); SH->fail_at = at; SH->replug_after = at;
 r = run(FD_GOOD, 0, 'v', "write", JOB "w", T, (char *)0);
 CHECK(r.exit_code == UB_UFS_CONTINUITY && mm_of(&r) != 0);
 /* W6: the target was absent and no .old was listed: no advisory unlink of .old */
 world(0, 0); src("n", "fresh\n");
 r = run(FD_GOOD, 0, 'v', "write", JOB "n", "/mnt/usb/sub/ub820_new.cfg", (char *)0);
 CHECK(r.exit_code == 0 && index_of(F_UNLINK, ".old", 0) == 0);
}
static void mkdir_op(void) {
 struct result r;
 world(0, 0);
 r = run(FD_GOOD, 0, 'v', "mkdir", "/mnt/usb/ub820", "mkdir", "/mnt/usb/ub820", (char *)0);  /* the second: exists */
 CHECK(r.exit_code == 0 && mnt_has("ub820"));
}

/* ---- more regressions ----------------------------------------------------------------------------------- */
extern int ufs3_raw_fail_lba;
static void classify_run(const struct result *r, uint8_t count, const uint8_t *opc, uint8_t cls[UB_UFS_OPS_MAX], int *complete) {
 struct ub_ufs_gram_ctx gc;
 struct ub_ufs_gram g;
 uint8_t ver;
 memset(&gc, 0, sizeof gc);
 gc.mode = UB_UFS_MODE_VERIFIED; gc.count = count; gc.known = 1; gc.pinned_fs = EXPECT.fs; gc.pinned_lba = EXPECT.vol_lba;
 gc.pinned_digest = EXPECT.vbr_digest; gc.disk_sectors = EXPECT.disk_sectors;
 for (unsigned i = 0; i < count; i++) gc.opc[i] = opc[i];
 ub_ufs_gram_init(&g, &gc, 0x0badc0deu);
 for (int i = 0; i < r->nrec; i++) ub_ufs_gram_step(&g, &r->rec[i]);
 *complete = ub_ufs_gram_complete(&g, WIFEXITED(r->status), r->exit_code);
 ub_ufs_gram_classify(&g, WIFEXITED(r->status), r->exit_code, cls, &ver);
}
static void failed_ops(void) {
 struct result r;
 const char *T = "/mnt/usb/sub/ub820_menu.cfg";
 uint8_t cls[UB_UFS_OPS_MAX];
 int complete;
 /* one failed read of a candidate's boot sector is a raw I/O error (MM_RAW: the store retries),
  * never "unverifiable" (T4: no retry until the next attachment); the retry on the same identity passes */
 world(0, 0); EXP = &SYSFS_ONLY;
 ufs3_raw_fail_lba = 2048;                                   /* the child's copy fails once */
 r = run(FD_GOOD, 0, 'v', "probe", (char *)0);
 CHECK(r.exit_code == UB_UFS_CONTINUITY && mm_of(&r) == UB_UFS_MM_RAW);
 ufs3_raw_fail_lba = -1;
 r = run(FD_GOOD, 0, 'v', "probe", (char *)0);
 CHECK(r.exit_code == 0 && r.rec[1].phase == UB_UFS_P_VOLUME && (uint32_t)r.rec[1].rc == EXPECT.vol_lba);
 EXP = &EXPECT;
 /* A failed mutator ends the batch even without a stop flag. */
 {
  static const uint8_t ww[2] = {UB_UFS_OP_WRITE, UB_UFS_OP_WRITE};
  world(0, 0); unlink(JOB "gone"); src("v", "two\n");
  r = run(FD_GOOD, 0, 'v', "write", JOB "gone", "/mnt/usb/sub/ub820_a.cfg", "write", JOB "v", "/mnt/usb/sub/ub820_x.cfg", (char *)0);
  classify_run(&r, 2, ww, cls, &complete);
  CHECK(r.exit_code == UB_UFS_FAILED && complete && cls[0] == UB_UFS_FAILED && cls[1] == UB_UFS_FAILED && !mnt_has("sub/ub820_x.cfg"));
  /* No provider initialisation after the failure. */
  world(0, 0); unlink(JOB "gone"); src("v", "two\n"); SH->init_fail = 1;
  r = run(FD_GOOD, 0, 'v', "write", JOB "gone", "/mnt/usb/sub/ub820_a.cfg", "write", JOB "v", "/mnt/usb/sub/ub820_x.cfg", (char *)0);
  classify_run(&r, 2, ww, cls, &complete);
  CHECK(r.exit_code == UB_UFS_FAILED && !SH->init_calls && complete && cls[0] == UB_UFS_FAILED && cls[1] == UB_UFS_FAILED && count_phase(&r, 1, UB_UFS_P_BEGIN) == 0);
  SH->init_fail = 0;
 }
 /* a provider error and an attachment change together: the post-check runs after the failure's
  * record, before P_END (13 before the intent, 10 after) */
 {
  int opn, r1, r2, rb;
  world(0, 0); src("w", "payload\n"); r = run(FD_GOOD, 0, 'v', "write", JOB "w", T, (char *)0);
  opn = index_of(F_OPEN, ".new", 0); r1 = index_of(F_RENAME, "ub820_menu.cfg", 0);
  for (r2 = r1 + 1; r2 <= SH->n && SH->log[r2 - 1].fn != F_RENAME; r2++) {}
  world(0, 0); src("w", "payload\n"); SH->fail_at = opn; SH->replug_after = opn;     /* W1: staging open */
  r = run(FD_GOOD, 0, 'v', "write", JOB "w", T, (char *)0);
  CHECK(r.exit_code == UB_UFS_CONTINUITY && mm_of(&r) && callfail_rec(&r, UB_UFS_C_OPEN_NEW) >= 0);
  world(0, 0); src("w", "payload\n"); SH->fail_at = r1; SH->replug_after = r1;       /* R1 */
  r = run(FD_GOOD, 0, 'v', "write", JOB "w", T, (char *)0);
  CHECK(r.exit_code == UB_UFS_UNKNOWN && mm_of(&r) && callfail_rec(&r, UB_UFS_C_RENAME_R1) >= 0);
  world(0, 0); src("w", "payload\n"); SH->fail_at = r2; SH->fail_code=(int)0xffffd75fu;
  r = run(FD_GOOD, 0, 'v', "write", JOB "w", T, (char *)0);
  for (rb = r2 + 1; rb <= SH->n && SH->log[rb - 1].fn != F_RENAME; rb++) {}
  world(0, 0); src("w", "payload\n"); SH->fail_at = r2; SH->fail_code=(int)0xffffd75fu; SH->fail_at2 = rb; SH->replug_after = rb;   /* a failed rollback */
  r = run(FD_GOOD, 0, 'v', "write", JOB "w", T, (char *)0);
  CHECK(r.exit_code == UB_UFS_UNKNOWN && mm_of(&r) && !count_phase(&r,0,UB_UFS_P_REPLACED));
  world(0, 0); src("n", "x\n"); r = run(FD_GOOD, 0, 'v', "write", JOB "n", "/mnt/usb/sub/ub820_new.cfg", (char *)0);
  r2 = index_of(F_RENAME, 0, 0);
  world(0, 0); src("n", "x\n"); SH->fail_at = r2; SH->replug_after = r2;               /* R2 with no target */
  r = run(FD_GOOD, 0, 'v', "write", JOB "n", "/mnt/usb/sub/ub820_new.cfg", (char *)0);
  CHECK(r.exit_code == UB_UFS_UNKNOWN && mm_of(&r) && callfail_rec(&r, UB_UFS_C_RENAME_R2) >= 0);
 }
 /* W6's failed unlink of .old with a passing check still stops the run after its END */
 {
  int cu;
  world(0, 0); src("w", "one\n"); src("v", "two\n");
  r = run(FD_GOOD, 0, 'v', "write", JOB "w", T, "write", JOB "v", "/mnt/usb/sub/ub820_x.cfg", (char *)0);
  cu = index_of(F_UNLINK, "ub820_menu.cfg.old", 0);
  world(0, 0); src("w", "one\n"); src("v", "two\n"); SH->fail_at = cu;
  r = run(FD_GOOD, 0, 'v', "write", JOB "w", T, "write", JOB "v", "/mnt/usb/sub/ub820_x.cfg", (char *)0);
  {
   uint32_t aux = 0;
   CHECK(r.exit_code == 0 && end_of(&r, 0, &aux) == UB_UFS_DONE && (aux & UB_UFS_END_CLEANUP_UNVERIFIED) && !mm_of(&r));
   CHECK(callfail_rec(&r, UB_UFS_C_UNLINK_OLD) >= 0 && count_phase(&r, 1, UB_UFS_P_BEGIN) == 0 && !mnt_has("sub/ub820_x.cfg"));
  }
 }
}
/* ---- presence (P1-P3), W1b's raw read-back (P4), owned destinations (P5), stderr (P6),
 * mkdir's confirmation (G3), mode r (G4), the raw read rule (R1) --------------------------------------- */
static int has_call(const struct result *r, int call) { for (int i = 0; i < r->nrec; i++) if (r->rec[i].call == call) return 1; return 0; }
static int calls_since(int n0, int fn) { int n = 0; for (int i = n0; i < SH->n && i < 512; i++) n += SH->log[i].fn == fn; return n; }
static int err_lines(const struct result *r) { int n = 0; for (const char *c = r->err; *c; c++) n += *c == '\n'; return n; }
static const char *err_line(const struct result *r, int k, char *out, size_t cap) {
 const char *c = r->err;
 for (int i = 0; i < k && c; i++) { c = strchr(c, '\n'); if (c) c++; }
 if (!c || !*c) { out[0] = 0; return out; }
 snprintf(out, cap, "%.*s", (int)(strchr(c, '\n') ? strchr(c, '\n') - c : (long)strlen(c)), c);
 return out;
}
static void mnt_dir(const char *rel) { char p[300]; snprintf(p, sizeof p, "%s/%s", MNT, rel); mkdir(p, 0755); }
static void ov(uint8_t kind, const char *rel, const char *n11) { fs_ov_add(&SH->ov, kind, rel, n11); sync_raw(); }

/* P1: mode r asks two Stats in one bracket; ABSENT only when both say 0xffffd886; never a
 * folder handle, never a raw view */
static void p1_mode_r(void) {
 struct result r;
 world(0, 0);
 r = run(FD_GOOD, 0, 'r', "read", "/mnt/usb/sub/none.cfg", JOB "o", (char *)0);
 CHECK(r.exit_code == 0 && end_of(&r, 0, 0) == UB_UFS_ABSENT && index_of(F_STAT, "none.cfg", 0) && index_of(F_STAT, "none.cfg.old", 0));
 put_file("sub/a.cfg", "a\n", 2);
 {
  int n0 = SH->n;
  r = run(FD_GOOD, 0, 'r', "read", "/mnt/usb/sub/a.cfg", JOB "o", (char *)0);
  CHECK(r.exit_code == 0 && end_of(&r, 0, 0) == UB_UFS_DONE && !calls_since(n0, F_STAT));   /* opened: no presence */
 }
 SH->open_fail[0] = 0; snprintf(SH->open_fail, sizeof SH->open_fail, "/a.cfg");      /* there, and does not open */
 r = run(FD_GOOD, 0, 'r', "read", "/mnt/usb/sub/a.cfg", JOB "o", (char *)0);
 CHECK(r.exit_code == UB_UFS_FAILED && end_of(&r, 0, 0) == UB_UFS_FAILED);
 SH->open_fail[0] = 0;
 mnt_dir("sub/dd");                                              /* a folder of that name */
 r = run(FD_GOOD, 0, 'r', "read", "/mnt/usb/sub/dd", JOB "o", (char *)0);
 CHECK(r.exit_code == UB_UFS_FAILED);
 put_file("sub/b.cfg.old", "o\n", 2);                            /* only .old: not absent */
 r = run(FD_GOOD, 0, 'r', "read", "/mnt/usb/sub/b.cfg", JOB "o", (char *)0);
 CHECK(r.exit_code == UB_UFS_FAILED);
 SH->fail_fn = F_STAT; SH->fail_code = (int)0xffffd75fu;          /* any other code is a failure, never "absent" */
 r = run(FD_GOOD, 0, 'r', "read", "/mnt/usb/sub/none.cfg", JOB "o", (char *)0);
 CHECK(r.exit_code == UB_UFS_FAILED && callfail_rec(&r, UB_UFS_C_STAT) > 0 && SH->log[SH->n - 1].fn == F_MEDIA);   /* owed check ran */
 SH->fail_code = 5;                                              /* a positive code: still a failure */
 r = run(FD_GOOD, 0, 'r', "read", "/mnt/usb/sub/none.cfg", JOB "o", (char *)0);
 CHECK(r.exit_code == UB_UFS_FAILED);
 SH->fail_fn = 0; SH->fail_code = 0;
 CHECK(SH->dir_calls == 0 && SH->vol_opens == 0);
}
/* P2: mode v: the raw view and the Stat view of TARGET, PREVIOUS, PARKED; their union decides;
 * a disagreement is one stderr line; no folder handle for any opcode */
static void p2_matrix(void) {
 struct result r;
 const char *N = "/mnt/usb/sub/ub820_m.cfg";
 struct { const char *what; int mnt_target, mnt_old, mnt_parked; uint8_t ov_kind; const char *ov_rel; int want_read, want_load, line; } m[] = {
  {"neither",          0, 0, 0, 0, 0,                         UB_UFS_ABSENT, UB_UFS_ABSENT, 0},
  {"TARGET raw only",  0, 0, 0, FS_EXTRA, "sub/ub820_m.cfg",  UB_UFS_FAILED, UB_UFS_FAILED, 1},
  {"TARGET Stat only", 1, 0, 0, FS_HIDE, "sub/ub820_m.cfg",   UB_UFS_FAILED, UB_UFS_FAILED, 1},
  {"TARGET both",      1, 0, 0, 0, 0,                         UB_UFS_FAILED, UB_UFS_FAILED, 0},
  {"PREVIOUS raw only", 0, 0, 0, FS_EXTRA, "sub/ub820_m.cfg.old", UB_UFS_FAILED, UB_UFS_FAILED, 1},   /* .old not a file per Stat */
  {"PREVIOUS Stat only", 0, 1, 0, FS_HIDE, "sub/ub820_m.cfg.old", UB_UFS_FAILED, UB_UFS_FAILED, 1},
  {"PREVIOUS both",    0, 1, 0, 0, 0,                         UB_UFS_FAILED, UB_UFS_ABSENT, 0},
  {"PARKED raw only",  0, 0, 0, FS_EXTRA, "sub/ub820_m.tp3",  UB_UFS_FAILED, UB_UFS_FAILED, 0},
  {"PARKED mount only", 0, 0, 1, FS_HIDE, "sub/ub820_m.tp3",  UB_UFS_ABSENT, UB_UFS_ABSENT, 0},       /* not Stat-checked */
  {"PARKED both",      0, 0, 1, 0, 0,                         UB_UFS_FAILED, UB_UFS_FAILED, 0},
  {"8.3 name of another long name", 0, 0, 0, FS_EXTRA, "sub/other", UB_UFS_FAILED, UB_UFS_FAILED, 1}};
 int fails = 0;
 for (unsigned k = 0; k < sizeof m / sizeof m[0]; k++)
  for (int load = 0; load < 2; load++) {
   int want = load ? m[k].want_load : m[k].want_read, line = m[k].line;
   if (FS_EXFAT && !strcmp(m[k].ov_rel ? m[k].ov_rel : "", "sub/other")) { want = UB_UFS_ABSENT; line = 0; }   /* no 8.3 names: another name */
   world(0, 0);
   if (m[k].mnt_target) mnt_file("sub/ub820_m.cfg", "t\n", 2);
   if (m[k].mnt_old) mnt_file("sub/ub820_m.cfg.old", "o\n", 2);
   if (m[k].mnt_parked) mnt_file("sub/ub820_m.tp3", "p\n", 2);
   if (m[k].ov_kind) fs_ov_add(&SH->ov, m[k].ov_kind, m[k].ov_rel, 0);
   if (!strcmp(m[k].ov_rel ? m[k].ov_rel : "", "sub/other")) {   /* DFAT resolves a name by its 8.3 name too */
    struct fs_ov *o = &SH->ov.o[SH->ov.n - 1];
    memcpy(o->n11, "UB820_M CFG", 11); snprintf((char *)o->data, sizeof o->data, "unrelated_long_name.txt"); o->len = 1;
   }
   sync_raw();
   snprintf(SH->open_fail, sizeof SH->open_fail, "/ub820_m.cfg");          /* the target never opens: presence decides */
   r = run(FD_GOOD, 0, 'v', load ? "load" : "read", N, JOB "o", (char *)0);
   if (end_of(&r, 0, 0) != want || (strstr(r.err, " presence /mnt/usb/sub/ub820_m.cfg raw=") != 0) != line) {
    if (!fails++) printf("  P2 %s %s: end %d (want %d) lines %d: %s\n", m[k].what, load ? "load" : "read", end_of(&r, 0, 0), want, err_lines(&r), r.err);
   }
  }
 CHECK(fails == 0);
 /* W3': raw only TARGET or PARKED blocks the rename; Stat only TARGET too */
 {
  static const struct { uint8_t kind; const char *rel; int mnt_target; } w[] = {
   {FS_EXTRA, "sub/ub820_w.cfg", 0}, {FS_EXTRA, "sub/ub820_w.tp0", 0}, {FS_HIDE, "sub/ub820_w.cfg", 1}};
  for (unsigned k = 0; k < 3; k++) {
   world(0, 0); src("w", "payload\n");
   if (w[k].mnt_target) mnt_file("sub/ub820_w.cfg", "dir\n", 4);
   fs_ov_add(&SH->ov, w[k].kind, w[k].rel, 0); sync_raw();
   snprintf(SH->open_fail, sizeof SH->open_fail, "/ub820_w.cfg");         /* W2: the target does not open */
   r = run(FD_GOOD, 0, 'v', "write", JOB "w", "/mnt/usb/sub/ub820_w.cfg", (char *)0);
   CHECK(r.exit_code == UB_UFS_FAILED && first_rename_index() == 0 && !mnt_has("sub/ub820_w.cfg.new"));
  }
 }
 /* zero folder calls for all five opcodes */
 world(0, 0); src("w", "payload\n");
 r = run(FD_GOOD, 0, 'v', "probe", "read", "/mnt/usb/sub/none.cfg", JOB "a", "load", "/mnt/usb/sub/none2.cfg", JOB "b", "write", JOB "w", "/mnt/usb/sub/ub820_n.cfg", (char *)0);
 CHECK(r.exit_code == 0 && SH->dir_calls == 0);
 world(0, 0);
 SH->fail_fn = F_MKDIR; SH->fail_code=(int)0xffffd825u;                                          /* the confirmation path */
 r = run(FD_GOOD, 0, 'v', "mkdir", "/mnt/usb/ub820", (char *)0);
 CHECK(r.exit_code == UB_UFS_FAILED && SH->dir_calls == 0 && index_of(F_STAT, "ub820", 0));
}
/* P3: both parking families in ufs_names.h block ABSENT and W3' */
static void p3_parking(void) {
 struct result r;
 static const struct { const char *name, *rel, *n11; } rd[] = {
  {"foo.cfg", "sub/foo.tp3", 0}, {"foo.cfg", "sub/foo.cfg.tp7", 0}, {"foo.cfg", "sub/x", "FOOCFG~1TP0"},
  {"ssh_hostkey", "sub/ssh_hostkey.tp0", 0}};
 static const struct { const char *to, *rel, *n11; } wr[] = {
  {"/mnt/usb/sub/ub820_a.cfg", "sub/ub820_a.tp3", 0}, {"/mnt/usb/sub/ub820_a.cfg", "sub/ub820_a.cfg.tp7", 0},
  {"/mnt/usb/sub/ub820_a.cfg", "sub/x", "UB820_ACTP0"}, {"/mnt/usb/sub/ssh_hostkey", "sub/ssh_hostkey.tp0", 0}};
 for (unsigned k = 0; k < 4; k++) {
  char path[96];
  if (FS_EXFAT && rd[k].n11) continue;                          /* an 8.3 name: exFAT has none */
  world(0, 0);
  fs_ov_add(&SH->ov, FS_EXTRA, rd[k].rel, rd[k].n11); sync_raw();
  snprintf(path, sizeof path, "/mnt/usb/sub/%s", rd[k].name);
  r = run(FD_GOOD, 0, 'v', "read", path, JOB "o", (char *)0);
  if (end_of(&r, 0, 0) != UB_UFS_FAILED) printf("  P3 read %s with %s: end %d\n", rd[k].name, rd[k].n11 ? rd[k].n11 : rd[k].rel, end_of(&r, 0, 0));
  CHECK(end_of(&r, 0, 0) == UB_UFS_FAILED);
  world(0, 0); src("w", "payload\n");
  fs_ov_add(&SH->ov, FS_EXTRA, wr[k].rel, wr[k].n11); sync_raw();
  r = run(FD_GOOD, 0, 'v', "write", JOB "w", wr[k].to, (char *)0);
  if (r.exit_code != UB_UFS_FAILED) printf("  P3 write %s with %s: exit %d\n", wr[k].to, wr[k].n11 ? wr[k].n11 : wr[k].rel, r.exit_code);
  CHECK(r.exit_code == UB_UFS_FAILED && first_rename_index() == 0);
 }
}
/* P4: W1b's raw read-back: absent, another size, a folder, a byte, FAT2 on the last cluster, an
 * I/O error: .new kept, the target untouched, END 14; 13 when the stick changes during the save */
static void p4_readback(void) {
 struct result r;
 const char *T = "/mnt/usb/sub/ub820_menu.cfg", *menu = "[external_subtitles]\nposition=-8\n";
 static const struct { const char *what; uint8_t kind; const char *line; } c[] = {
  {"absent", FS_HIDE, "RAW differs"}, {"size", FS_CONTENT, "RAW differs"}, {"folder", FS_DIR, "RAW differs"},
  {"byte", FS_FLIP, "RAW differs"}, {"FAT2", FS_FAT2_LAST, FS_EXFAT ? "RAW struct" : "RAW mirror"}, {"I/O", 0, "RAW io"}};
 for (unsigned k = 0; k < sizeof c / sizeof c[0]; k++) {
  int media = 0;
  for (int lose = 0; lose < 2; lose++) {
   world(0, 0); src("w", "payload\n");
   if (c[k].kind) fs_ov_add(&SH->ov, c[k].kind, "sub/ub820_menu.cfg.new", 0);
   if (c[k].kind == FS_CONTENT) { SH->ov.o[0].len = 3; memcpy(SH->ov.o[0].data, "pay", 3); }
   if (!c[k].kind) SH->vol_fail = 1;
   if (lose) SH->replug_before = media;
   r = run(FD_GOOD, 0, 'v', "write", JOB "w", T, (char *)0);
   if (!lose) {
    int un = index_of(F_UNLINK, ".new", 0);
    CHECK(r.exit_code == UB_UFS_FAILED && end_of(&r, 0, 0) == UB_UFS_FAILED && !un && first_rename_index() == 0 &&
          mnt_is("sub/ub820_menu.cfg", menu) && strstr(r.err, c[k].line));
    CHECK(!count_phase(&r, 0, UB_UFS_P_STAGED));
    media = index_of(F_MEDIA,0,0);
    CHECK(media>0);
   } else CHECK(r.exit_code == UB_UFS_CONTINUITY && index_of(F_UNLINK, ".new", 0) == 0);
  }
 }
}
/* P5: owned destinations in the tool's argv */
static void p5_owned(void) {
 struct result r;
 static const char *ok[] = {"/mnt/usb/sub/ub820_menu.cfg", "/mnt/usb/sub/ub820_subtitles.cfg", "/mnt/usb/sub/ub820_encodings.cfg",
  "/mnt/usb/sub/ub820_submenu.log", "/mnt/usb/sub/ub820_submenu.prev.log", "/mnt/usb/sub/subtitle_style.cfg",
  "/mnt/usb/sub/subtitle_style.yours.cfg", "/mnt/usb/sub/subtitle_style.before.cfg", "/mnt/usb/sub/subtitle_style.yours.before.cfg",
  "/mnt/usb/sub/ssh_hostkey", "/mnt/usb/sub/ssh_hostkey.bad", "/mnt/usb/ub820/state/ub820_menu.cfg"};
 static const char *bad[] = {"/mnt/usb/sub/sub.srt", "/mnt/usb/sub/x.srt", "/mnt/usb/LOADER.MKV", "/mnt/usb/sub/ub820_menu.cfg.old",
  "/mnt/usb/sub/foo/ub820_x", "/mnt/usb/sub/ub820_x.TP3", "/mnt/usb/sub/ssh_hostkeyx", "/mnt/usb/ub820x/a"};
 world(0, 0); unlink(JOB "gone");
 for (unsigned k = 0; k < sizeof ok / sizeof ok[0]; k++) {      /* accepted: the run reaches W1a (its source is gone) */
  r = run(FD_GOOD, 0, 'v', "write", JOB "gone", ok[k], (char *)0);
  if (r.exit_code != UB_UFS_FAILED) printf("  P5 %s refused (%d)\n", ok[k], r.exit_code);
  CHECK(r.exit_code == UB_UFS_FAILED);
 }
 for (unsigned k = 0; k < sizeof bad / sizeof bad[0]; k++) {
  r = run(FD_GOOD, 0, 'v', "write", JOB "gone", bad[k], (char *)0);
  CHECK(r.exit_code == UB_UFS_USAGE && r.nrec == 0);
 }
 r = run(FD_GOOD, 0, 'v', "mkdir", "/mnt/usb/sub/x", (char *)0); CHECK(r.exit_code == UB_UFS_USAGE);
 CHECK(SH->init_calls == 0);                                     /* refused before UFS_Init, accepted ones stop at W1a */
 r = run(FD_GOOD, 0, 'v', "mkdir", "/mnt/usb/ub820/fonts", (char *)0); CHECK(r.exit_code != UB_UFS_USAGE);
 r = run(FD_GOOD, 0, 'v', "read", "/mnt/usb/sub/sub.srt", JOB "o", (char *)0); CHECK(r.exit_code != UB_UFS_USAGE);   /* reads stay free */
}
/* P6: one line per terminal failure, the native code in decimal and hex, at most 8 per run */
static void p6_lines(void) {
 struct result r;
 char line[512];
 world(0, 0); src("a", "1\n"); src("b", "2\n"); src("c", "3\n"); src("d", "4\n");
 for (int i = 0; i < 4; i++) {                                    /* targets there; raw shows a .old Stat does not */
  char rel[64]; snprintf(rel, sizeof rel, "sub/ub820_p%d.cfg", i); mnt_file(rel, "t\n", 2);
  snprintf(rel, sizeof rel, "sub/ub820_p%d.cfg.old", i); fs_ov_add(&SH->ov, FS_EXTRA, rel, 0);
 }
 sync_raw();
 SH->fail_fn = F_UNLINK; SH->fail_code = (int)0xffffd75fu;
 r = run(FD_GOOD, 0, 'v', "write", JOB "a", "/mnt/usb/sub/ub820_p0.cfg", "write", JOB "b", "/mnt/usb/sub/ub820_p1.cfg",
         "write", JOB "c", "/mnt/usb/sub/ub820_p2.cfg", "write", JOB "d", "/mnt/usb/sub/ub820_p3.cfg", (char *)0);
 CHECK(r.exit_code==UB_UFS_FAILED && end_of(&r,0,0)==UB_UFS_FAILED && !count_phase(&r,1,UB_UFS_P_BEGIN));
 CHECK(!index_of(F_UNLINK,0,0) && !index_of(F_RENAME,0,0) && err_lines(&r)<=8);
 CHECK(!strcmp(err_line(&r,0,line,sizeof line),"ufs3: op0 presence /mnt/usb/sub/ub820_p0.cfg raw=3 stat=1"));
 SH->fail_fn = 0; SH->fail_code = 0;
}
/* P7: every terminal failure has its line, an expected answer has none */
static void p7_terminal_lines(void) {
 struct result r;
 char line[512];
 const char *T = "/mnt/usb/sub/ub820_menu.cfg", *menu = "[external_subtitles]\nposition=-8\n";
 /* Only the displaced target is removed. An inherited backup is preserved. */
 world(0, 0); src("w", "payload\n"); put_file("sub/ub820_menu.cfg.old", "o\n", 2);
 r=run(FD_GOOD,0,'v',"write",JOB "w",T,(char *)0);
 int rb, stale=index_of(F_UNLINK,"ub820_menu.cfg.old",0);
 CHECK(r.exit_code==0 && stale>index_of(F_RENAME,".new",0) && mnt_is("sub/ub820_menu.cfg.0.new","o\n"));
 CHECK(!index_of(F_UNLINK,0,1) && !r.err[0]);
 /* W1b: libufs reads back other bytes: the save fails with one line
  * and the unverified .new file stays */
 world(0, 0); src("w", "payload\n"); r = run(FD_GOOD, 0, 'v', "write", JOB "w", T, (char *)0);
 rb = index_of(F_OPEN, ".new", 1);
 for (int k = rb; k < SH->n; k++) if (SH->log[k].fn == F_READ) { rb = k + 1; break; }
 world(0, 0); src("w", "payload\n"); SH->corrupt_read_at = rb;
 r = run(FD_GOOD, 0, 'v', "write", JOB "w", T, (char *)0);
 CHECK(r.exit_code == UB_UFS_FAILED && mnt_is("sub/ub820_menu.cfg", menu) && err_lines(&r) == 1 &&
       !strcmp(err_line(&r, 0, line, sizeof line), "ufs3: op0 write READ_BACK differs /mnt/usb/sub/ub820_menu.cfg.new"));
 if (err_lines(&r) != 1) printf("  P7 W1b: stderr %s", r.err);
 /* mkdir: MkDir fails and both views agree there is no folder: MkDir's own code */
 world(0, 0); SH->fail_fn = F_MKDIR; SH->fail_code=(int)0xffffd825u;
 r = run(FD_GOOD, 0, 'v', "mkdir", "/mnt/usb/ub820", (char *)0);
 CHECK(r.exit_code == UB_UFS_FAILED && err_lines(&r) == 1 &&
       !strcmp(err_line(&r, 0, line, sizeof line), "ufs3: op0 mkdir MKDIR rc=-10203 (0xffffd825) /mnt/usb/ub820"));
 if (err_lines(&r) != 1) printf("  P7 mkdir: stderr %s", r.err);
 /* ... the raw view fails: its line, then MkDir's */
 world(0, 0); SH->fail_fn = F_MKDIR; SH->fail_code=(int)0xffffd825u; SH->vol_fail = 1;
 r = run(FD_GOOD, 0, 'v', "mkdir", "/mnt/usb/ub820", (char *)0);
 CHECK(r.exit_code == UB_UFS_FAILED && err_lines(&r) == 2 && !strcmp(err_line(&r, 0, line, sizeof line), "ufs3: op0 mkdir RAW io /mnt/usb/ub820") &&
       !strcmp(err_line(&r, 1, line, sizeof line), "ufs3: op0 mkdir MKDIR rc=-10203 (0xffffd825) /mnt/usb/ub820"));
 /* ... MkDir fails because the folder is there: DONE, no line */
 world(0, 0); mnt_dir("ub820"); sync_raw(); SH->fail_fn = F_MKDIR; SH->fail_code=(int)0xffffd825u;
 r = run(FD_GOOD, 0, 'v', "mkdir", "/mnt/usb/ub820", (char *)0);
 CHECK(r.exit_code == 0 && r.err[0] == 0);
 SH->fail_fn = 0; SH->fail_code = 0;
 /* RAM: the source of a write cannot be read; a read cannot publish its copy */
 world(0, 0); unlink(JOB "gone");
 r = run(FD_GOOD, 0, 'v', "write", JOB "gone", T, (char *)0);
 CHECK(r.exit_code == UB_UFS_FAILED && !strcmp(err_line(&r, 0, line, sizeof line), "ufs3: op0 write RAM " JOB "gone"));
 mkdir(JOB "o", 0700); { int fd = open(JOB "o/x", O_WRONLY | O_CREAT, 0600); if (fd >= 0) close(fd); }   /* a folder in the way */
 r = run(FD_GOOD, 0, 'v', "read", T, JOB "o", (char *)0);
 CHECK(r.exit_code == UB_UFS_FAILED && !strcmp(err_line(&r, 0, line, sizeof line), "ufs3: op0 read RAM " JOB "o"));
 if (sh("rm -rf " JOB "o")) {}
}
/* G3: mkdir confirms by both views: DONE only when the raw view and Stat both show a folder */
static void g3_mkdir(void) {
 struct result r;
 world(0, 0); mnt_dir("ub820"); sync_raw();                      /* there in both views: MkDir fails, confirmed */
 r = run(FD_GOOD, 0, 'v', "mkdir", "/mnt/usb/ub820", (char *)0);
 CHECK(r.exit_code == 0 && index_of(F_STAT, "ub820", 0) && !has_call(&r, UB_UFS_C_RAW));
 world(0, 0); mnt_file("ub820", "f\n", 2); fs_ov_add(&SH->ov, FS_DIR, "ub820", 0); sync_raw();   /* raw folder, Stat file */
 r = run(FD_GOOD, 0, 'v', "mkdir", "/mnt/usb/ub820", (char *)0);
 CHECK(r.exit_code == UB_UFS_FAILED && end_of(&r, 0, 0) == UB_UFS_FAILED && !has_call(&r, UB_UFS_C_RAW) && strstr(r.err, "presence"));
 world(0, 0); mnt_dir("ub820"); fs_ov_add(&SH->ov, FS_HIDE, "ub820", 0); sync_raw();   /* raw absent, Stat folder */
 r = run(FD_GOOD, 0, 'v', "mkdir", "/mnt/usb/ub820", (char *)0);
 CHECK(r.exit_code == UB_UFS_FAILED && strstr(r.err, "presence"));
 world(0, 0); SH->fail_fn = F_MKDIR; SH->fail_code=(int)0xffffd825u;                              /* both absent */
 r = run(FD_GOOD, 0, 'v', "mkdir", "/mnt/usb/ub820", (char *)0);
 CHECK(r.exit_code == UB_UFS_FAILED && !mnt_has("ub820"));
 world(0, 0); SH->fail_fn = F_MKDIR; SH->fail_code=(int)0xffffd825u; SH->vol_fail = 1;           /* the raw view fails: 14, no check owed */
 r = run(FD_GOOD, 0, 'v', "mkdir", "/mnt/usb/ub820", (char *)0);
 CHECK(r.exit_code == UB_UFS_FAILED && callfail_rec(&r, UB_UFS_C_RAW) > 0 && !index_of(F_STAT, 0, 0));
 world(0, 0); SH->fail_fn = F_MKDIR; SH->fail_code=(int)0xffffd825u; mnt_dir("ub820"); sync_raw();
 { r = run(FD_GOOD, 0, 'v', "mkdir", "/mnt/usb/ub820", (char *)0); }
 {
  int st = index_of(F_STAT, "ub820", 0);                          /* Stat fails: its post-check, 14 (13 if lost) */
  world(0, 0); SH->fail_fn = F_MKDIR; SH->fail_code=(int)0xffffd825u; mnt_dir("ub820"); sync_raw(); SH->fail_at = st;
  r = run(FD_GOOD, 0, 'v', "mkdir", "/mnt/usb/ub820", (char *)0);
  CHECK(r.exit_code == UB_UFS_FAILED && callfail_rec(&r, UB_UFS_C_STAT) > 0 && SH->log[SH->n - 1].fn == F_MEDIA);
  world(0, 0); SH->fail_fn = F_MKDIR; SH->fail_code=(int)0xffffd825u; mnt_dir("ub820"); sync_raw(); SH->fail_at = st; SH->replug_after = st;
  r = run(FD_GOOD, 0, 'v', "mkdir", "/mnt/usb/ub820", (char *)0);
  CHECK(r.exit_code == UB_UFS_CONTINUITY);
 }
 SH->fail_fn = 0;
}
/* G4: mode r: a load with only .old is 14 (unknown, never absent), and mode r never opens a raw view */
static void g4_mode_r(void) {
 struct result r;
 world(0, 0); put_file("sub/only.cfg.old", "o\n", 2);
 SH->vol_fail = 99;
 r = run(FD_GOOD, 0, 'r', "load", "/mnt/usb/sub/only.cfg", JOB "o", (char *)0);
 CHECK(r.exit_code == UB_UFS_FAILED && end_of(&r, 0, 0) == UB_UFS_FAILED && !has_call(&r, UB_UFS_C_RAW));
 r = run(FD_GOOD, 0, 'r', "read", "/mnt/usb/sub/none.cfg", JOB "o", "load", "/mnt/usb/sub/only.cfg", JOB "p", (char *)0);
 CHECK(!has_call(&r, UB_UFS_C_RAW) && SH->vol_opens == 0);
 SH->vol_fail = 0;
}
/* R1: a 4 KiB block comes back whole, or exactly up to the disk's end; nothing else, no second read */
extern long long ufs3_raw_short_at;
extern int ufs3_raw_eintr;
extern unsigned ufs3_raw_preads;
/* XE4: raw reads in 64 KiB windows, never larger than the buffer (ASan watches the static window); the
 * end-of-disk rule per window; a contiguous 1 MiB file at an aligned start costs 16 data reads. */
static void xe4_windows(void) {
 struct ufs3_raw raw;
 static uint8_t buf[256 * 512];
 unsigned n = 4096u + 13u, before;
 int fd;
 world(0, 0);
 fd = open(ROOT "/dev/sdb", O_WRONLY | O_CREAT | O_TRUNC, 0600);
 for (unsigned i = 0; i < n; i++) { uint8_t sec[512]; memset(sec, (int)(i * 7 + 1), sizeof sec); if (write(fd, sec, 512) != 512) perror("sdb"); }
 close(fd);
 CHECK(ufs3_raw_open(ROOT, 1, n, &raw) == 0);
 before = ufs3_raw_preads;
 CHECK(raw.dev.read(raw.dev.ctx, 1024, 128, buf) == 0 && ufs3_raw_preads == before + 1 && buf[0] == (uint8_t)(1024 * 7 + 1) &&
       buf[127 * 512 + 511] == (uint8_t)(1151 * 7 + 1));                          /* 128 aligned: one read */
 before = ufs3_raw_preads;
 CHECK(raw.dev.read(raw.dev.ctx, 1025, 128, buf) == 0 && ufs3_raw_preads == before + 2 && buf[0] == (uint8_t)(1025 * 7 + 1) &&
       buf[127 * 512] == (uint8_t)(1152 * 7 + 1));                                /* lba = 1 (mod 8): two */
 before = ufs3_raw_preads;
 CHECK(raw.dev.read(raw.dev.ctx, 1031, 129, buf) == 0 && ufs3_raw_preads == before + 2 && buf[128 * 512] == (uint8_t)(1159 * 7 + 1));   /* 64 KiB + 4 KiB */
 before = ufs3_raw_preads;
 CHECK(raw.dev.read(raw.dev.ctx, 1, 255, buf) == 0 && ufs3_raw_preads == before + 2 && buf[254 * 512] == (uint8_t)(255 * 7 + 1));     /* 2 x 64 KiB */
 before = ufs3_raw_preads;                                                         /* to the disk's end: a short last window */
 CHECK(raw.dev.read(raw.dev.ctx, n - 100, 100, buf) == 0 && ufs3_raw_preads == before + 1 && buf[99 * 512] == (uint8_t)((n - 1) * 7 + 1));
 ufs3_raw_short_at = 1024ll * 512 + 65536;                                         /* a short window in the middle */
 CHECK(raw.dev.read(raw.dev.ctx, 1025, 128, buf) == -1);
 ufs3_raw_short_at = -1;
 ufs3_raw_close(&raw);
 /* a contiguous 1 MiB file, its first cluster on a 4 KiB boundary: 16 reads of 64 KiB */
 {
  struct img m;
  struct fat f;
  struct ub_vol v;
  struct ub_ufs_media p;
  struct ub_vol_entry e;
  static uint8_t data[1u << 20], got_buf[1u << 20];
  uint32_t got = 0;
  for (unsigned i = 0; i < sizeof data; i++) data[i] = (uint8_t)(i * 13 + (i >> 11));
  img_init(&m, VOL_SECTORS + 4096); img_mbr(&m, 0, 0x0C, 2048, VOL_SECTORS); fat_mkfs(&f, &m, 2048, VOL_SECTORS, 1, "HELPER     ");
  while (fat_clba(&f, f.next) & 7u) f.next++;
  fat_file(&f, f.root, "BIG     BIN", 0, data, sizeof data, 0);
  if (img_save(&m, ROOT "/dev/sdc")) perror("sdc");
  CHECK(ufs3_raw_open(ROOT, 2, VOL_SECTORS + 4096, &raw) == 0);
  memset(&p, 0, sizeof p); p.version = 3; p.flags = UB_UFS_ID_VOLUME; p.fs = UB_UFS_FS_FAT32; p.vol_lba = 2048;
  { uint32_t h = 2166136261u; const uint8_t *bs = img_get(&m, 2048); for (unsigned i = 0; i < 512; i++) h = (h ^ bs[i]) * 16777619u; p.vbr_digest = h ? h : 1; }
  {
   static struct ub_vol_scratch s;
   CHECK(ub_vol_open_pinned(&v, &raw.dev, &p, &s) == 0 && ub_vol_lookup_path(&v, "big.bin", &e) == 0);
   ufs3_raw_count_from = (long long)fat_clba(&f, e.first) * 512; ufs3_raw_preads_from = 0;
   CHECK(v.fs->read(&v, &e, got_buf, sizeof got_buf, &got) == 0 && got == sizeof data && !memcmp(got_buf, data, sizeof data));
   CHECK(ufs3_raw_preads_from == 16);
   ufs3_raw_count_from = -1;
  }
  ufs3_raw_close(&raw);
  img_free(&m);
 }
}
static void r1_raw_reads(void) {
 struct ufs3_raw raw;
 uint8_t buf[512];
 unsigned n = 8u * 5u + 3u, before;
 int fd;
 world(0, 0);
 fd = open(ROOT "/dev/sdb", O_WRONLY | O_CREAT | O_TRUNC, 0600);
 for (unsigned i = 0; i < n; i++) { uint8_t sec[512]; memset(sec, (int)(i + 1), sizeof sec); if (write(fd, sec, 512) != 512) perror("sdb"); }
 close(fd);
 CHECK(ufs3_raw_open(ROOT, 1, n, &raw) == 0);
 before = ufs3_raw_preads;
 CHECK(raw.dev.read(raw.dev.ctx, n - 1, 1, buf) == 0 && buf[0] == n && buf[511] == n && ufs3_raw_preads == before + 1);   /* the last sector */
 before = ufs3_raw_preads; ufs3_raw_short_at = 8 * 512;            /* a short read in the middle: the block's first sector */
 CHECK(raw.dev.read(raw.dev.ctx, 8, 1, buf) == -1 && ufs3_raw_preads == before + 1);
 before = ufs3_raw_preads; ufs3_raw_short_at = 16 * 512;           /* and a later sector of that block */
 CHECK(raw.dev.read(raw.dev.ctx, 21, 1, buf) == -1 && ufs3_raw_preads == before + 1);
 before = ufs3_raw_preads; ufs3_raw_eintr = 1;                     /* EINTR is retried */
 CHECK(raw.dev.read(raw.dev.ctx, 21, 1, buf) == 0 && buf[0] == 22 && ufs3_raw_preads == before + 2);
 CHECK(raw.dev.read(raw.dev.ctx, n, 1, buf) == -1);               /* past the end: refused before any read */
 ufs3_raw_short_at = -1;
 ufs3_raw_close(&raw);
}
/* ---- the list op, the streamed read, user files (U-L*, U-R*, U-G2) ---------------------------------- */
extern unsigned int ufs3_ram_write_cap;
extern int ufs3_ram_eintr;
#define FONTS "/mnt/usb/sub/fonts"
static uint8_t lbuf[UB_UFS_LIST_BYTES_MAX + 1];
/* the listing the op left at JOB<name>: its byte count (ub_ufs_list_get accepted it), -1 none, -2 refused */
static int listing(const char *name, struct ub_ufs_list_hdr *h) {
 char p[200]; int fd; ssize_t n;
 snprintf(p, sizeof p, JOB "%s", name);
 fd = open(p, O_RDONLY); if (fd < 0) return -1;
 n = read(fd, lbuf, sizeof lbuf); close(fd);
 if (n < 0 || ub_ufs_list_get(lbuf, (uint32_t)n, h)) return -2;
 return (int)n;
}
static int lentry(const struct ub_ufs_list_hdr *h, const char *name, struct ub_ufs_list_entry *e) {
 for (unsigned i = 0; i < h->count; i++) { ub_ufs_list_entry(lbuf, i, e); if (e->name_len == strlen(name) && !memcmp(e->name, name, e->name_len)) return 1; }
 return 0;
}
static int job_has(const char *name) { char p[200]; snprintf(p, sizeof p, JOB "%s", name); return !access(p, F_OK); }
static void font_file(const char *leaf, unsigned long long n, int sparse) {
 char p[400]; int fd;
 snprintf(p, sizeof p, "%s/sub/fonts/%s", MNT, leaf);
 fd = open(p, O_WRONLY | O_CREAT | O_TRUNC, 0644);
 if (fd < 0) { perror(p); return; }
 if (sparse) { if (ftruncate(fd, (off_t)n)) perror("ftruncate"); }
 else { static uint8_t blk[65536]; unsigned long long done = 0; for (size_t i = 0; i < sizeof blk; i++) blk[i] = (uint8_t)(i * 7 + 3);
  while (done < n) { size_t k = n - done < sizeof blk ? (size_t)(n - done) : sizeof blk; if (write(fd, blk, k) != (ssize_t)k) { perror("font"); break; } done += k; } }
 close(fd);
}
static void fonts_world(void) { world(0, 0); SH->dir_ok = 1; sh("mkdir -p " MNT "/sub/fonts"); sync_raw(); }
/* the stick file's bytes equal the job output's */
static int same_bytes(const char *stick_rel, const char *job) {
 char a[400], b[200]; FILE *x, *y; int ca, cb, same = 1;
 snprintf(a, sizeof a, "%s/%s", MNT, stick_rel);
 snprintf(b, sizeof b, JOB "%s", job);
 x = fopen(a, "rb"); y = fopen(b, "rb");
 if (!x || !y) same = 0;
 while (same) { ca = getc(x); cb = getc(y); if (ca != cb) same = 0; if (ca == EOF) break; }
 if (x) fclose(x);
 if (y) fclose(y);
 return same;
}
static int log_index(int fn, int nth) { for (int i = 0; i < SH->n && i < 512; i++) if (SH->log[i].fn == fn && !nth--) return i + 1; return 0; }
static int log_last(int fn) { int k = 0; for (int i = 0; i < SH->n && i < 512; i++) if (SH->log[i].fn == fn) k = i + 1; return k; }
static void uf1_list(void) {
 struct result r;
 struct ub_ufs_list_hdr h;
 struct ub_ufs_list_entry e;
 char n255[256];
 /* U-L1: names and kinds; the bytes ReadDir gave, no grammar applied; u64 sizes */
 fonts_world();
 font_file("plain.ttf", 100, 0);
 font_file("Open Sans, Bold.otf", 50, 0);
 font_file("Za\xc5\xbc\xc3\xb3\xc5\x82\xc4\x87 g\xc4\x99\xc5\x9bl\xc4\x85.ttf", 30, 0);
 font_file("Za\x1a\x1a.ttf", 10, 0);                                     /* CP932's substitute bytes */
 font_file("\x8e\xa0.TTF", 5, 0);                                         /* an 8.3-only OEM name */
 memset(n255, 'n', 255); n255[255] = 0; font_file(n255, 7, 0);           /* too long to Stat: kind 3 */
 font_file("dir_as_file.ttf", 9, 0); snprintf(SH->stat_dir, sizeof SH->stat_dir, "/dir_as_file.ttf");
 font_file("big.ttf", 5ull << 30, 1);                               /* 5 GiB, sparse */
 sh("mkdir -p " MNT "/sub/fonts/folder");
 SH->rd_bogus_at = 2; SH->rd_bogus = 1;                                   /* an empty name returned on success */
 r = run(FD_GOOD, 0, 'r', "list", FONTS, JOB "l", (char *)0);
 CHECK(r.exit_code == 0 && end_of(&r, 0, 0) == UB_UFS_DONE && !r.gap && listing("l", &h) > 0);
 CHECK(h.count == 9 && h.seen == 10 && h.unusable == 1 && !h.truncated && !h.skipped && !job_has("l.ufs"));
 CHECK(lentry(&h, "plain.ttf", &e) && e.kind == UB_UFS_LK_FILE && e.size == 100);
 CHECK(lentry(&h, "Open Sans, Bold.otf", &e) && e.kind == UB_UFS_LK_FILE && e.size == 50);
 CHECK(lentry(&h, "Za\xc5\xbc\xc3\xb3\xc5\x82\xc4\x87 g\xc4\x99\xc5\x9bl\xc4\x85.ttf", &e) && e.kind == UB_UFS_LK_FILE && e.size == 30);
 CHECK(lentry(&h, "Za\x1a\x1a.ttf", &e) && e.kind == UB_UFS_LK_FILE && e.size == 10);
 CHECK(lentry(&h, "\x8e\xa0.TTF", &e) && e.kind == UB_UFS_LK_FILE && e.size == 5);
 CHECK(lentry(&h, n255, &e) && e.kind == UB_UFS_LK_OTHER && e.size == 0);
 CHECK(lentry(&h, "dir_as_file.ttf", &e) && e.kind == UB_UFS_LK_OTHER && e.size == 0);
 CHECK(lentry(&h, "big.ttf", &e) && e.kind == UB_UFS_LK_FILE && e.size == (uint64_t)5 << 30);
 CHECK(lentry(&h, "folder", &e) && e.kind == UB_UFS_LK_DIR && e.size == 0);
 /* U-L7: no Stat while the handle is open (every Stat after CloseDir), exactly one OpenDir and CloseDir */
 {
  int cd = log_index(F_CLOSEDIR, 0), first_stat = log_index(F_STAT, 0);
  CHECK(cd > 0 && first_stat > cd && SH->opendir_calls == 1 && !log_index(F_CLOSEDIR, 1));
 }
 /* the same in mode v (the full tie first) */
 SH->rd_bogus_at = 0; SH->rd_calls = 0;
 r = run(FD_GOOD, 0, 'v', "list", FONTS, JOB "lv", (char *)0);
 CHECK(r.exit_code == 0 && listing("lv", &h) > 0 && h.count == 9 && h.seen == 9 && !h.unusable);
 /* a length that differs from the name: unusable, the good entries kept */
 SH->rd_calls = 0; SH->rd_bogus_at = 3; SH->rd_bogus = 2;
 r = run(FD_GOOD, 0, 'r', "list", FONTS, JOB "lb", (char *)0);
 CHECK(r.exit_code == 0 && listing("lb", &h) > 0 && h.count == 9 && h.seen == 10 && h.unusable == 1);
 /* U-L2: no folder: a complete, empty listing (OpenDir, then Stat says no such name) */
 world(0, 0); SH->dir_ok = 1;
 r = run(FD_GOOD, 0, 'r', "list", FONTS, JOB "l", (char *)0);
 CHECK(r.exit_code == 0 && end_of(&r, 0, 0) == UB_UFS_DONE && listing("l", &h) == (int)UB_UFS_LIST_HDR && h.count == 0 && h.seen == 0);
 CHECK(log_index(F_OPENDIR, 0) && log_index(F_STAT, 0) > log_index(F_OPENDIR, 0) && callfail_rec(&r, UB_UFS_C_OPENDIR) < 0);
 /* U-L3: sub/fonts is a file: OpenDir fails, Stat finds it: 14 with OpenDir's code and the reason */
 world(0, 0); SH->dir_ok = 1; put_file("sub/fonts", "x", 1);
 r = run(FD_GOOD, 0, 'r', "list", FONTS, JOB "l", (char *)0);
 CHECK(r.exit_code == UB_UFS_FAILED && end_of(&r, 0, 0) == UB_UFS_FAILED && callfail_rec(&r, UB_UFS_C_OPENDIR) > 0 && listing("l", &h) == -1);
 CHECK(strstr(r.err, "OPENDIR rc=") && strstr(r.err, "is a file " FONTS));
 /* U-L4: 200 entries: 128 listed, seen 200, truncated; only the listed ones are statted */
 fonts_world();
 for (int i = 0; i < 200; i++) { char nm[32]; snprintf(nm, sizeof nm, "f%03d.ttf", i); font_file(nm, 1, 0); }
 r = run(FD_GOOD, 0, 'r', "list", FONTS, JOB "l", (char *)0);
 CHECK(r.exit_code == 0 && listing("l", &h) > 0 && h.count == UB_UFS_LIST_MAX && h.seen == 200 && h.truncated == 1);
 { int stats = 0; for (int i = 0; i < SH->n && i < 512; i++) stats += SH->log[i].fn == F_STAT; CHECK(SH->n > 512 || stats == (int)UB_UFS_LIST_MAX); }
 /* U-L5: ReadDir fails at its 3rd call: CloseDir before the failure record, no Stat, nothing listed */
 fonts_world(); font_file("a.ttf", 1, 0); font_file("b.ttf", 1, 0); font_file("c.ttf", 1, 0);
 SH->rd_fail_at = 3; SH->pipe_at_closedir = -1;
 r = run(FD_GOOD, 0, 'r', "list", FONTS, JOB "l", (char *)0);
 {
  int k = callfail_rec(&r, UB_UFS_C_READDIR);
  CHECK(r.exit_code == UB_UFS_FAILED && k > 0 && SH->pipe_at_closedir >= 0 && SH->pipe_at_closedir / 16 <= k);
  CHECK(!log_index(F_STAT, 0) && listing("l", &h) == -1 && !job_has("l.ufs") && callfail_rec(&r, UB_UFS_C_CLOSEDIR) < 0);
 }
 /* the close fails too: both records, the handle not leaked */
 fonts_world(); font_file("a.ttf", 1, 0);
 r = run(FD_GOOD, 0, 'r', "list", FONTS, JOB "l", (char *)0);
 { int cd = log_index(F_CLOSEDIR, 0);
   (void)cd; fonts_world(); font_file("a.ttf", 1, 0); SH->rd_fail_at = 2; SH->fail_fn = F_CLOSEDIR; }
 r = run(FD_GOOD, 0, 'r', "list", FONTS, JOB "l", (char *)0);
 CHECK(r.exit_code == UB_UFS_FAILED && callfail_rec(&r, UB_UFS_C_READDIR) > 0 && callfail_rec(&r, UB_UFS_C_CLOSEDIR) > callfail_rec(&r, UB_UFS_C_READDIR));
 /* U-L6: two skip results: skipped 2, every entry listed; 17 in a listing: 14 */
 fonts_world(); font_file("a.ttf", 1, 0); font_file("b.ttf", 2, 0);
 SH->rd_skip[0] = 2; SH->rd_skip[1] = 4;
 r = run(FD_GOOD, 0, 'r', "list", FONTS, JOB "l", (char *)0);
 CHECK(r.exit_code == 0 && listing("l", &h) > 0 && h.skipped == 2 && h.count == 2 && h.seen == 2);
 fonts_world(); font_file("a.ttf", 1, 0); SH->rd_skip_all = 1;
 r = run(FD_GOOD, 0, 'r', "list", FONTS, JOB "l", (char *)0);
 CHECK(r.exit_code == UB_UFS_FAILED && callfail_rec(&r, UB_UFS_C_READDIR) > 0 && SH->rd_calls == (int)UB_UFS_LIST_SKIPS + 1 && listing("l", &h) == -1);
 /* U-L8: the stick changes right after CloseDir: the check after the handle fails (13), no Stat, no
  * listing; right after the last Stat: the Stats' post-check fails (13), no listing */
 fonts_world(); font_file("a.ttf", 1, 0); font_file("b.ttf", 1, 0);
 r = run(FD_GOOD, 0, 'r', "list", FONTS, JOB "l", (char *)0);
 { int cd = log_index(F_CLOSEDIR, 0), ls = log_last(F_STAT);
  fonts_world(); font_file("a.ttf", 1, 0); font_file("b.ttf", 1, 0); SH->replug_after = cd;
  r = run(FD_GOOD, 0, 'r', "list", FONTS, JOB "l", (char *)0);
  CHECK(r.exit_code == UB_UFS_CONTINUITY && mm_of(&r) == UB_UFS_MM_KERNEL && listing("l", &h) == -1 && !job_has("l.ufs"));
  { int i; for (i = 0; i < r.nrec && r.rec[i].phase != UB_UFS_P_CHECK_FAIL; i++) {} CHECK(i < r.nrec && r.rec[i].call == UB_UFS_C_CLOSEDIR); }
  CHECK(!log_index(F_STAT, 0));
  fonts_world(); font_file("a.ttf", 1, 0); font_file("b.ttf", 1, 0); SH->replug_after = ls;
  r = run(FD_GOOD, 0, 'r', "list", FONTS, JOB "l", (char *)0);
  CHECK(r.exit_code == UB_UFS_CONTINUITY && listing("l", &h) == -1 && !job_has("l.ufs"));
  { int i; for (i = 0; i < r.nrec && r.rec[i].phase != UB_UFS_P_CHECK_FAIL; i++) {} CHECK(i < r.nrec && r.rec[i].call == UB_UFS_C_STAT); }
 }
 /* U-L9: a Stat failing with another code: 14, CALL_FAIL(STAT), no listing */
 fonts_world(); font_file("a.ttf", 1, 0);
 r = run(FD_GOOD, 0, 'r', "list", FONTS, JOB "l", (char *)0);
 { int st = log_index(F_STAT, 0);
  fonts_world(); font_file("a.ttf", 1, 0); SH->fail_at = st; SH->fail_code = (int)0xffffd75fu;
  r = run(FD_GOOD, 0, 'r', "list", FONTS, JOB "l", (char *)0);
  CHECK(r.exit_code == UB_UFS_FAILED && callfail_rec(&r, UB_UFS_C_STAT) > 0 && listing("l", &h) == -1 && strstr(r.err, "STAT rc=-10401")); }
 /* a RAM failure writing the listing: 14, the RAM line, no CALL_FAIL */
 fonts_world(); font_file("a.ttf", 1, 0); sh("mkdir -p " JOB "l.ufs");
 r = run(FD_GOOD, 0, 'r', "list", FONTS, JOB "l", (char *)0);
 CHECK(r.exit_code == UB_UFS_FAILED && !count_phase(&r, 0, UB_UFS_P_CALL_FAIL) && strstr(r.err, "RAM " JOB "l"));
 sh("rmdir " JOB "l.ufs");
}
static void uf1_read(void) {
 struct result r;
 const char *pl = "Za\xc5\xbc\xc3\xb3\xc5\x82\xc4\x87 big.ttf";
 char path[300];
 snprintf(path, sizeof path, FONTS "/%s", pl);
 /* U-R1: a user file of 5 MiB, streamed in chunks of at most 64 KiB; the listed bytes passed unchanged (U-R5) */
 fonts_world(); font_file(pl, 5u << 20, 0);
 r = run(FD_GOOD, 0, 'r', "read", path, JOB "f", (char *)0);
 { char rel[300]; snprintf(rel, sizeof rel, "sub/fonts/%s", pl);
   CHECK(r.exit_code == 0 && same_bytes(rel, "f") && !job_has("f.ufs") && SH->max_read_req > 0 && SH->max_read_req <= UB_UFS_READ_CHUNK); }
 { int oi = log_index(F_OPEN, 0); CHECK(oi > 0 && !strcmp(SH->log[oi - 1].a, path)); }
 /* U-R2: a user file over UB_UFS_USER_FILE_MAX: 9, neither the output nor its temporary */
 fonts_world(); font_file("huge.ttf", UB_UFS_USER_FILE_MAX + 1u, 1);
 r = run(FD_GOOD, 0, 'r', "read", FONTS "/huge.ttf", JOB "f", (char *)0);
 CHECK(r.exit_code == UB_UFS_TOO_LARGE && end_of(&r, 0, 0) == UB_UFS_TOO_LARGE && !job_has("f") && !job_has("f.ufs"));
 /* the run's budget: two user files of 20 MiB in one run: the second over UB_UFS_USER_RUN_MAX */
 fonts_world(); font_file("a.ttf", 20u << 20, 1); font_file("b.ttf", 20u << 20, 1);
 r = run(FD_GOOD, 0, 'r', "read", FONTS "/a.ttf", JOB "a", "read", FONTS "/b.ttf", JOB "b", (char *)0);
 CHECK(end_of(&r, 0, 0) == UB_UFS_DONE && end_of(&r, 1, 0) == UB_UFS_TOO_LARGE && job_has("a") && !job_has("b") && !job_has("b.ufs"));
 sh("rm -f " JOB "a");
 /* U-R3: every other read keeps 1 MiB: a strict path of 1 MiB + 1 is 9; the same size as a user file is read */
 fonts_world();
 { int fd = open(MNT "/sub/ub820_big.cfg", O_WRONLY | O_CREAT | O_TRUNC, 0644); if (fd < 0 || ftruncate(fd, UB_UFS_FILE_MAX + 1)) perror("big"); close(fd); sync_raw(); }
 font_file("onemb.ttf", UB_UFS_FILE_MAX + 1u, 1);
 r = run(FD_GOOD, 0, 'r', "read", "/mnt/usb/sub/ub820_big.cfg", JOB "c", (char *)0);
 CHECK(r.exit_code == UB_UFS_TOO_LARGE && !job_has("c") && !job_has("c.ufs"));
 r = run(FD_GOOD, 0, 'v', "load", "/mnt/usb/sub/ub820_big.cfg", JOB "c", (char *)0);
 CHECK(r.exit_code == UB_UFS_TOO_LARGE && !job_has("c"));
 r = run(FD_GOOD, 0, 'r', "read", FONTS "/onemb.ttf", JOB "c", (char *)0);
 CHECK(r.exit_code == 0 && job_has("c"));
 sh("rm -f " JOB "c");
 /* U-R4: a read error at the 4th chunk: the handle closed before the record, the temporary removed */
 fonts_world(); font_file("e.ttf", 5u * 4096u, 0);
 r = run(FD_GOOD, 0, 'r', "read", FONTS "/e.ttf", JOB "e", (char *)0);
 { int rd = log_index(F_READ, 3);
  fonts_world(); font_file("e.ttf", 5u * 4096u, 0); SH->fail_at = rd; SH->pipe_at_close = -1;
  r = run(FD_GOOD, 0, 'r', "read", FONTS "/e.ttf", JOB "e", (char *)0);
  { int k = callfail_rec(&r, UB_UFS_C_READ);
   CHECK(r.exit_code == UB_UFS_FAILED && k > 0 && SH->pipe_at_close >= 0 && SH->pipe_at_close / 16 <= k && !job_has("e") && !job_has("e.ufs")); } }
 /* U-R7: load from .old in mode v: the .old bytes, streamed and published the same way */
 fonts_world(); put_file("sub/ub820_x.cfg.new", "pending",7); put_file("sub/ub820_x.cfg.old", "older\n", 6);
 r = run(FD_GOOD, 0, 'v', "load", "/mnt/usb/sub/ub820_x.cfg", JOB "x", (char *)0);
 { char b[16] = {0}; int fd = open(JOB "x", O_RDONLY); if (fd >= 0) { if (read(fd, b, sizeof b - 1) < 0) b[0] = 0; close(fd); }
  CHECK(r.exit_code == 0 && count_phase(&r, 0, UB_UFS_P_FROM_OLD) == 1 && !strcmp(b, "older\n") && !job_has("x.ufs")); }
 sh("rm -f " JOB "x");
 /* U-R8: RAM failing alone: 14, the RAM line, no CALL_FAIL; RAM and the close failing together: the
  * provider's record, then the RAM line */
 fonts_world(); font_file("g.ttf", 3000, 0); sh("mkdir -p " JOB "g.ufs");
 r = run(FD_GOOD, 0, 'r', "read", FONTS "/g.ttf", JOB "g", (char *)0);
 CHECK(r.exit_code == UB_UFS_FAILED && !count_phase(&r, 0, UB_UFS_P_CALL_FAIL) && strstr(r.err, "RAM " JOB "g") && !job_has("g"));
 { int cl = log_index(F_CLOSE, 0);
  fonts_world(); font_file("g.ttf", 3000, 0); sh("mkdir -p " JOB "g.ufs"); SH->fail_at = cl;
  r = run(FD_GOOD, 0, 'r', "read", FONTS "/g.ttf", JOB "g", (char *)0);
  CHECK(r.exit_code == UB_UFS_FAILED && callfail_rec(&r, UB_UFS_C_CLOSE_SRC) > 0 && callfail_rec(&r, UB_UFS_C_READ) < 0 && strstr(r.err, "CLOSE_SRC rc=") &&
        strstr(r.err, "RAM " JOB "g") && strstr(r.err, "CLOSE_SRC rc=") < strstr(r.err, "RAM " JOB "g")); }
 sh("rmdir " JOB "g.ufs");
 /* U-R9: positive short writes completed, EINTR retried: the same bytes */
 fonts_world(); font_file("s.ttf", 200000, 0);
 ufs3_ram_write_cap = 1000; ufs3_ram_eintr = 3;
 r = run(FD_GOOD, 0, 'r', "read", FONTS "/s.ttf", JOB "s", (char *)0);
 ufs3_ram_write_cap = 0; ufs3_ram_eintr = 0;
 CHECK(r.exit_code == 0 && same_bytes("sub/fonts/s.ttf", "s") && !job_has("s.ufs"));
 sh("rm -f " JOB "s " JOB "f");
}
/* U-R5, U-R6: free leaves for a read directly in a user folder only, passed unchanged; every other use refused
 * before UFS_Init (exit 2) */
static void uf1_paths(void) {
 struct result r;
 static const char *const refused[][4] = {
  {"r", "load", FONTS "/a b.ttf", JOB "o"}, {"r", "read", "/mnt/usb/sub/a b.ttf", JOB "o"},
  {"r", "read", "/mnt/usb/ub820/a b.cfg", JOB "o"}, {"r", "read", FONTS "/x y/z.ttf", JOB "o"},
  {"r", "list", "/mnt/usb/sub", JOB "o"}, {"r", "list", FONTS "/x", JOB "o"}, {"r", "list", "/mnt/usb/sub/Fonts", JOB "o"},
  {"r", "list", FONTS, JOB "o o"}, {"v", "write", JOB "o", FONTS "/a.ttf"}, {"r", "read", FONTS "/a\x1a" ".ttf", JOB "o"}};
 fonts_world();
 for (unsigned i = 0; i < sizeof refused / sizeof refused[0]; i++) {
  SH->init_calls = 0;
  r = run(FD_GOOD, 0, refused[i][0][0], refused[i][1], refused[i][2], refused[i][3], (char *)0);
  if (r.exit_code != UB_UFS_USAGE || SH->init_calls) { printf("  U-R5 refused case %u: exit %d, init %d\n", i, r.exit_code, SH->init_calls); failures++; }
 }
 SH->init_calls = 0;
 r = run(FD_GOOD, 0, 'v', "mkdir", FONTS, (char *)0);
 CHECK(r.exit_code == UB_UFS_USAGE && !SH->init_calls);
 /* U-R6: every byte inside a leaf: refused (2) or taken (read, ABSENT here) exactly by ub_ufs_leaf_ok */
 for (unsigned c = 1; c < 256; c++) {
  char p[64];
  int want;
  if (c == '/') continue;                                                /* a strict path below the folder */
  snprintf(p, sizeof p, FONTS "/a%cb.ttf", (char)c);
  want = c >= 0x20 && c != 0x7f && c != '\\';
  CHECK(ub_ufs_leaf_ok(p + sizeof FONTS, strlen(p + sizeof FONTS)) == want);
  r = run(FD_GOOD, 0, 'r', "read", p, JOB "o", (char *)0);
  if ((r.exit_code == UB_UFS_USAGE) == want || (want && r.exit_code != 0)) { printf("  U-R6 byte 0x%02x: exit %d\n", c, r.exit_code); failures++; }
 }
}
/* E1: ReadDir's entries as recorded under qemu-arm with the extracts' own libufs and libc 2.20 (1.82 and 1.85
 * gave the same bytes, FAT32 and exFAT): a mount with code-page argument 7 (devc_usb's) lists the UTF-8 name,
 * which the tool lists unchanged and the leaf rule takes; argument 1 lists CP932 with 0x1a for every
 * character CP932 lacks, which the leaf rule refuses (such a name does not open either). */
static void uf1_recorded_names(void) {
 static const struct { int arg; uint16_t len; uint8_t type; const char *name; int leaf_ok; } rec[] = {
  {7, 1, 4, ".", 0}, {7, 2, 4, "..", 0},
  {7, 23, 8, "\x5a\x61\xc5\xbc\xc3\xb3\xc5\x82\xc4\x87\x20\x67\xc4\x99\xc5\x9b\x6c\xc4\x85\x2e\x74\x74\x66", 1},
  {7, 19, 8, "Open Sans, Bold.otf", 1},
  {1, 1, 4, ".", 0}, {1, 2, 4, "..", 0},
  {1, 16, 8, "\x5a\x61\x1a\x1a\x1a\x1a\x20\x67\x1a\x1a\x6c\x1a\x2e\x74\x74\x66", 0},
  {1, 19, 8, "Open Sans, Bold.otf", 1}};
 for (int arg = 7; arg >= 1; arg -= 6) {
  struct result r;
  struct ub_ufs_list_hdr h;
  struct ub_ufs_list_entry e;
  fonts_world();
  for (unsigned i = 0; i < sizeof rec / sizeof rec[0]; i++)
   if (rec[i].arg == arg) {
    int k = SH->rd_script_n++;
    SH->rd_script[k].len = rec[i].len; SH->rd_script[k].type = rec[i].type;
    snprintf(SH->rd_script[k].name, sizeof SH->rd_script[k].name, "%s", rec[i].name);
    CHECK(strlen(rec[i].name) == rec[i].len);
   }
  r = run(FD_GOOD, 0, 'r', "list", FONTS, JOB "l", (char *)0);
  CHECK(r.exit_code == 0 && listing("l", &h) > 0 && h.count == 2 && h.seen == 2 && !h.unusable);
  for (unsigned i = 0; i < sizeof rec / sizeof rec[0]; i++) {
   char path[300];
   if (rec[i].arg != arg || rec[i].name[0] == '.') continue;
   CHECK(lentry(&h, rec[i].name, &e) && e.name_len == rec[i].len);
   CHECK(ub_ufs_leaf_ok(e.name, e.name_len) == rec[i].leaf_ok);
   snprintf(path, sizeof path, FONTS "/%s", rec[i].name);
   CHECK(ub_ufs_stick_path_ok(UB_UFS_OP_READ, path) == rec[i].leaf_ok);
  }
 }
}
/* U-G2: every presence path, with the directory calls allowed, makes no OpenDir */
static void uf1_presence_handle_free(void) {
 struct result r;
 fonts_world();
 r = run(FD_GOOD, 0, 'v', "read", "/mnt/usb/sub/none.cfg", JOB "o", (char *)0);        /* read absent */
 CHECK(r.exit_code == 0 && end_of(&r, 0, 0) == UB_UFS_ABSENT);
 r = run(FD_GOOD, 0, 'r', "read", "/mnt/usb/sub/none.cfg", JOB "o", (char *)0);
 put_file("sub/ub820_x.cfg.new", "pending",7); put_file("sub/ub820_x.cfg.old", "o\n", 2);
 r = run(FD_GOOD, 0, 'v', "load", "/mnt/usb/sub/ub820_x.cfg", JOB "o", (char *)0);      /* load from .old */
 CHECK(r.exit_code == 0 && count_phase(&r, 0, UB_UFS_P_FROM_OLD) == 1);
 src("w", "w\n");
 r = run(FD_GOOD, 0, 'v', "write", JOB "w", "/mnt/usb/sub/ub820_menu.cfg", (char *)0);  /* W3 */
 r = run(FD_GOOD, 0, 'v', "write", JOB "w", "/mnt/usb/sub/ub820_new.cfg", (char *)0);   /* W3' */
 CHECK(r.exit_code == 0);
 sh("mkdir -p " MNT "/ub820 && rmdir " MNT "/ub820"); sync_raw();
 r = run(FD_GOOD, 0, 'v', "mkdir", "/mnt/usb/ub820", (char *)0);
 CHECK(SH->opendir_calls == 0 && SH->dir_calls == 0);
 sh("rm -f " JOB "o");
}
static void presence_tests(void) {
 p1_mode_r();
 p2_matrix();
 p3_parking();
 p4_readback();
 p5_owned();
 p6_lines();
 p7_terminal_lines();
 g3_mkdir();
 g4_mode_r();
 r1_raw_reads();
}
static struct result metadata(const char *op, const char *size) {
 return run(FD_GOOD,0,'v',op,"0000000b","00000000",size,"sub/a b.ac3",JOB "meta",(char *)0);
}
static void exact_head(void) {
 static uint8_t bytes[65537];
 world(0,0);
 put_file("sub/a b.ac3",engage_bytes,65537);
 struct result r = metadata("readh","00010001");
 CHECK(!r.exit_code && end_of(&r,0,NULL) == UB_UFS_DONE && SH->vol_opens == 1);
 int fd = open(JOB "meta",O_RDONLY);
 CHECK(fd >= 0 && read(fd,bytes,sizeof bytes) == 65536 && !memcmp(bytes,engage_bytes,65536));
 if (fd >= 0) close(fd);
 unlink(JOB "meta");
 r = metadata("readh","00010000");
 CHECK(end_of(&r,0,NULL) == UB_UFS_FAILED && access(JOB "meta",F_OK));
 SH->vol_fail = 1;
 r = metadata("reads","00000000");
 CHECK(end_of(&r,0,NULL) == UB_UFS_FAILED && callfail_rec(&r,UB_UFS_C_RAW));
}
static void exact_sync(void) {
 world(0,0);
 struct result r = metadata("reads","00000000");
 CHECK(!r.exit_code && end_of(&r,0,NULL) == UB_UFS_ABSENT);
 put_file("sub/a b.ac3.sync",engage_bytes,4096);
 r = metadata("reads","00000000");
 CHECK(!r.exit_code && end_of(&r,0,NULL) == UB_UFS_DONE);
 uint8_t bytes[4097];
 int fd = open(JOB "meta",O_RDONLY);
 CHECK(fd >= 0 && read(fd,bytes,sizeof bytes) == 4096 && !memcmp(bytes,engage_bytes,4096));
 if (fd >= 0) close(fd);
 unlink(JOB "meta");
 put_file("sub/a b.ac3.sync",engage_bytes,4097);
 r = metadata("reads","00000000");
 CHECK(end_of(&r,0,NULL) == UB_UFS_TOO_LARGE && access(JOB "meta",F_OK));
}
static void exact_bracket(void) {
 world(0,0); put_file("sub/a b.ac3",engage_bytes,1);
 struct result r = metadata("readh","00000001");
 CHECK(!r.exit_code && SH->n > 1 && SH->log[SH->n-1].fn == F_MEDIA);
 int final_call = SH->n;
 unlink(JOB "meta");
 world(0,0); put_file("sub/a b.ac3",engage_bytes,1);
 SH->replug_after = final_call;
 r = metadata("readh","00000001");
 CHECK(SH->replugged && end_of(&r,0,NULL) == UB_UFS_CONTINUITY && access(JOB "meta",F_OK));
}
static void exact_argv(void) {
 world(0,0);
 CHECK(run(FD_GOOD,0,'r',"reads","0000000b","00000000","00000000","sub/a b.ac3",JOB "meta",(char *)0).exit_code == UB_UFS_USAGE);
 CHECK(run(FD_GOOD,0,'v',"readh","0000000a","00000000","00000001","sub/a b.ac3",JOB "meta",(char *)0).exit_code == UB_UFS_USAGE);
 CHECK(run(FD_GOOD,0,'v',"readh","00000004","00000000","00000001","../a",JOB "meta",(char *)0).exit_code == UB_UFS_USAGE);
 CHECK(run(FD_GOOD,0,'v',"readh","00000004","00000000","00000001","file",JOB "meta","probe",(char *)0).exit_code == UB_UFS_USAGE);
 CHECK(metadata("reads","00000001").exit_code == UB_UFS_USAGE);
 CHECK(metadata("readh","00000000").exit_code == UB_UFS_USAGE && !SH->init_calls);
}
static void failed_open(void) {
 world(0,0); SH->fail_code=(int)0xffffd7bdu;
 snprintf(SH->open_fail,sizeof SH->open_fail,"/other.cfg");
 struct result r=run(FD_GOOD,0,'v',"load","/mnt/usb/sub/other.cfg",JOB "out",(char *)0);
 CHECK(r.exit_code==UB_UFS_FAILED && !job_has("out"));
}
static void save_pair(void) {
 const char *to="/mnt/usb/sub/ub820_w.cfg";
 struct result r;
 world(0,0); src("w","saved");
 put_file("sub/ub820_w.cfg.old","orig",4);
 r=run(FD_GOOD,0,'v',"load",to,JOB "out",(char *)0);
 CHECK(end_of(&r,0,0)==UB_UFS_ABSENT && !job_has("out"));
 put_file("sub/ub820_w.cfg.new","next",4);
 r=run(FD_GOOD,0,'v',"load",to,JOB "out",(char *)0);
 CHECK(count_phase(&r,0,UB_UFS_P_FROM_OLD)==1);
 SH->n=0; /* the call indices below belong to the save alone */
 r=run(FD_GOOD,0,'v',"write",JOB "w",to,(char *)0);
 CHECK(!r.exit_code && mnt_is("sub/ub820_w.cfg","saved") &&
       mnt_is("sub/ub820_w.cfg.0.new","next") && mnt_is("sub/ub820_w.cfg.1.new","orig"));
 int first=index_of(F_RENAME,0,0),post=index_of(F_RENAME,0,1);
 CHECK(first && post>first && !index_of(F_UNLINK,0,0));
 world(0,0); src("w","saved"); put_file("sub/ub820_w.cfg.old","orig",4); put_file("sub/ub820_w.cfg.new","next",4);
 SH->fail_at=post;
 r=run(FD_GOOD,0,'v',"write",JOB "w",to,(char *)0);
 uint32_t aux=0;
 CHECK(end_of(&r,0,&aux)==UB_UFS_DONE && aux==UB_UFS_END_CLEANUP_UNVERIFIED &&
       mnt_is("sub/ub820_w.cfg","saved") && mnt_is("sub/ub820_w.cfg.old","orig") && mnt_is("sub/ub820_w.cfg.new","next"));
}
static void spare_budget(void) {
 world(0,0); src("w","saved"); put_file("sub/ub820_w.cfg.old","orig",4); put_file("sub/ub820_w.cfg.new","next",4);
 for (int i=0;i<9;i++) {
  char p[64]; snprintf(p,sizeof p,"sub/ub820_w.cfg.%d.new",i); put_file(p,"x",1);
 }
 struct result r=run(FD_GOOD,0,'v',"write",JOB "w","/mnt/usb/sub/ub820_w.cfg",(char *)0);
 CHECK(r.exit_code==UB_UFS_FAILED && !first_rename_index() && !index_of(F_WRITE,0,0) &&
       !index_of(F_UNLINK,0,0) && mnt_is("sub/ub820_w.cfg.old","orig") && mnt_is("sub/ub820_w.cfg.new","next"));
}
static void double_busy(void) {
 const char *to="/mnt/usb/sub/ub820_menu.cfg"; struct result r;
 world(0,0); src("w","payload\n");
 r=run(FD_GOOD,0,'v',"write",JOB "w",to,(char *)0);
 int r2=index_of(F_RENAME,0,1);
 world(0,0); src("w","payload\n"); SH->fail_at=r2; SH->fail_code=(int)0xffffd75fu;
 r=run(FD_GOOD,0,'v',"write",JOB "w",to,(char *)0);
 int back=index_of(F_RENAME,0,2);
 CHECK(r2 && back>r2 && r.exit_code==UB_UFS_RESTORED);
 world(0,0); src("w","payload\n"); SH->fail_at=r2; SH->fail_at2=back; SH->fail_code=(int)0xffffd75fu;
 r=run(FD_GOOD,0,'v',"write",JOB "w",to,(char *)0);
 CHECK(r.exit_code==UB_UFS_RESTORED && !mnt_has("sub/ub820_menu.cfg") &&
       mnt_is("sub/ub820_menu.cfg.old","[external_subtitles]\nposition=-8\n") && mnt_is("sub/ub820_menu.cfg.new","payload\n"));
 int a=callfail_rec(&r,UB_UFS_C_RENAME_R2), b=callfail_rec(&r,UB_UFS_C_RENAME_BACK);
 CHECK(a>0 && b>a && r.rec[a].aux==1 && r.rec[b].aux==1);
 uint8_t cls[4],op=UB_UFS_OP_WRITE; int complete;
 if (a>0 && b>a) for (int i=0;i<2;i++) {
  int k=i?b:a;
  r.rec[k].aux=0;
  classify_run(&r,1,&op,cls,&complete);
  CHECK(!complete && cls[0]==UB_UFS_UNKNOWN);
  r.rec[k].aux=1;
 }
}
int main(void) {
 SH = mmap(0, sizeof *SH, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
 ufs3_vol_open_hook = vol_hook;
 signal(SIGPIPE, SIG_IGN);
 UB_CASE(0,exact_head);
 UB_CASE(0,exact_sync);
 UB_CASE(0,exact_bracket);
 UB_CASE(0,exact_argv);
 UB_CASE(0, identity_and_tie);
 UB_CASE(0, xu4_tie_open);
 UB_CASE(0, xu2_mount_marks);
 UB_CASE(0, xu3_refused_beside);
 UB_CASE(0, xv11_block_size);
 UB_CASE(0, xe4_windows);
 UB_CASE(0, failed_open); UB_CASE(0, save_pair); UB_CASE(0, spare_budget); UB_CASE(0, double_busy);
 UB_CASE(0, write_sequences);
 UB_CASE(0, provider_errors);
 UB_CASE(0, old_reads);
 UB_CASE(0, records_and_descriptors);
 UB_CASE(0, cleanup_stop);
 UB_CASE(0, r6_paired);
 UB_CASE(0, mkdir_op);
 UB_CASE(0, failed_ops);
 UB_CASE(0, presence_tests);
 UB_CASE(0, uf1_list);
 UB_CASE(0, uf1_read);
 UB_CASE(0, uf1_paths);
 UB_CASE(0, uf1_presence_handle_free);
 UB_CASE(0, uf1_recorded_names);
 if (ub_case_finish()) failures++;
 sh("rm -rf " ROOT);
 printf("%s %s (%d failures): %sidentity, tie, XU4 the tie's open by kind, XU2 a mount's marks, XU3 a refused volume beside the stick's, XV11 the logical block size, XE4 raw windows, write and read sequences, every call boundary (U5), provider errors, .old, records, descriptors; P1-P7, G3, G4, R1; user fonts U-L1..U-L9, U-R1..U-R9, U-G2, E1 (recorded names)\n",
        FS_EXFAT ? "store_ufs3_exfat" : "store_ufs3_test", failures ? "FAILED" : "passed", failures, FS_EXFAT ? "on exFAT (XU1): " : "");
 return failures != 0;
}
