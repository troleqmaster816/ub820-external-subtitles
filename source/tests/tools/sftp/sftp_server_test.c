/* tools/sftp/ub-sftp-ufs.c (the [sftp] session server) and tools/sftp/sftp_policy.h, against a fake libufs over a
 * host folder (ROOT/mnt/usb stands for the stick, ROOT/sys/block/sda for its sysfs identity). Each session runs in
 * a child on a socketpair; the fake records, in shared memory, what the lock policy forbids (a Helper lock held
 * during a data write; no LOCK_EX during a create or a namespace change; no lock during a folder snapshot; a folder
 * handle still open at the unlock), so the parent checks the rule from inside the calls.
 * Cases: policy, listing, gate, readonly, lockrule, identity, slots, seek, posix_rename, posix_ci, ramread, malformed,
 * term, protect (the files External Audio plays, as the test's engage states them in a PROTECTED topic), facts_wait
 * (a session's first write waits for engage's facts, bounded), facts_bus (the same through engage's real bus server, its
 * answer late; sessions gone before engage accepts them), create_modes (a create or truncate without WRITE),
 * old_handle and contended_packet (a STORE STATE that changes under an open upload), plain_open_fault, async_packet,
 * close_eof, fresh_identity and sync_result (what each failure does to the lock's two bytes), replace_pair,
 * protected_wait and resume_before_open (what is checked before a file is opened or replaced). With SH->ci the fake resolves names as DFAT does: any case, and an 8.3 short name for its long-named entry. */
#define UB_CASE_TEST "sftp_server_test"
#include <errno.h>
#include <dirent.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include "tools/sftp/sftp_policy.h"
#include "tools/sftp/sftp_wire.h"
#include "platform/store/ufs_abi.h"
#include "platform/store/usb_lock.h"
#include "platform/store/writer.h"
#include "platform/store/libufs_wrap.h"   /* the fake below is checked against the player's prototypes */
#include "platform/bus/aud_protect.h"
#include "platform/bus/bus.h"
#include "platform/bus/sys.h"
#include "platform/bus/setup.h"
#include "platform/bus/ops.h"
#include "platform/store/store_wire.h"
#include "platform/supervisor/system_wire.h"
#include <poll.h>
#include <time.h>

static int failures;
#define CHECK(c) do { if (!(c)) { failures++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#include "tests/ub_test_case.h"

#define ROOT "/tmp/ub820-run/sftpt"
#define MNT ROOT "/mnt/usb"
extern const char *ub_sftp_root;
extern int ub_sftp_test_writes;
extern int ub_sftp_test_facts_after;
struct ub_sftp_test_prot { uint32_t store_gen; uint16_t len; uint8_t topic[UB_BUS_BODY_MAX]; };
extern struct ub_sftp_test_prot *ub_sftp_test_prot;
int ub_sftp_session(int in, int out);

/* ---- the fake libufs ----------------------------------------------------------------------------- */
struct shared { int unmasked, write_locked, create_unlocked, change_unlocked, readdir_unlocked, dir_open_at_unlock, closes, dir_open;
                int seek_lie, renames, rename_fail_at;
                int files_open, owned_read_unlocked;
                int protect_on_read, bad_stat, sync, fault_write, fault_close, fault_open, close_shared, pause_shared, unlocked, opens, wrong_mark;
                int ci; };   /* names resolved case-insensitively and by 8.3 alias (DFAT's lookup) */   /* libufs files held now; a Helper file read without LOCK_SH */
static struct shared *SH;
static void host(const char *p, char *out, size_t cap) {
 char acc[600]; const char *c = p;
 snprintf(out, cap, "%s%s", ROOT, p);
 if (!SH || !SH->ci) return;
 /* each name: as given when it exists, else the folder's entry it stands for (any case, or its 8.3 alias) */
 snprintf(acc, sizeof acc, "%s", ROOT);
 while (*c == '/') c++;
 while (*c) {
  char name[300], hit[300], t[900]; const char *e = strchr(c, '/'); size_t n = e ? (size_t)(e - c) : strlen(c);
  struct stat st; DIR *d; struct dirent *de;
  snprintf(name, sizeof name, "%.*s", (int)n, c); snprintf(hit, sizeof hit, "%s", name);
  snprintf(t, sizeof t, "%s/%s", acc, name);
  if (stat(t, &st) && (d = opendir(acc))) {
   while ((de = readdir(d))) if (!strcasecmp(de->d_name, name) || (ub_un_matching_names(name, de->d_name) & UB_UN_TARGET)) { snprintf(hit, sizeof hit, "%s", de->d_name); break; }
   closedir(d);
  }
  { size_t l = strlen(acc); snprintf(acc + l, sizeof acc - l, "/%s", hit); }
  c += n; while (*c == '/') c++;
 }
 snprintf(out, cap, "%s", acc);
}
/* the lock state as another process sees it */
static int lock_free_for(int mode) {
 int fd = open(ROOT "/tmp/.ub820/store/usb_owner.lock", O_RDWR), ok;
 if (fd < 0) return 1;
 ok = !flock(fd, mode | LOCK_NB);
 close(fd);
 return ok;
}
/* a libufs call with SIGTERM deliverable: a signal could cut its semaphore wait short */
static void masked(void) { sigset_t cur; sigprocmask(SIG_BLOCK, 0, &cur); if (!sigismember(&cur, SIGTERM)) SH->unmasked++; }
int UFS_Init(void) { return 0; }
int UFS_GetMediaInfo(const char *p, void *out) { (void)p; memset(out, 0, 16); return 0; }
static unsigned char owned_fd[256];   /* the fd is a Helper file (sub/ub820_*) */
int UFS_Open(const char *path, unsigned flags, unsigned mode, unsigned *h) {
 char hp[512]; int fd, of = (flags & 3u) == 0 ? O_RDONLY : (flags & 3u) == 1 ? O_WRONLY : O_RDWR;
 if (flags & 3u) {
  SH->opens++;
  if (SH->fault_open==1) return (int)0xffffd75fu;
  if (SH->fault_open==2) return (int)0xffffd7bdu;
  if (SH->fault_open==3) ub_writer_io()->failed=1;
  if (lock_free_for(LOCK_SH)) SH->unlocked++;
  if (flags & 0x240u) {
   int fd=open(ROOT UB_UFS_LOCK_PATH,O_RDONLY);
   if (fd<0 || ub_usb_mark(fd)!=UB_USB_PENDING) SH->wrong_mark++;
   if (fd>=0) close(fd);
  }
 }
 if (flags & 0x40u) of |= O_CREAT;
 if (flags & 0x200u) of |= O_TRUNC;
 if ((flags & 0x240u) && lock_free_for(LOCK_SH)) SH->create_unlocked++;
 host(path, hp, sizeof hp);
 /* DFAT (stock 1.82 = 1.85): read access with O_TRUNC (0x2834b7b4 / 0x2834b804), or with O_CREAT on a missing name
  * (0x2834ba80 / 0x2834cd74): 0xa403, -10101 at UFS_Open */
 { struct stat st; if ((flags & 3u) == 0 && ((flags & 0x200u) || ((flags & 0x40u) && stat(hp, &st)))) return (int)0xffffd88b; }
 fd = open(hp, of, mode);
 if (fd < 0) return errno == ENOENT ? UB_UFS_ENOENT : -1;
 if (fd < 256) owned_fd[fd] = strstr(path, "/sub/ub820_") != 0;
 SH->files_open++;
 *h = (unsigned)fd; return 0;
}
int UFS_Read(unsigned h, void *b, unsigned long long n, unsigned long long *d) {
 ssize_t r;
 masked();
 if (h < 256 && owned_fd[h] && lock_free_for(LOCK_EX)) SH->owned_read_unlocked++;
 r = read((int)h, b, n); if (r < 0) return -1; *d = (unsigned long long)r; return 0;
}
int UFS_Write(unsigned h, const void *b, unsigned long long n, unsigned long long *d) {
 ssize_t r;
 masked();
 if (!lock_free_for(LOCK_SH)) SH->write_locked++;
 if (SH->fault_write==1) return (int)0xffffd7beu;
 if (SH->fault_write==2) { *d=n; ub_writer_io()->failed=1; return 0; }
 if (SH->fault_write==3) { unlink(ROOT "/sys/block/sda/size"); return -1; }
 if (SH->fault_write==4) { rename(ROOT "/sys/block/sda",ROOT "/absent"); return -1; }
 r = write((int)h, b, n); if (r < 0) return -1; *d = (unsigned long long)r; return 0;
}
int UFS_Close(unsigned h) { if (lock_free_for(LOCK_SH) && !lock_free_for(LOCK_EX)) SH->close_shared++; SH->closes++; SH->files_open--; if (h < 256) owned_fd[h] = 0; return close((int)h) || SH->fault_close ? -1 : 0; }
int UFS_Stat(const char *path, void *out) {
 char hp[512]; struct stat st; uint8_t *o = out; uint32_t mode;
 host(path, hp, sizeof hp);
 if (SH->bad_stat) return (int)0xffffd75fu;
 if (stat(hp, &st)) return UB_UFS_ENOENT;
 memset(o, 0, UB_UFS_STAT_BYTES);
 mode = S_ISDIR(st.st_mode) ? UB_UFS_S_IFDIR : UB_UFS_S_IFREG;
 for (int i = 0; i < 4; i++) o[UB_UFS_STAT_MODE_OFF + i] = (uint8_t)(mode >> (8 * i));
 for (int i = 0; i < 8; i++) o[UB_UFS_STAT_SIZE_OFF + i] = (uint8_t)((uint64_t)st.st_size >> (8 * i));
 return 0;
}
static int changed(void) { int ok = !lock_free_for(LOCK_SH); if (!ok) SH->change_unlocked++; return 0; }
int UFS_Rename(const char *a, const char *b) {
 char ha[512], hb[512];
 changed();
 if (SH->rename_fail_at && ++SH->renames == SH->rename_fail_at) return (int)0xffffd75fu;   /* the n-th rename fails */
 host(a, ha, sizeof ha); host(b, hb, sizeof hb);
 return rename(ha, hb) ? -1 : 0;
}
/* SET only, as the server calls it; past the file's end refused (what DFAT does there is not decoded: the server
 * must not depend on it); seek_lie: the library answers another position than asked */
int UFS_Seek(unsigned h, long long off, int whence, long long *pos) {
 off_t r; struct stat st;
 masked();
 if (whence != 0 || !pos || fstat((int)h, &st) || off > (long long)st.st_size) return -1;
 r = lseek((int)h, (off_t)off, SEEK_SET);
 if (r < 0) return -1;
 *pos = SH->seek_lie ? (long long)r + 1 : (long long)r;
 return 0;
}
int UFS_Unlink(const char *a) { char ha[512]; changed(); host(a, ha, sizeof ha); return unlink(ha) ? (errno == ENOENT ? UB_UFS_ENOENT : -1) : 0; }
int UFS_MkDir(const char *a, unsigned m) { char ha[512]; changed(); host(a, ha, sizeof ha); return mkdir(ha, m) ? -1 : 0; }
int UFS_RmDir(const char *a) { char ha[512]; changed(); host(a, ha, sizeof ha); return rmdir(ha) ? -1 : 0; }
int UFS_SyncMedia(const char *p) { (void)p; return SH->sync; }
static DIR *dirs[8];
int UFS_OpenDir(const char *path, unsigned *h) {
 char hp[512]; DIR *d;
 if (lock_free_for(LOCK_EX)) SH->readdir_unlocked++;
 host(path, hp, sizeof hp);
 if (!(d = opendir(hp))) return UB_UFS_ENOENT;
 for (unsigned i = 0; i < 8; i++) if (!dirs[i]) { dirs[i] = d; *h = i; SH->dir_open++; return 0; }
 closedir(d); return -1;
}
int UFS_ReadDir(unsigned h, void *rec, void **res) {
 struct dirent *e; uint8_t *r = rec; size_t n;
 if (lock_free_for(LOCK_EX)) SH->readdir_unlocked++;
 if (h >= 8 || !dirs[h]) return -1;
 if (!(e = readdir(dirs[h]))) { *res = 0; return 0; }
 n = strlen(e->d_name);
 memset(r, 0, UB_UFS_DIRENT_BYTES);
 r[UB_UFS_DIRENT_LEN_OFF] = (uint8_t)n; r[UB_UFS_DIRENT_LEN_OFF + 1] = (uint8_t)(n >> 8);
 r[UB_UFS_DIRENT_TYPE_OFF] = e->d_type == DT_DIR ? UB_UFS_DIRENT_DIR : 0;
 memcpy(r + UB_UFS_DIRENT_NAME_OFF, e->d_name, n);
 *res = rec; return 0;
}
int UFS_CloseDir(unsigned h) { if (h < 8 && dirs[h]) { closedir(dirs[h]); dirs[h] = 0; SH->dir_open--; } return 0; }
/* the server's unlock, seen by a wrapper: a folder handle still open at that moment is the rule's breach */
int ub_sftp_test_unlock_hook(void);
int ub_sftp_test_unlock_hook(void) { if (SH->dir_open) SH->dir_open_at_unlock++; return 0; }

/* A session that has just taken LOCK_SH stops here until the test answers (pause_shared) */
static int turn[2] = {-1, -1};
void ub_sftp_test_lock_hook(int mode);
void ub_sftp_test_lock_hook(int mode) {
 char c = 0;
 if (mode != LOCK_SH || !SH->pause_shared) return;
 SH->pause_shared = 0;
 if (write(turn[1], &c, 1) != 1 || read(turn[1], &c, 1) != 1) _exit(3);
}

/* ---- the world -------------------------------------------------------------------------------------- */
static void sh(const char *c) { if (system(c)) printf("note: %s failed\n", c); }
static void put_file(const char *rel, const char *text) { char p[512]; FILE *f; snprintf(p, sizeof p, MNT "/%s", rel); f = fopen(p, "w"); if (f) { fputs(text, f); fclose(f); } }
#include "tests/platform/store/fake_stick.h"
#include "platform/store/raw.h"
#include "platform/store/ident.h"
struct ub_ufs_media ub_sftp_test_pin;
void ub_sftp_test_refresh(void) {
 if (fs_sync(MNT,ROOT "/dev/sda",0)) abort();
 if (SH->protect_on_read) ub_sftp_test_prot->len=0;
}
static void size_file(unsigned v) { FILE *f = fopen(ROOT "/sys/block/sda/size", "w"); if (f) { fprintf(f, "%u\n", v); fclose(f); } }
static void world(void) {
 sh("rm -rf " ROOT " && mkdir -p " ROOT "/dev " ROOT "/sys/block/sda/queue " MNT "/sub " MNT "/ub820 " MNT "/Films " ROOT "/tmp/.ub820/store " ROOT "/tmp/.ub820_sftp");
 if (symlink("../../../0:0:0:0", ROOT "/sys/block/sda/device")) perror("symlink");
 size_file(FS_DISK_SECTORS);
 sh("echo 512 > " ROOT "/sys/block/sda/queue/logical_block_size");
 sh("touch " ROOT "/tmp/.ub820/store/usb_owner.lock");
 put_file("Films/a.srt", "1\n00:00:01,000 --> 00:00:02,000\nhi\n");
 put_file("sub/ssh_password", "secret\n");
 put_file("sub/SSH_HO~1", "alias\n");
 put_file("sub/ub820_menu.cfg", "[x]\n");
 put_file("sub/modules.cfg", "[ssh]\n");
 memset(SH, 0, sizeof *SH);
 static struct ub_raw_work work;
 int raw_ok;
 ub_sftp_test_refresh();
 CHECK(ub_raw_identity(&work,ROOT,&ub_sftp_test_pin,&raw_ok)==UB_IDENT_READABLE && raw_ok && ub_ufs_media_pinned(&ub_sftp_test_pin));
}

/* ---- a session ------------------------------------------------------------------------------------- */
static int cfd = -1; static pid_t child;
static void start(void) {
 int sv[2];
 if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv)) { perror("socketpair"); exit(2); }
 child = fork();
 if (!child) { close(sv[0]); _exit(ub_sftp_session(sv[1], sv[1])); }
 close(sv[1]); cfd = sv[0];
}
static int stop(void) { int st = 0; if (cfd >= 0) close(cfd); cfd = -1; waitpid(child, &st, 0); return WIFEXITED(st) ? WEXITSTATUS(st) : -1; }
static uint8_t pkt[UB_SW_PACKET_MAX + 8], rep[65536];
static uint32_t rep_len;
static void send_pkt(struct ub_sw_out *o) { uint32_t n; CHECK(!ub_sw_end(o, &n)); CHECK(write(cfd, pkt, n) == (ssize_t)n); }
/* the next reply: its type, the body after the type in rep */
static int recv_pkt(void) {
 uint8_t h[4]; uint32_t n, got = 0;
 if (read(cfd, h, 4) != 4) return -1;
 n = (uint32_t)h[0] << 24 | (uint32_t)h[1] << 16 | (uint32_t)h[2] << 8 | h[3];
 if (n > sizeof rep) return -1;
 while (got < n) { ssize_t r = read(cfd, rep + got, n - got); if (r <= 0) return -1; got += (uint32_t)r; }
 rep_len = n; return rep[0];
}
static uint32_t ID = 1;
static void begin(struct ub_sw_out *o, uint8_t type) { ub_sw_begin(o, pkt, sizeof pkt, type); ub_sw_put_u32(o, ++ID); }
static char last_msg[128];   /* the last STATUS's message */
static uint32_t status_of(void) {
 struct ub_sw_cur c; uint32_t code, n; const uint8_t *m; int t = recv_pkt();
 last_msg[0] = 0;
 if (t != SSH_FXP_STATUS) return 1000u + (uint32_t)t;
 ub_sw_cur_init(&c, rep + 5, rep_len - 5); code = ub_sw_u32(&c);
 if ((m = ub_sw_str(&c, &n)) && n < sizeof last_msg) { memcpy(last_msg, m, n); last_msg[n] = 0; }
 return code;
}
static void init(void) { struct ub_sw_out o; ub_sw_begin(&o, pkt, sizeof pkt, SSH_FXP_INIT); ub_sw_put_u32(&o, 3); send_pkt(&o); CHECK(recv_pkt() == SSH_FXP_VERSION); }
/* A handle is the server's opaque string: kept and sent back whole. */
typedef struct { uint32_t n; uint8_t b[256]; } handle[1];
static int take_handle(handle h) {
 struct ub_sw_cur c; const uint8_t *s;
 ub_sw_cur_init(&c, rep + 5, rep_len - 5); s = ub_sw_str(&c, &h->n);
 if (!s || !h->n || h->n > sizeof h->b || c.at != c.n) { CHECK(!"a valid handle"); h->n = 0; return -1; }
 memcpy(h->b, s, h->n); return 0;
}
static int same_handle(const handle a, const handle b) { return a->n == b->n && !memcmp(a->b, b->b, a->n); }
static int open_h(const char *path, uint32_t pf, handle h) {
 struct ub_sw_out o; int t;
 begin(&o, SSH_FXP_OPEN); ub_sw_put_str(&o, path, (uint32_t)strlen(path)); ub_sw_put_u32(&o, pf); ub_sw_put_u32(&o, 0); send_pkt(&o);
 t = recv_pkt();
 if (t == SSH_FXP_HANDLE) return take_handle(h);
 if (t == SSH_FXP_STATUS) {   /* its code; its message in last_msg */
  struct ub_sw_cur c; uint32_t code, n; const uint8_t *m;
  ub_sw_cur_init(&c, rep + 5, rep_len - 5); code = ub_sw_u32(&c);
  last_msg[0] = 0;
  if ((m = ub_sw_str(&c, &n)) && n < sizeof last_msg) { memcpy(last_msg, m, n); last_msg[n] = 0; }
  return (int)code;
 }
 return -1;
}
static uint32_t path_op(uint8_t type, const char *path) { struct ub_sw_out o; begin(&o, type); ub_sw_put_str(&o, path, (uint32_t)strlen(path)); if (type == SSH_FXP_MKDIR) ub_sw_put_u32(&o, 0); send_pkt(&o); return status_of(); }
static uint32_t rename_op(const char *a, const char *b) { struct ub_sw_out o; begin(&o, SSH_FXP_RENAME); ub_sw_put_str(&o, a, (uint32_t)strlen(a)); ub_sw_put_str(&o, b, (uint32_t)strlen(b)); send_pkt(&o); return status_of(); }
static uint32_t write_op(const handle h, uint64_t off, const char *data, uint32_t n) { struct ub_sw_out o; begin(&o, SSH_FXP_WRITE); ub_sw_put_str(&o, h->b, h->n); ub_sw_put_u64(&o, off); ub_sw_put_str(&o, data, n); send_pkt(&o); return status_of(); }
static uint32_t close_op(const handle h) { struct ub_sw_out o; begin(&o, SSH_FXP_CLOSE); ub_sw_put_str(&o, h->b, h->n); send_pkt(&o); return status_of(); }
/* the names one OPENDIR/READDIR walk lists, joined by '|' */
static void list(const char *path, char *out, size_t cap) {
 struct ub_sw_out o; handle h; out[0] = 0;
 begin(&o, SSH_FXP_OPENDIR); ub_sw_put_str(&o, path, (uint32_t)strlen(path)); send_pkt(&o);
 if (recv_pkt() != SSH_FXP_HANDLE) return;
 if (take_handle(h)) return;
 for (;;) {
  struct ub_sw_cur c; uint32_t n;
  begin(&o, SSH_FXP_READDIR); ub_sw_put_str(&o, h->b, h->n); send_pkt(&o);
  if (recv_pkt() != SSH_FXP_NAME) break;
  ub_sw_cur_init(&c, rep + 5, rep_len - 5); n = ub_sw_u32(&c);
  for (uint32_t i = 0; i < n && !c.bad; i++) {
   uint32_t l; const uint8_t *s = ub_sw_str(&c, &l); struct ub_sw_attrs a;
   strncat(out, (const char *)s, l < cap - strlen(out) - 2 ? l : 0); strcat(out, "|");
   (void)ub_sw_str(&c, &l); ub_sw_attrs(&c, &a);
  }
 }
 (void)close_op(h);
}

/* ---- cases ------------------------------------------------------------------------------------------ */
static int tier(const char *in) { char p[300]; return ub_sp_normalize(in, strlen(in), p, sizeof p) ? -9 : ub_sp_tier(p); }
static void test_policy(void) {
 char p[300];
 CHECK(!ub_sp_normalize("/a/../../b/./c", 14, p, sizeof p) && !strcmp(p, "/mnt/usb/b/c"));   /* clamped at "/" */
 CHECK(!ub_sp_normalize("", 0, p, sizeof p) && !strcmp(p, "/mnt/usb"));
 CHECK(ub_sp_normalize("/x.", 3, p, sizeof p) == UB_SP_BAD_NAME);                         /* trailing dot */
 CHECK(ub_sp_normalize("/x ", 3, p, sizeof p) == UB_SP_BAD_NAME);
 CHECK(ub_sp_normalize("/a:b", 4, p, sizeof p) == UB_SP_BAD_NAME);
 CHECK(ub_sp_normalize("/a\1b", 4, p, sizeof p) == UB_SP_BAD_NAME);
 {
  char longp[400]; memset(longp, 'a', sizeof longp); longp[0] = '/';
  CHECK(ub_sp_normalize(longp, 300, p, sizeof p) == UB_SP_TOO_LONG);
 }
 CHECK(tier("/LOADER.MKV") == UB_SP_HIDDEN && tier("/x/Loader.Mkv") == UB_SP_HIDDEN && tier("/loader.mkv") == UB_SP_HIDDEN);
 CHECK(tier("/sub/ssh_password") == UB_SP_HIDDEN && tier("/SUB/SSH_PASSWORD") == UB_SP_HIDDEN);
 CHECK(tier("/sub/SSH_HO~1") == UB_SP_HIDDEN && tier("/sub/AUTHOR~1") == UB_SP_HIDDEN);   /* 8.3 aliases */
 CHECK(tier("/sub/ssh_hostkey.bad") == UB_SP_HIDDEN && tier("/sub/ub820_sftp.cfg") == UB_SP_HIDDEN && tier("/sub/ub820_sftp.cfg.bad") == UB_SP_HIDDEN);
 CHECK(tier("/sub/ub820_menu.cfg.new") == UB_SP_HIDDEN && tier("/ub820/x.tp3") == UB_SP_HIDDEN);
 CHECK(tier("/sub/ub820_menu.cfg") == UB_SP_READONLY && tier("/SUB/UB820_MENU.CFG") == UB_SP_READONLY);   /* FAT has no case */
 CHECK(tier("/sub/UB820_~1.BAD") == UB_SP_HIDDEN && tier("/sub/UB820_~2.BAD") == UB_SP_HIDDEN && tier("/sub/SSH_HO~1.BAD") == UB_SP_HIDDEN);   /* the .bad copies by alias */
 CHECK(tier("/sub/UB820_~1.CFG") == UB_SP_HIDDEN);                                       /* may alias the secret ub820_sftp.cfg */
 CHECK(tier("/sub/SUBTIT~1.CFG") == UB_SP_READONLY);                                     /* an alias of an owned file */
 CHECK(tier("/sub/engage") == UB_SP_READONLY && tier("/") == UB_SP_READONLY && tier("/sub") == UB_SP_READONLY && tier("/ub820") == UB_SP_READONLY);
 CHECK(tier("/ub820/logs/x.log") == UB_SP_READONLY);
 CHECK(tier("/sub/modules.cfg") == UB_SP_USER && tier("/sub/disc_style.cfg") == UB_SP_USER && tier("/Films/a.srt") == UB_SP_USER);
}
static void test_listing(void) {
 char names[1024];
 world(); start(); init();
 list("/", names, sizeof names);
 CHECK(strstr(names, "Films|") && strstr(names, "sub|") && !strstr(names, "loader"));
 list("/sub", names, sizeof names);
 CHECK(strstr(names, "modules.cfg|") && strstr(names, "ub820_menu.cfg|") && !strstr(names, "ssh_password") && !strstr(names, "SSH_HO"));
 CHECK(path_op(SSH_FXP_STAT, "/sub/ssh_password") == SSH_FX_NO_SUCH_FILE);
 CHECK(!SH->readdir_unlocked && !SH->dir_open_at_unlock);
 CHECK(stop() == 0);
}
static void test_gate(void) {
 handle h;
 world(); ub_sftp_test_writes = 0; start(); init();
 CHECK(open_h("/Films/new.srt", SSH_FXF_WRITE | SSH_FXF_CREAT | SSH_FXF_TRUNC, h) == SSH_FX_PERMISSION_DENIED);
 CHECK(path_op(SSH_FXP_REMOVE, "/Films/a.srt") == SSH_FX_PERMISSION_DENIED);
 CHECK(path_op(SSH_FXP_MKDIR, "/New") == SSH_FX_PERMISSION_DENIED);
 CHECK(access(MNT "/Films/a.srt", F_OK) == 0 && access(MNT "/New", F_OK) != 0);
 CHECK(stop() == 0);
 world(); ub_sftp_test_writes = 1; start(); init();
 CHECK(open_h("/Films/new.srt", SSH_FXF_WRITE | SSH_FXF_CREAT | SSH_FXF_TRUNC, h) == 0);
 CHECK(write_op(h, 0, "hello", 5) == SSH_FX_OK && write_op(h, 5, " there", 6) == SSH_FX_OK);
 CHECK(close_op(h) == SSH_FX_OK);
 {
  char b[32] = {0}; FILE *f = fopen(MNT "/Films/new.srt", "r");
  CHECK(f && fread(b, 1, sizeof b - 1, f) == 11 && !strcmp(b, "hello there")); if (f) fclose(f);
 }
 CHECK(rename_op("/Films/new.srt", "/Films/b.srt") == SSH_FX_OK && access(MNT "/Films/b.srt", F_OK) == 0);
 CHECK(rename_op("/Films/b.srt", "/Films/a.srt") == SSH_FX_FAILURE);                   /* v3: the target exists */
 CHECK(path_op(SSH_FXP_MKDIR, "/New") == SSH_FX_OK && path_op(SSH_FXP_RMDIR, "/New") == SSH_FX_OK);
 CHECK(path_op(SSH_FXP_REMOVE, "/Films/b.srt") == SSH_FX_OK && access(MNT "/Films/b.srt", F_OK) != 0);
 CHECK(stop() == 0);
 ub_sftp_test_writes = -1;
}
static void test_readonly(void) {
 handle h;
 world(); ub_sftp_test_writes = 1; start(); init();
 CHECK(open_h("/sub/ub820_menu.cfg", SSH_FXF_WRITE, h) == SSH_FX_PERMISSION_DENIED);
 CHECK(open_h("/SUB/UB820_MENU.CFG", SSH_FXF_WRITE | SSH_FXF_TRUNC, h) == SSH_FX_PERMISSION_DENIED);
 CHECK(rename_op("/Films/a.srt", "/sub/ub820_x.cfg") == SSH_FX_PERMISSION_DENIED);       /* onto an owned name */
 CHECK(rename_op("/sub/ub820_menu.cfg", "/Films/m.cfg") == SSH_FX_PERMISSION_DENIED);    /* an owned source */
 CHECK(rename_op("/Films/a.srt", "/sub/ssh_password") == SSH_FX_NO_SUCH_FILE);           /* a hidden target */
 CHECK(rename_op("/Films/a.srt", "/LOADER.MKV") == SSH_FX_NO_SUCH_FILE);
 CHECK(path_op(SSH_FXP_REMOVE, "/sub/ssh_password") == SSH_FX_NO_SUCH_FILE && access(MNT "/sub/ssh_password", F_OK) == 0);
 CHECK(path_op(SSH_FXP_REMOVE, "/sub") == SSH_FX_PERMISSION_DENIED && path_op(SSH_FXP_RMDIR, "/ub820") == SSH_FX_PERMISSION_DENIED);
 CHECK(open_h("/sub/modules.cfg", SSH_FXF_WRITE | SSH_FXF_TRUNC, h) == 0 && close_op(h) == SSH_FX_OK);   /* a user file */
 CHECK(stop() == 0);
 ub_sftp_test_writes = -1;
}
static void test_lockrule(void) {
 handle h; char chunk[4096];
 memset(chunk, 'x', sizeof chunk);
 world(); ub_sftp_test_writes = 1; start(); init();
 CHECK(open_h("/Films/big.bin", SSH_FXF_WRITE | SSH_FXF_CREAT | SSH_FXF_TRUNC, h) == 0);
 for (unsigned i = 0; i < 64; i++) {
  CHECK(write_op(h, (uint64_t)i * sizeof chunk, chunk, sizeof chunk) == SSH_FX_OK);
  CHECK(lock_free_for(LOCK_EX));                         /* the picker and the store get the lock between chunks */
 }
 CHECK(close_op(h) == SSH_FX_OK);
 CHECK(path_op(SSH_FXP_MKDIR, "/D") == SSH_FX_OK && rename_op("/D", "/E") == SSH_FX_OK && path_op(SSH_FXP_RMDIR, "/E") == SSH_FX_OK);
 CHECK(path_op(SSH_FXP_REMOVE, "/Films/big.bin") == SSH_FX_OK);
 { char names[256]; list("/Films", names, sizeof names); }
 CHECK(stop() == 0);
 CHECK(SH->write_locked == 0);                            /* no Helper lock around data writes */
 CHECK(SH->unmasked == 0);                                /* SIGTERM blocked in every libufs call */
 CHECK(SH->create_unlocked == 0);                         /* LOCK_EX around a create or truncate */
 CHECK(SH->change_unlocked == 0);                         /* LOCK_EX around remove, rename, mkdir, rmdir */
 CHECK(SH->readdir_unlocked == 0 && SH->dir_open_at_unlock == 0);   /* snapshot under LOCK_SH, closed first */
 ub_sftp_test_writes = -1;
}
static void test_identity(void) {
 handle h; char names[256];
 world(); start(); init();
 CHECK(open_h("/Films/a.srt", SSH_FXF_READ, h) == 0);
 size_file(16000000);                                     /* another stick in the slot */
 list("/Films", names, sizeof names);
 CHECK(!names[0]);
 CHECK(path_op(SSH_FXP_STAT, "/Films/a.srt") == SSH_FX_FAILURE);
 CHECK(SH->closes >= 1);                                  /* the open file was closed at once */
 CHECK(stop() == 0);
}
static void test_slots(void) {
 int held[4]; char p[96];
 world();
 for (unsigned i = 0; i < 4; i++) { snprintf(p, sizeof p, ROOT "/tmp/.ub820_sftp/slot%u", i); held[i] = open(p, O_RDWR | O_CREAT, 0600); CHECK(!flock(held[i], LOCK_EX | LOCK_NB)); }
 start();
 CHECK(stop() == 2);                                      /* a fifth session is refused */
 for (unsigned i = 0; i < 4; i++) close(held[i]);
}
static uint32_t read_op(const handle h, uint64_t off, uint32_t len, char *out, uint32_t *got) {
 struct ub_sw_out o; int t;
 begin(&o, SSH_FXP_READ); ub_sw_put_str(&o, h->b, h->n); ub_sw_put_u64(&o, off); ub_sw_put_u32(&o, len); send_pkt(&o);
 t = recv_pkt();
 if (t == SSH_FXP_DATA) { struct ub_sw_cur c; uint32_t n; const uint8_t *d; ub_sw_cur_init(&c, rep + 5, rep_len - 5); d = ub_sw_str(&c, &n); if (d && out) memcpy(out, d, n); *got = n; return SSH_FX_OK; }
 if (t == SSH_FXP_STATUS) { struct ub_sw_cur c; ub_sw_cur_init(&c, rep + 5, rep_len - 5); return ub_sw_u32(&c); }
 return 1000u;
}
static void file_is(const char *rel, const char *want) {
 char p[512], b[64] = {0}; FILE *f; size_t n = 0;
 snprintf(p, sizeof p, MNT "/%s", rel); f = fopen(p, "r");
 if (f) { n = fread(b, 1, sizeof b - 1, f); fclose(f); }
 CHECK(f && n == strlen(want) && !memcmp(b, want, n));
 if (!f || n != strlen(want) || memcmp(b, want, n)) printf("  %s holds \"%s\", want \"%s\"\n", rel, b, want);
}
/* resume: a read and a write at another offset move the handle (UFS_Seek, 64-bit); never a write past the end */
static void test_seek(void) {
 handle h; char b[128]; uint32_t got = 0;
 world(); ub_sftp_test_writes = 1; start(); init();
 CHECK(open_h("/Films/a.srt", SSH_FXF_READ, h) == 0);
 CHECK(read_op(h, 5, 100, b, &got) == SSH_FX_OK && got == 30 && !memcmp(b, "00:01,000", 9));
 CHECK(read_op(h, 0, 2, b, &got) == SSH_FX_OK && got == 2 && !memcmp(b, "1\n", 2));
 CHECK(read_op(h, 35, 10, b, &got) == SSH_FX_EOF && read_op(h, 1000, 10, b, &got) == SSH_FX_EOF);
 SH->seek_lie = 1;                                        /* the library lands elsewhere: refused, nothing read */
 CHECK(read_op(h, 3, 4, b, &got) == SSH_FX_FAILURE);
 SH->seek_lie = 0;
 CHECK(read_op(h, 3, 4, b, &got) == SSH_FX_OK && got == 4 && !memcmp(b, "0:00", 4));   /* moved again */
 CHECK(close_op(h) == SSH_FX_OK);
 /* an upload resumed at the end of what arrived; a gap refused */
 CHECK(open_h("/Films/up.bin", SSH_FXF_WRITE | SSH_FXF_CREAT | SSH_FXF_TRUNC, h) == 0);
 CHECK(write_op(h, 0, "hello", 5) == SSH_FX_OK && close_op(h) == SSH_FX_OK);
 CHECK(open_h("/Films/up.bin", SSH_FXF_WRITE, h) == 0);
 CHECK(write_op(h, 20, "X", 1) == SSH_FX_OP_UNSUPPORTED);
 CHECK(write_op(h, 5, " there", 6) == SSH_FX_OK && close_op(h) == SSH_FX_OK);
 file_is("Films/up.bin", "hello there");
 /* OpenSSH's put -a: WRITE|APPEND|CREAT, every write at the file's end whatever its offset */
 put_file("Films/app.bin", "abc");
 CHECK(open_h("/Films/app.bin", SSH_FXF_WRITE | SSH_FXF_APPEND | SSH_FXF_CREAT, h) == 0);
 CHECK(write_op(h, 3, "def", 3) == SSH_FX_OK && write_op(h, 0, "ghi", 3) == SSH_FX_OK && close_op(h) == SSH_FX_OK);
 file_is("Films/app.bin", "abcdefghi");
 /* beyond 4 GiB (exFAT): the 64-bit offset reaches the library whole */
 {
  int fd = open(MNT "/Films/big.bin", O_RDWR | O_CREAT | O_TRUNC, 0644);
  off_t at = (off_t)0x100000010ll;
  CHECK(fd >= 0 && ftruncate(fd, (off_t)0x140000000ll) == 0 && pwrite(fd, "BIG!", 4, at) == 4);
  if (fd >= 0) close(fd);
  CHECK(open_h("/Films/big.bin", SSH_FXF_READ, h) == 0);
  CHECK(read_op(h, 0x100000010ull, 4, b, &got) == SSH_FX_OK && got == 4 && !memcmp(b, "BIG!", 4));
  CHECK(close_op(h) == SSH_FX_OK);
  (void)unlink(MNT "/Films/big.bin");
 }
 CHECK(stop() == 0);
 ub_sftp_test_writes = -1;
}
static uint32_t prename_op(const char *a, const char *b) {
 struct ub_sw_out o; begin(&o, SSH_FXP_EXTENDED); ub_sw_put_str(&o, "posix-rename@openssh.com", 24);
 ub_sw_put_str(&o, a, (uint32_t)strlen(a)); ub_sw_put_str(&o, b, (uint32_t)strlen(b)); send_pkt(&o); return status_of();
}
/* posix-rename@openssh.com: advertised; replaces a user file; a same-name rename keeps the file; a failed rename
 * puts the old file back; the policy on both names */
static void test_posix_rename(void) {
 struct ub_sw_out o; int adv = 0;
 world(); ub_sftp_test_writes = 1; start();
 ub_sw_begin(&o, pkt, sizeof pkt, SSH_FXP_INIT); ub_sw_put_u32(&o, 3); send_pkt(&o);
 if (recv_pkt() == SSH_FXP_VERSION) {
  struct ub_sw_cur c; uint32_t n, m; const uint8_t *x, *v;
  ub_sw_cur_init(&c, rep + 1, rep_len - 1); (void)ub_sw_u32(&c);
  while (!c.bad && c.at < c.n) { x = ub_sw_str(&c, &n); v = ub_sw_str(&c, &m); if (x && v && n == 24 && !memcmp(x, "posix-rename@openssh.com", 24) && m == 1 && v[0] == '1') adv = 1; }
 }
 CHECK(adv);
 put_file("Films/c.srt", "old");
 CHECK(prename_op("/Films/a.srt", "/Films/b.srt") == SSH_FX_OK && access(MNT "/Films/a.srt", F_OK) != 0);
 CHECK(prename_op("/Films/b.srt", "/Films/c.srt") == SSH_FX_OK && access(MNT "/Films/b.srt", F_OK) != 0);
 file_is("Films/c.srt", "1\n00:00:01,000 --> 00:00:02,000\nhi\n");
 CHECK(access(MNT "/Films/c.srt.sftp-old", F_OK) != 0);          /* the old file removed */
 CHECK(prename_op("/Films/c.srt", "/Films/c.srt") == SSH_FX_OK); /* the same name: kept */
 file_is("Films/c.srt", "1\n00:00:01,000 --> 00:00:02,000\nhi\n");
 put_file("Films/d.srt", "dd");
 SH->renames = 0; SH->rename_fail_at = 2;                         /* the rename onto the target fails */
 CHECK(prename_op("/Films/d.srt", "/Films/c.srt") == SSH_FX_FAILURE);
 SH->rename_fail_at = 0;
 file_is("Films/c.srt", "1\n00:00:01,000 --> 00:00:02,000\nhi\n");   /* the old file back */
 file_is("Films/d.srt", "dd");
 CHECK(prename_op("/Films/d.srt", "/sub/ub820_x.cfg") == SSH_FX_PERMISSION_DENIED);
 CHECK(prename_op("/Films/d.srt", "/sub/ssh_password") == SSH_FX_NO_SUCH_FILE);
 CHECK(prename_op("/sub/ub820_menu.cfg", "/Films/m.cfg") == SSH_FX_PERMISSION_DENIED);
 CHECK(prename_op("/Films/d.srt", "/sub") == SSH_FX_PERMISSION_DENIED);
 CHECK(prename_op("/Films", "/Films/d.srt") == SSH_FX_FAILURE && !strcmp(last_msg, "A folder cannot replace a file"));
 file_is("Films/d.srt", "dd");
 {
  struct ub_sw_out e; begin(&e, SSH_FXP_EXTENDED); ub_sw_put_str(&e, "statvfs@openssh.com", 19); ub_sw_put_str(&e, "/", 1); send_pkt(&e);
  CHECK(status_of() == SSH_FX_OP_UNSUPPORTED);
 }
 CHECK(stop() == 0);
 CHECK(SH->change_unlocked == 0);                                 /* every rename under LOCK_EX */
 world(); ub_sftp_test_writes = 0; start(); init();
 CHECK(prename_op("/Films/a.srt", "/Films/z.srt") == SSH_FX_PERMISSION_DENIED && access(MNT "/Films/a.srt", F_OK) == 0);
 CHECK(stop() == 0);
 ub_sftp_test_writes = -1;
}
static uint32_t fstat_size(const handle h, uint64_t *size) {
 struct ub_sw_out o; struct ub_sw_cur c; struct ub_sw_attrs a; int t;
 begin(&o, SSH_FXP_FSTAT); ub_sw_put_str(&o, h->b, h->n); send_pkt(&o);
 t = recv_pkt();
 if (t != SSH_FXP_ATTRS) return 1000u + (uint32_t)t;
 ub_sw_cur_init(&c, rep + 5, rep_len - 5); ub_sw_attrs(&c, &a); *size = a.size;
 return SSH_FX_OK;
}
/* A Helper file of at most 128 KiB is in RAM once OPEN answers (its libufs handle closed, read under
 * LOCK_SH): the store may rename it while the client holds it; a larger one is read from the stick */
/* posix-rename under DFAT's lookup (any case, 8.3 aliases): a case-only rename keeps the file and takes the new
 * case; an alias renamed onto its own long name keeps the file */
static void test_posix_ci(void) {
 world(); SH->ci = 1; ub_sftp_test_writes = 1; start(); init();
 put_file("Films/c.srt", "cc");
 CHECK(prename_op("/Films/c.srt", "/Films/C.srt") == SSH_FX_OK);
 CHECK(access(MNT "/Films/C.srt", F_OK) == 0 && access(MNT "/Films/c.srt", F_OK) != 0);
 { SH->ci = 0; file_is("Films/C.srt", "cc"); SH->ci = 1; }
 put_file("Films/longname1.srt", "LL");
 CHECK(prename_op("/Films/LONGNA~1.SRT", "/Films/longname1.srt") == SSH_FX_OK);
 { SH->ci = 0; file_is("Films/longname1.srt", "LL"); CHECK(access(MNT "/Films/longname1.srt.sftp-old", F_OK) != 0); SH->ci = 1; }
 CHECK(stop() == 0);
 SH->ci = 0; ub_sftp_test_writes = -1;
}
static void test_ramread(void) {
 handle h; char b[64]; uint32_t got = 0; uint64_t size = 0;
 world(); start(); init();
 CHECK(open_h("/sub/ub820_menu.cfg", SSH_FXF_READ, h) == 0);
 CHECK(SH->files_open == 0);                                     /* nothing held on the stick */
 CHECK(rename(MNT "/sub/ub820_menu.cfg", MNT "/sub/ub820_menu.cfg.new") == 0);   /* the store renames it meanwhile */
 CHECK(read_op(h, 0, 64, b, &got) == SSH_FX_OK && got == 4 && !memcmp(b, "[x]\n", 4));
 CHECK(read_op(h, 4, 64, b, &got) == SSH_FX_EOF);
 CHECK(fstat_size(h, &size) == SSH_FX_OK && size == 4);
 CHECK(close_op(h) == SSH_FX_OK && SH->files_open == 0);
 CHECK(SH->owned_read_unlocked == 0);
 {
  int fd = open(MNT "/sub/engage", O_WRONLY | O_CREAT | O_TRUNC, 0644); static char big[200000];
  memset(big, 'E', sizeof big);
  CHECK(fd >= 0 && write(fd, big, sizeof big) == (ssize_t)sizeof big); if (fd >= 0) close(fd);
 }
 CHECK(open_h("/sub/engage", SSH_FXF_READ, h) == 0 && SH->files_open == 1);   /* over 128 KiB: from the stick */
 CHECK(read_op(h, 199990, 64, b, &got) == SSH_FX_OK && got == 10 && b[0] == 'E');
 CHECK(close_op(h) == SSH_FX_OK && SH->files_open == 0);
 CHECK(stop() == 0);
}
static void test_malformed(void) {
 struct ub_sw_out o; uint8_t big[4] = {0x10, 0, 0, 0};
 world(); start(); init();
 begin(&o, SSH_FXP_OPEN); ub_sw_put_u32(&o, 1000); send_pkt(&o);                  /* a string past the packet */
 CHECK(status_of() == SSH_FX_BAD_MESSAGE);
 CHECK(write(cfd, big, 4) == 4);                                                      /* 256 MiB: not SFTP */
 CHECK(stop() == 0);
}
/* The test's engage states its PROTECTED topic (shared memory, read at every check) */
static struct ub_sftp_test_prot *TP;
static void prot_set(uint32_t gen, uint8_t flags, const char *a, const char *b) {   /* paths a, b (or none) */
 const char *p[2] = {a, b}; uint32_t at = UB_PROT_TOPIC_HDR; uint8_t n = 0;
 for (int i = 0; i < 2; i++) if (p[i]) { uint16_t l = (uint16_t)strlen(p[i]); ub_bus_put16(TP->topic + at, l); memcpy(TP->topic + at + 2, p[i], l); at += 2u + l; n++; }
 ub_prot_topic_hdr(TP->topic, gen, n, flags);
 TP->len = (uint16_t)at;
}
static int refused(uint32_t code, const char *why) { return code == SSH_FX_PERMISSION_DENIED && !strcmp(last_msg, why); }
#define PLAYING "File is in use by External Audio until you leave the disc"
#define MAYBE "File may be playing: try again when playback stops"
/* Refused on a protected file (any ASCII case, an 8.3 alias of a name, a folder alias): REMOVE, OPEN for writing,
 * creating, truncating or appending, WRITE through a handle opened before it began to play, posix-rename onto it.
 * Allowed: reading it, renaming it or its folder (plain and posix), every op on other files. The set not known,
 * flagged (OVERFLOW, INCOMPLETE) or of another attachment: every destructive op refused, other ops not. */
static void test_protect(void) {
 handle h, w; uint32_t got = 0; char b[16];
 world(); ub_sftp_test_writes = 1;
 sh("mkdir -p " MNT "/Music");
 put_file("Music/Track 1.flac", "FLAC"); put_file("Music/other.flac", "OTHER");
 ub_sftp_test_prot = TP; TP->store_gen = 5;
 prot_set(5, 0, NULL, NULL);
 start(); init();
 CHECK(open_h("/Music/Track 1.flac", SSH_FXF_WRITE, w) == 0);   /* before it plays */
 prot_set(5, 0, "Music/Track 1.flac", "Films/z.srt");
 CHECK(refused(path_op(SSH_FXP_REMOVE, "/Music/Track 1.flac"), PLAYING));
 CHECK(refused(path_op(SSH_FXP_REMOVE, "/music/TRACK 1.FLAC"), PLAYING));        /* ASCII case */
 CHECK(refused(path_op(SSH_FXP_REMOVE, "/Music/TRACK1~1.FLA"), PLAYING));        /* its 8.3 short name */
 CHECK(refused(path_op(SSH_FXP_REMOVE, "/MUSIC/Track 1.flac"), PLAYING));        /* the folder in another case */
 CHECK(path_op(SSH_FXP_REMOVE, "/Music/TRACK1~1.OLD") == SSH_FX_NO_SUCH_FILE);  /* a short name of "Track 1.flac.old": not it */
 CHECK(refused((uint32_t)open_h("/Music/Track 1.flac", SSH_FXF_WRITE | SSH_FXF_TRUNC, h), PLAYING));
 CHECK(refused((uint32_t)open_h("/Music/Track 1.flac", SSH_FXF_WRITE | SSH_FXF_CREAT, h), PLAYING));
 CHECK(refused((uint32_t)open_h("/Music/Track 1.flac", SSH_FXF_WRITE | SSH_FXF_APPEND, h), PLAYING));
 CHECK(refused((uint32_t)open_h("/Music/Track 1.flac", SSH_FXF_WRITE, h), PLAYING));
 CHECK(refused(write_op(w, 0, "XX", 2), PLAYING));                               /* the earlier handle */
 CHECK(close_op(w) == SSH_FX_OK);
 CHECK(refused(prename_op("/Films/a.srt", "/Music/track 1.flac"), PLAYING));    /* posix-rename onto it */
 file_is("Music/Track 1.flac", "FLAC"); file_is("Films/a.srt", "1\n00:00:01,000 --> 00:00:02,000\nhi\n");
 CHECK(open_h("/Music/Track 1.flac", SSH_FXF_READ, h) == 0 && read_op(h, 0, 16, b, &got) == SSH_FX_OK && got == 4 && close_op(h) == SSH_FX_OK);
 CHECK(rename_op("/Music/Track 1.flac", "/Music/Track 2.flac") == SSH_FX_OK);   /* a rename moves no clusters */
 CHECK(rename_op("/Music/Track 2.flac", "/Music/Track 1.flac") == SSH_FX_OK);
 CHECK(rename_op("/Music", "/Music2") == SSH_FX_OK && rename_op("/Music2", "/Music") == SSH_FX_OK);
 CHECK(prename_op("/Music/Track 1.flac", "/Music/Track 3.flac") == SSH_FX_OK);
 CHECK(refused(prename_op("/Music/Track 3.flac", "/Music/Track 1.flac"), PLAYING));   /* onto the protected name */
 CHECK(rename_op("/Music/Track 3.flac", "/Music/Track 1.flac") == SSH_FX_OK);
 CHECK(prename_op("/Music", "/Music3") == SSH_FX_OK && prename_op("/Music3", "/Music") == SSH_FX_OK);
 CHECK(path_op(SSH_FXP_REMOVE, "/Music/other.flac") == SSH_FX_OK);              /* another file */
 CHECK(path_op(SSH_FXP_REMOVE, "/Track 1.flac") == SSH_FX_NO_SUCH_FILE);        /* another depth: not it */
 { uint32_t r = path_op(SSH_FXP_REMOVE, "/Music/Track 1.flac/x"); CHECK(r != SSH_FX_OK && r != SSH_FX_PERMISSION_DENIED); }   /* the library's answer */
 CHECK(open_h("/Music/new.flac", SSH_FXF_WRITE | SSH_FXF_CREAT, h) == 0 && write_op(h, 0, "N", 1) == SSH_FX_OK && close_op(h) == SSH_FX_OK);
 /* not known, flagged, another attachment: destructive ops refused, the rest not */
 static const struct { uint32_t gen; uint8_t flags; int none; } bad[] = {{5, 0, 1}, {5, UB_PROT_F_OVERFLOW, 0}, {5, UB_PROT_F_INCOMPLETE, 0}, {4, 0, 0}};
 for (unsigned i = 0; i < sizeof bad / sizeof *bad; i++) {
  prot_set(5, 0, NULL, NULL);                                                    /* a known empty set first */
  CHECK(open_h("/Music/n3.flac", SSH_FXF_WRITE | SSH_FXF_CREAT, h) == 0 && close_op(h) == SSH_FX_OK);
  prot_set(bad[i].gen, bad[i].flags, NULL, NULL);
  if (bad[i].none) TP->len = 0;                                                  /* no topic yet */
  CHECK(refused(path_op(SSH_FXP_REMOVE, "/Music/new.flac"), MAYBE));
  CHECK(refused((uint32_t)open_h("/Music/n2.flac", SSH_FXF_WRITE | SSH_FXF_CREAT, h), MAYBE));
  CHECK(refused(prename_op("/Films/a.srt", "/Music/new.flac"), MAYBE));
  CHECK(path_op(SSH_FXP_MKDIR, "/Music/d") == SSH_FX_OK && path_op(SSH_FXP_RMDIR, "/Music/d") == SSH_FX_OK);
  CHECK(rename_op("/Music/new.flac", "/Music/new2.flac") == SSH_FX_OK && rename_op("/Music/new2.flac", "/Music/new.flac") == SSH_FX_OK);
 }
 prot_set(5, 0, NULL, NULL);
 CHECK(open_h("/Music/n3.flac", SSH_FXF_WRITE | SSH_FXF_CREAT, h) == 0 && close_op(h) == SSH_FX_OK);
 TP->len = 3;                                                                    /* a malformed topic: not known */
 CHECK(refused(path_op(SSH_FXP_REMOVE, "/Music/new.flac"), MAYBE));
 prot_set(5, 0, NULL, NULL);
 CHECK(path_op(SSH_FXP_REMOVE, "/Music/new.flac") == SSH_FX_OK);
 CHECK(stop() == 0);
 ub_sftp_test_prot = 0; ub_sftp_test_writes = -1;
}
/* When a client's first write arrives before the session has received engage's facts,
 * it waits for them and then succeeds. If the facts never arrive, the bounded wait ends
 * in a refusal. Reads never wait for these facts. */
static void test_facts_wait(void) {
 handle h;
 world(); ub_sftp_test_writes = 1; ub_sftp_test_facts_after = 3; start(); init();
 CHECK(path_op(SSH_FXP_MKDIR, "/Films/w1") == SSH_FX_OK);            /* the facts after three waits */
 CHECK(stop() == 0);
 world(); ub_sftp_test_writes = 1; ub_sftp_test_facts_after = 1 << 30; start(); init();
 CHECK(open_h("/Films/a.srt", SSH_FXF_READ, h) == 0 && close_op(h) == SSH_FX_OK);   /* reads do not wait */
 CHECK(path_op(SSH_FXP_MKDIR, "/Films/w2") == SSH_FX_PERMISSION_DENIED && !strcmp(last_msg, "Stick is read-only"));
 CHECK(path_op(SSH_FXP_MKDIR, "/Films/w3") == SSH_FX_PERMISSION_DENIED);   /* no second wait */
 CHECK(stop() == 0);
 CHECK(access(MNT "/Films/w2", F_OK) != 0);
 ub_sftp_test_facts_after = -1; ub_sftp_test_writes = -1;
}

/* ---- the real bus: engage's own server in this process, the session's own client in the child ---------- */
/* The bus paths are the job's (UB_BUS_ROOT); UB_BUS_SFTP_TOOL points at this binary, so a session child meets the SFTP
 * role as the player's ub-sftp-ufs does (and CTL: it runs engage's executable). Engage's topics as engage_bus.c places
 * them (index, topic, roles): SYSTEM with no SFTP flag, STORE STATE VERIFIED with the write gate open, PROTECTED empty
 * for the same attachment. */
static uint32_t server_boot=1;
static int readable;   /* the same stick, its verification withdrawn */
#define BUS_GEN 7u
static struct ub_bus_server eng;
static int eng_lock = -1;
static unsigned bus_refusals, bus_refused_pid;
static uint64_t real_ms(void *ctx) { struct timespec t; (void)ctx; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000u + (uint64_t)t.tv_nsec / 1000000u; }
static void bus_sink(void *ctx, const char *line) {
 const char *p = strstr(line, "meets no role rule (pid ");
 (void)ctx;
 if (p) { bus_refusals++; bus_refused_pid = (unsigned)strtoul(p + 24, 0, 10); }
}
static uint16_t engage_render(void *u, uint16_t topic, uint32_t *rev, uint8_t *b, uint16_t cap) {
 (void)u; *rev = 1;
 if (topic == UB_SYS_TOPIC) {
  static struct ub_sys_snapshot s;
  memset(&s, 0, sizeof s); s.hdr.epoch = 1; s.facts.cpu_effective = 0xff;   /* sftp_flags 0: not read-only */
  return (uint16_t)ub_sys_topic_put(b, cap, &s, 0, 0);
 }
 if (topic == UB_STORE_TOPIC_STATE && cap >= UB_STORE_STATE_HDR) {
  memset(b, 0, UB_STORE_STATE_HDR);
  ub_bus_put32(b, server_boot); ub_bus_put32(b + 8, BUS_GEN); b[12] = UB_STORE_M_VERIFIED; b[13] = 1;   /* boot 1, gate open */
  if (readable) { b[12]=UB_STORE_M_READABLE; ub_bus_put32(b+24,UB_STORE_W_CONTINUITY); }
  else ub_ufs_media_put(b+32,&ub_sftp_test_pin);
  return UB_STORE_STATE_HDR;
 }
 if (topic == UB_SFTP_PROTECTED_TOPIC && cap >= UB_PROT_TOPIC_HDR) { ub_prot_topic_hdr(b, BUS_GEN, 0, 0); return UB_PROT_TOPIC_HDR; }
 return 0;
}
static void engage_open(void) {
 static struct ub_bus_topic t[UB_ENGAGE_TOPIC_COUNT];
 const uint32_t sftp = UB_BUS_ROLE_BIT(UB_BUS_ROLE_SFTP);
 struct ub_bus_server_cfg cfg;
 char exe[40], line[24]; int fd, n;
 sh("rm -rf " UB_BUS_ROOT " " UB_BUS_ROOT ".nostock && mkdir -p " UB_BUS_RUN_DIR " " UB_BUS_ROOT ".nostock /tmp/.ub820_sftp && chmod 0700 " UB_BUS_ROOT " " UB_BUS_RUN_DIR " /tmp/.ub820_sftp");
 ub_bus_stock_dir = UB_BUS_ROOT ".nostock";   /* no stock name: the session meets SFTP (and CTL) only */
 ub_bus_engage_lock = UB_BUS_ROOT ".engage.lock";
 fd = open(ub_bus_engage_lock, O_CREAT | O_WRONLY | O_TRUNC, 0600); n = snprintf(line, sizeof line, "%d\n", (int)getpid());
 CHECK(fd >= 0 && write(fd, line, (size_t)n) == n); if (fd >= 0) close(fd);
 eng_lock = open(ub_bus_engage_lock, O_RDWR); CHECK(eng_lock >= 0 && !flock(eng_lock, LOCK_EX | LOCK_NB));   /* engage's singleton lock */
 snprintf(exe, sizeof exe, "/proc/%d/exe", (int)getpid());
 unlink(UB_BUS_SFTP_TOOL); CHECK(!symlink(exe, UB_BUS_SFTP_TOOL));
 memset(t, 0, sizeof t);
 t[UB_ENGAGE_TOPIC_RECEIPT].topic = UB_BUS_TOPIC_RECEIPT;
 t[UB_ENGAGE_TOPIC_SYSTEM] = (struct ub_bus_topic){UB_SYS_TOPIC, 0, sftp, engage_render};
 t[UB_ENGAGE_TOPIC_STORE_STATE] = (struct ub_bus_topic){UB_STORE_TOPIC_STATE, 0, sftp, engage_render};
 t[UB_ENGAGE_TOPIC_PROTECTED] = (struct ub_bus_topic){UB_SFTP_PROTECTED_TOPIC, 0, UB_AUD_PROT_TOPIC_ROLES, engage_render};
 memset(&cfg, 0, sizeof cfg);
 cfg.service = UB_BUS_SVC_ENGAGE; cfg.role = UB_BUS_ROLE_ENGAGE; cfg.sessions_max = 16;
 cfg.topics = t; cfg.topic_count = UB_ENGAGE_TOPIC_COUNT; cfg.now = real_ms;
 bus_refusals = 0; ub_bus_set_log(bus_sink, 0);
 CHECK(!ub_bus_server_open(&eng, &cfg));
}
static void engage_close(void) {
 ub_bus_server_close(&eng); ub_bus_set_log(0, 0);
 unlink(UB_BUS_SFTP_TOOL);
 if (eng_lock >= 0) close(eng_lock);
 eng_lock = -1;
}
/* One turn of engage's loop for at most ms: every server event taken (the SFTP role only subscribes: sessions, no
 * request), its descriptors served; 1 as soon as the client's reply is readable. */
static int engage_serve(unsigned ms) {
 uint64_t end = real_ms(0) + ms;
 for (;;) {
  struct ub_bus_server_event ev; struct ub_bus_watch w[UB_BUS_WATCH_MAX]; struct pollfd p[UB_BUS_WATCH_MAX + 1];
  unsigned n; uint64_t now, dl; int t;
  while (ub_bus_server_next(&eng, &ev)) CHECK(ev.kind == UB_BUS_SEV_SESSION);
  n = ub_bus_server_watch(&eng, w, UB_BUS_WATCH_MAX);
  for (unsigned i = 0; i < n; i++) { p[i].fd = w[i].fd; p[i].events = w[i].events; p[i].revents = 0; }
  p[n].fd = cfd; p[n].events = POLLIN; p[n].revents = 0;
  now = real_ms(0); dl = ub_bus_server_deadline(&eng);
  if (now >= end) return 0;
  t = (int)(end - now); if (dl > now && dl - now < (uint64_t)t) t = (int)(dl - now); if (dl <= now) t = 0; if (t > 20) t = 20;
  if (poll(p, n + (cfd >= 0), t) < 0 && errno != EINTR) return 0;
  for (unsigned i = 0; i < n; i++) if (p[i].revents) ub_bus_server_dispatch(&eng, p[i].fd, p[i].revents);
  if (real_ms(0) >= ub_bus_server_deadline(&eng)) ub_bus_server_tick(&eng);
  if (cfd >= 0 && (p[n].revents & POLLIN)) return 1;
 }
}
static void sleep_for(unsigned ms) { struct timespec t = {(time_t)(ms / 1000u), (long)(ms % 1000u) * 1000000L}; while (nanosleep(&t, &t) && errno == EINTR) {} }
/* On the real bus, a client's INIT and first write arrive while engage has not yet taken the session's
 * connection (its loop answers 50 and 200 ms later); the write waits for engage's facts and succeeds. Then sessions
 * that only read and end before engage accepts them: their
 * read is answered, each dead peer is refused once and closed before any read, more of them than engage has session
 * slots, and the next session still gets its facts and writes. */
static void test_facts_bus(void) {
 static const unsigned late[] = {50, 200};
 struct ub_sw_out o; char dir[64]; handle h; pid_t last = 0;
 world(); engage_open();
 for (unsigned k = 0; k < sizeof late / sizeof *late; k++) {
  start();
  ub_sw_begin(&o, pkt, sizeof pkt, SSH_FXP_INIT); ub_sw_put_u32(&o, 3); send_pkt(&o);
  snprintf(dir, sizeof dir, "/Films/late%u", late[k]);
  begin(&o, SSH_FXP_MKDIR); ub_sw_put_str(&o, dir, (uint32_t)strlen(dir)); ub_sw_put_u32(&o, 0); send_pkt(&o);
  CHECK(recv_pkt() == SSH_FXP_VERSION);   /* the session runs; engage has not served its connection yet */
  sleep_for(late[k]);
  CHECK(engage_serve(3000));
  CHECK(status_of() == SSH_FX_OK);
  /* the ops the PROTECTED set decides: known as well */
 CHECK(open_h("/Films/late-f", SSH_FXF_WRITE | SSH_FXF_CREAT | SSH_FXF_TRUNC, h) == 0 && close_op(h) == SSH_FX_OK && path_op(SSH_FXP_REMOVE, "/Films/late-f") == SSH_FX_OK);
  CHECK(stop() == 0);
  (void)engage_serve(50);                 /* the session's end */
 }
 CHECK(access(MNT "/Films/late50", F_OK) == 0 && access(MNT "/Films/late200", F_OK) == 0);
 CHECK(bus_refusals == 0);
 for (unsigned k = 0; k < 18; k++) {      /* engage.sock serves 16 sessions */
  start(); init();
  CHECK(path_op(SSH_FXP_STAT, "/Films/a.srt") == 1000u + SSH_FXP_ATTRS);   /* a read never waits */
  last = child;
  CHECK(stop() == 0);                     /* gone before engage's accept4 */
  (void)engage_serve(30);
 }
 CHECK(bus_refusals == 18 && bus_refused_pid == (unsigned)last);
 start(); init();
 begin(&o, SSH_FXP_MKDIR); ub_sw_put_str(&o, "/Films/after", 12); ub_sw_put_u32(&o, 0); send_pkt(&o);
 CHECK(engage_serve(3000) && status_of() == SSH_FX_OK);
 CHECK(stop() == 0);
 CHECK(access(MNT "/Films/after", F_OK) == 0);
 engage_close();
}
/* A new STORE STATE is in the session's socket when this returns. */
static void restate(void) {
 struct ub_bus_watch w[UB_BUS_WATCH_MAX];
 struct ub_bus_server_event ev;
 unsigned sent=0;
 ub_bus_publish(&eng,UB_STORE_TOPIC_STATE);
 unsigned n=ub_bus_server_watch(&eng,w,UB_BUS_WATCH_MAX);
 for (unsigned i=0;i<n;i++) if (w[i].events&POLLOUT) {
  ub_bus_server_dispatch(&eng,w[i].fd,POLLOUT);
  sent++;
 }
 while (ub_bus_server_next(&eng,&ev)) CHECK(ev.kind==UB_BUS_SEV_SESSION);
 CHECK(sent);
}
static void bus_session(void) {
 struct ub_sw_out o;
 engage_open(); start(); init();
 begin(&o,SSH_FXP_MKDIR); ub_sw_put_str(&o,"/Films/ready",12); ub_sw_put_u32(&o,0); send_pkt(&o);
 CHECK(engage_serve(3000) && status_of()==SSH_FX_OK);
}
static uint32_t fsize_op(const handle h, uint64_t size) {
 struct ub_sw_out o; begin(&o,SSH_FXP_FSETSTAT); ub_sw_put_str(&o,h->b,h->n);
 ub_sw_put_u32(&o,SSH_FILEXFER_ATTR_SIZE); ub_sw_put_u64(&o,size); send_pkt(&o); return status_of();
}
/* An upload the client abandons when the store withdraws its verification (or engage restarts) is closed at
 * once and frees its place. Its handle names no later file: every request with it is refused, the file open
 * now stays untouched, and more abandoned uploads than places never use up the session. */
static void old_handle(void) {
 enum { ROUNDS=5 };
 handle old[ROUNDS],h,next; char b[16]; uint32_t got=0; uint64_t size=0;
 world(); put_file("Films/other.srt","separate"); bus_session();
 for (int k=0;k<ROUNDS;k++) {
  CHECK(!open_h("/Films/a.srt",SSH_FXF_WRITE,old[k]));
  for (int back=0;back<2;back++) {
   if (!k) server_boot++; else readable=!back;
   restate();
   CHECK(path_op(SSH_FXP_STAT,"/Films/a.srt")==1000u+SSH_FXP_ATTRS);   /* the session has read it */
   CHECK(!SH->files_open && SH->closes==k+1);                          /* no WRITE needed to retire it */
  }
 }
 CHECK(!open_h("/Films/other.srt",SSH_FXF_READ|SSH_FXF_WRITE,h));
 for (int k=0;k<ROUNDS;k++) {
  CHECK(!same_handle(old[k],h));
  for (int i=0;i<k;i++) CHECK(!same_handle(old[k],old[i]));
  CHECK(read_op(old[k],0,8,b,&got)==SSH_FX_FAILURE);
  CHECK(write_op(old[k],0,"x",1)==SSH_FX_FAILURE);
  CHECK(fstat_size(old[k],&size)!=SSH_FX_OK);
  CHECK(fsize_op(old[k],8)==SSH_FX_FAILURE);
  CHECK(close_op(old[k])==SSH_FX_FAILURE);
 }
 CHECK(SH->files_open==1 && SH->closes==ROUNDS);
 file_is("Films/other.srt","separate");
 CHECK(fsize_op(h,8)==SSH_FX_OK && write_op(h,8,"!",1)==SSH_FX_OK && close_op(h)==SSH_FX_OK);
 file_is("Films/other.srt","separate!");
 CHECK(close_op(h)==SSH_FX_FAILURE && SH->closes==ROUNDS+1);
 CHECK(!open_h("/Films/a.srt",SSH_FXF_WRITE,next) && !same_handle(h,next));
 CHECK(!stop() && !SH->files_open && SH->closes==ROUNDS+2);
 engage_close(); server_boot=1; readable=0;
}
/* A packet that waited out another session's change decides after giving the lock back: a STATE that arrived
 * meanwhile retires the file with no lock held and refuses the packet; without one the packet is written. */
static void contended_packet(void) {
 for (int withdrawn=0;withdrawn<2;withdrawn++) {
  struct ub_sw_out o; handle h; char c;
  world(); CHECK(!socketpair(AF_UNIX,SOCK_STREAM,0,turn));
  put_file("Films/b","old"); bus_session();
  CHECK(!open_h("/Films/b",SSH_FXF_WRITE,h));
  int fd=open(ROOT UB_UFS_LOCK_PATH,O_RDWR);
  CHECK(fd>=0 && !ub_usb_pending(fd,1));
  SH->pause_shared=1;
  begin(&o,SSH_FXP_WRITE); ub_sw_put_str(&o,h->b,h->n); ub_sw_put_u64(&o,0); ub_sw_put_str(&o,"new",3); send_pkt(&o);
  struct pollfd p[2]={{turn[0],POLLIN,0},{cfd,POLLIN,0}};
  CHECK(poll(p,2,20000)>0 && (p[0].revents&POLLIN));                   /* it holds LOCK_SH, not answered yet */
  if (p[0].revents&POLLIN) CHECK(read(turn[0],&c,1)==1);
  CHECK(!ub_usb_pending(fd,0));
  readable=withdrawn;
  if (withdrawn) restate();
  CHECK(write(turn[0],&c,1)==1);
  CHECK((status_of()==SSH_FX_OK)==!withdrawn);
  CHECK(!SH->close_shared);
  CHECK(SH->closes==withdrawn && SH->files_open==!withdrawn);
  file_is("Films/b",withdrawn ? "old" : "new");
  CHECK(!stop()); close(fd); close(turn[0]); close(turn[1]); engage_close(); readable=0;
 }
}
/* Opens that create or truncate without WRITE (paramiko's "x" is CREAT|EXCL alone):
 * the file is created or truncated, and its handle still refuses a WRITE. */
static void test_create_modes(void) {
 handle h; char b[16]; uint32_t got = 0; struct stat st;
 world(); ub_sftp_test_writes = 1; start(); init();
 CHECK(open_h("/Films/x1.txt", SSH_FXF_CREAT | SSH_FXF_EXCL, h) == 0 && close_op(h) == SSH_FX_OK && access(MNT "/Films/x1.txt", F_OK) == 0);
 CHECK(open_h("/Films/x1.txt", SSH_FXF_CREAT | SSH_FXF_EXCL, h) == SSH_FX_FAILURE && !strcmp(last_msg, "File exists"));
 CHECK(open_h("/Films/x2.txt", SSH_FXF_READ | SSH_FXF_CREAT, h) == 0);
 CHECK(write_op(h, 0, "z", 1) == SSH_FX_PERMISSION_DENIED && !strcmp(last_msg, "Not open for writing"));
 CHECK(read_op(h, 0, 16, b, &got) == SSH_FX_EOF && close_op(h) == SSH_FX_OK);
 CHECK(open_h("/Films/a.srt", SSH_FXF_READ | SSH_FXF_TRUNC, h) == 0 && close_op(h) == SSH_FX_OK);
 CHECK(!stat(MNT "/Films/a.srt", &st) && st.st_size == 0);
 CHECK(stop() == 0);
 ub_sftp_test_writes = -1;
}
static void test_term(void) {
 handle h;
 world(); start(); init();
 CHECK(open_h("/Films/a.srt", SSH_FXF_READ, h) == 0);
 kill(child, SIGTERM);                                    /* Off: the session ends itself, its handles closed */
 CHECK(stop() == 0 && SH->closes >= 1);
}
static int mark_now(void) {
 int fd=open(ROOT UB_UFS_LOCK_PATH,O_RDONLY);
 int m=ub_usb_mark(fd); close(fd);
 return m;
}
static void replace_pair(void) {
 handle h;
 world(); ub_sftp_test_writes=1;
 put_file("Films/one","old"); put_file("Films/incoming","new");
 CHECK(!link(MNT "/Films/one",MNT "/Films/twin")); start();init();
 CHECK(open_h("/Films/one",SSH_FXF_WRITE,h)!=0 && !SH->opens);
 CHECK(path_op(SSH_FXP_REMOVE,"/Films/one")==SSH_FX_FAILURE);
 CHECK(rename_op("/Films/one","/other")==SSH_FX_FAILURE);
 CHECK(prename_op("/Films/incoming","/Films/one")==SSH_FX_OK && strstr(last_msg,".sftp-old"));
 file_is("Films/one","new"); file_is("Films/one.sftp-old","old"); file_is("Films/twin","old");
 CHECK(!open_h("/Films/twin",SSH_FXF_WRITE|SSH_FXF_TRUNC,h));
 CHECK(write_op(h,0,"x",1)==SSH_FX_OK && close_op(h)==SSH_FX_OK);
 file_is("Films/twin","x"); file_is("Films/twin.sftp-old","old"); file_is("Films/one.sftp-old","old");
 CHECK(!stop());
 world(); put_file("Films/one","old");
 CHECK(!link(MNT "/Films/one",MNT "/other")); start();init();
 CHECK(prename_op("/Films/one","/other")==SSH_FX_FAILURE);
 file_is("Films/one","old"); file_is("other","old");
 CHECK(!stop()); ub_sftp_test_writes=-1;
}
static void protected_wait(void) {
 handle h;
 world(); ub_sftp_test_writes=1; ub_sftp_test_prot=TP;
 TP->store_gen=5; prot_set(5,0,NULL,NULL);
 SH->protect_on_read=1; start();init();
 CHECK(open_h("/Films/a.srt",SSH_FXF_WRITE|SSH_FXF_TRUNC,h)!=0 && !SH->opens);
 CHECK(mark_now()==UB_USB_CLEAN && !stop());
 ub_sftp_test_writes=-1; ub_sftp_test_prot=0;
}
static void resume_before_open(void) {
 handle h;
 world(); ub_sftp_test_writes=1; start(); init();
 SH->bad_stat=1;
 CHECK(open_h("/Films/a.srt",SSH_FXF_WRITE,h)==SSH_FX_FAILURE && !SH->opens);
 SH->bad_stat=0;
 CHECK(!open_h("/Films/a.srt",SSH_FXF_WRITE,h) && !SH->unlocked);
 CHECK(close_op(h)==SSH_FX_OK && mark_now()==UB_USB_CLEAN);
 CHECK(open_h("/Films/missing",SSH_FXF_WRITE|SSH_FXF_TRUNC,h)==SSH_FX_NO_SUCH_FILE);
 CHECK(!SH->wrong_mark && !access(MNT "/Films/a.srt",F_OK));
 CHECK(!stop());ub_sftp_test_writes=-1;
}
/* A writable open that creates nothing: a busy file is an ordinary refusal, a failed transfer pauses writes
 * even when the library answers success, and the handle it returned is closed once. */
static void plain_open_fault(void) {
 handle h;
 ub_sftp_test_writes=1;
 for (int i=1;i<=3;i++) {
  world(); start(); init();
  SH->fault_open=i;
  CHECK(open_h("/Films/a.srt",SSH_FXF_WRITE,h)==SSH_FX_FAILURE);
  CHECK(mark_now()==(i==1 ? UB_USB_CLEAN : UB_USB_FAILED) && !SH->files_open && SH->closes==(i==3));
  SH->fault_open=0;
  CHECK(open_h("/Films/a.srt",SSH_FXF_WRITE,h)==(i==1 ? SSH_FX_OK : SSH_FX_PERMISSION_DENIED));
  CHECK(open_h("/Films/a.srt",SSH_FXF_READ,h)==SSH_FX_OK);
  CHECK(!stop() && !SH->files_open);
 }
 ub_sftp_test_writes=-1;
}
static void async_packet(void) {
 handle h;
 world(); ub_sftp_test_writes=1; start(); init();
 CHECK(!open_h("/Films/b",SSH_FXF_WRITE|SSH_FXF_CREAT,h) && !SH->wrong_mark);
 SH->fault_write=1;
 CHECK(write_op(h,0,"x",1)==SSH_FX_FAILURE && mark_now()==UB_USB_CLEAN);
 SH->fault_write=0;
 CHECK(write_op(h,0,"x",1)==SSH_FX_OK);
 int fd=open(ROOT UB_UFS_LOCK_PATH,O_RDWR);
 CHECK(fd>=0 && !ub_usb_pending(fd,1));
 CHECK(write_op(h,1,"y",1)!=SSH_FX_OK && mark_now()==UB_USB_PENDING);
 CHECK(!ub_usb_pending(fd,0) && !ub_usb_failed(fd));
 CHECK(write_op(h,1,"z",1)!=SSH_FX_OK && close_op(h)==SSH_FX_OK);
 CHECK(!stop());close(fd);file_is("Films/b","x");ub_sftp_test_writes=-1;
}
static void close_eof(void) {
 handle h;
 world(); ub_sftp_test_writes=1; start(); init();
 CHECK(!open_h("/Films/a.srt",SSH_FXF_WRITE,h));
 SH->fault_close=1;
 CHECK(!stop() && mark_now()==UB_USB_FAILED && !SH->files_open && SH->closes==1);
 SH->fault_close=0;
 start();init();
 CHECK(path_op(SSH_FXP_REMOVE,"/Films/a.srt")!=SSH_FX_OK);
 CHECK(!open_h("/Films/a.srt",SSH_FXF_READ,h) && close_op(h)==SSH_FX_OK && !stop());
 ub_sftp_test_writes=-1;
}
static void fresh_identity(void) {
 handle h;
 ub_sftp_test_writes=1;
 for (int i=2;i<=4;i++) {
  world(); start();init();
  CHECK(!open_h("/Films/a.srt",SSH_FXF_WRITE,h));
  SH->fault_write=i;
  CHECK(write_op(h,0,"a",1)!=SSH_FX_OK && mark_now()==(i==4 ? UB_USB_CLEAN : UB_USB_FAILED));
  CHECK(!stop() && !SH->files_open && SH->closes==1);
 }
 ub_sftp_test_writes=-1;
}
static void sync_result(void) {
 handle h;
 world(); ub_sftp_test_writes=1; start(); init();
 SH->sync=(int)0xffffd7bdu;
 CHECK(open_h("/Films/b",SSH_FXF_WRITE|SSH_FXF_CREAT,h)==SSH_FX_FAILURE);
 CHECK(mark_now()==UB_USB_FAILED && !SH->files_open && SH->closes==1);
 CHECK(!stop());ub_sftp_test_writes=-1;
}
int main(void) {
 SH = mmap(0, sizeof *SH, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
 if (SH == MAP_FAILED) return 2;
 TP = mmap(0, sizeof *TP, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANONYMOUS, -1, 0);
 if (TP == MAP_FAILED) return 2;
 ub_sftp_root = ROOT;
 signal(SIGPIPE, SIG_IGN);
 UB_CASE(0, old_handle); UB_CASE(0, contended_packet); UB_CASE(0, plain_open_fault); UB_CASE(0, replace_pair); UB_CASE(0, protected_wait); UB_CASE(0, resume_before_open); UB_CASE(0, async_packet); UB_CASE(0, close_eof);
 UB_CASE(0, fresh_identity); UB_CASE(0, sync_result);
 UB_CASE(0, test_policy);
 UB_CASE(0, test_listing);
 UB_CASE(0, test_gate);
 UB_CASE(0, test_readonly);
 UB_CASE(0, test_lockrule);
 UB_CASE(0, test_identity);
 UB_CASE(0, test_slots);
 UB_CASE(0, test_seek);
 UB_CASE(0, test_posix_rename);
 UB_CASE(0, test_posix_ci);
 UB_CASE(0, test_ramread);
 UB_CASE(0, test_malformed);
 UB_CASE(0, test_term);
 UB_CASE(0, test_protect);
 UB_CASE(0, test_facts_wait);
 UB_CASE(0, test_facts_bus);
 UB_CASE(0, test_create_modes);
 if (ub_case_finish()) failures++;
 printf("sftp_server_test %s (%d failures): policy, listing, gate, readonly, lockrule (M1), identity, slots, seek, posix_rename, posix_ci, ramread (M7-a), malformed, term, protect (M4), facts_wait, facts_bus, create_modes\n",
        failures ? "FAILED" : "passed", failures);
 return failures != 0;
}
