/* ub-sftp-ufs: the SFTP version 3 server of Helper's [sftp] module (with Helper's modules), one process per
 * authenticated session. The SFTP-only Dropbear instance (-U, tools/ssh/patch_dropbear.py) runs it for the
 * "sftp" subsystem with the session on stdin/stdout; engage writes it to UB_BUS_SFTP_TOOL (0700).
 *
 * The stick changes only through the player's own libufs.so (the same calls and rules as the store's tool
 * tools/ufs/ufs3.c: any nonzero result is a failure, UB_UFS_ENOENT is "no such name"), every path through
 * the policy first (tools/sftp/sftp_policy.h: hidden, read-only, user).
 *
 * The stick store, picker and server share the lock at UB_UFS_LOCK_PATH. The server opens the existing file
 * without creating or removing it: LOCK_EX for every writable open, remove, rename (with UFS_SyncMedia), mkdir
 * and rmdir; LOCK_SH for a folder snapshot (UFS_CloseDir before the unlock) and a path stat. A data write reads
 * the lock's two bytes and takes LOCK_SH only while a change is pending, to read them again. DFAT invalidates a
 * parent folder only for create/truncate opens, unlink, mkdir and rmdir (libufs 0x2834c5a4 FAT32, 0x2834da20
 * exFAT; 1.82 = 1.85; confirmed), and its own semaphore serialises the calls. A lock is polled every 10 ms for
 * at most 5 s.
 *
 * The stick's identity (sysfs) is pinned at the start and compared before and after every libufs call; a
 * difference closes every handle of the session and ends each later operation with "USB stick removed or
 * changed": bytes of one stick never reach another. When the store withdraws its verification or states another
 * attachment, the files open for writing are closed at once and their handles stay invalid: a client that still
 * holds one must open the file again, and its old handle never reaches a file opened later.
 *
 * Helper's own readable files (tier READONLY) of at most RAM_MAX bytes (every store document: UB_STORE_DOMAIN_MAX
 * is 96 KiB) are read whole into the handle's RAM at OPEN, under LOCK_SH, and their libufs handle closed before the
 * answer. DFAT refuses to rename open files, so the client holds only the RAM copy during a store rename.
 * Larger files (sub/engage, a long archived log) are read from the stick as user files are.
 *
 * The files External Audio plays (with Helper's modules) are protected: apl_bdv states every file it still reads
 * raw, engage publishes the set (UB_SFTP_PROTECTED_TOPIC, platform/bus/aud_protect.h), and here a remove, an open for
 * writing, a write through an earlier handle, or a posix-rename onto such a file is refused ("File is in use by
 * External Audio until you leave the disc": apl_bdv keeps a played file bound to its reserve after Off, STOP and its
 * end, and stock may reopen it from there, until another pick on that reserve or the disc's playback session closes);
 * renaming it or a folder above it is allowed (a rename moves no clusters). The set counts only when it
 * is known, complete, fits and names the attachment the STORE STATE names; otherwise each of those ops on a user
 * file is refused ("File may be playing"). A name matches in any ASCII case, or as the 8.3 short name of the
 * protected one.
 *
 * Writes (open for writing, write, remove, rename, mkdir, rmdir) need engage's word: the SYSTEM topic's
 * READ_ONLY fact clear (engage's [sftp] states it: the store's write gate, this storage set in
 * UB_SFTP_WRITE_SETS, a verified stick) and the STORE STATE topic VERIFIED with the write gate open, on a live
 * link (role SFTP, subscribe only). Anything missing: read-only (fail closed).
 *
 * A read or write at another offset than the handle's position moves it first (UFS_Seek, whence SET, 64-bit
 * offset, the new position in a 64-bit out value; libufs 0x2839431c -> DFAT 0x2833f348, 1.82 = 1.85, confirmed):
 * resuming a download or an upload. A write never starts past the file's end (nothing fills a gap). An open with
 * APPEND (OpenSSH's put -a) writes every packet at the file's end, whatever its offset (SFTP v3 ignores it there). Extension
 * posix-rename@openssh.com replaces an existing user file (the old one is moved aside, the rename made, the old
 * one removed; only a verified refusal permits putting it back).
 *
 * Limits (each answered with a plain status, nothing half done): a size change other than to the file's end is
 * refused (UFS_FTruncate reopens the file by path: not used; truncate to empty comes from an open with
 * truncate); links, times and statvfs are not offered. At most UB_SFTP_SESSIONS sessions at once (slot
 * locks in the RAM folder). */
#define _GNU_SOURCE   /* ppoll */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/file.h>
#include <time.h>
#include <unistd.h>
#include "platform/store/ufs_abi.h"
#include "platform/store/ident.h"
#include "platform/store/raw.h"
#include "platform/store/usb_lock.h"
#include "platform/store/writer.h"
#include "platform/store/store_wire.h"
#include "platform/supervisor/system_wire.h"
#include "platform/bus/bus.h"
#include "platform/bus/ops.h"
#include "platform/log/log.h"
#include "tools/sftp/sftp_policy.h"
#include "tools/sftp/sftp_wire.h"
#include "platform/store/libufs_wrap.h"
#include "platform/bus/aud_protect.h"

typedef unsigned int u32;
typedef unsigned long long u64;

#define UB_SFTP_SESSIONS 4u
#define FILES 4u            /* open files per session: 4 sessions x 4 = 16 of DFAT's 192 slots */
#define DIRS 4u             /* folder snapshots per session (RAM only) */
#define DIR_ENTRIES 1024u
#define DIR_POOL 49152u
#define LOCK_POLL_MS 10u
#define LOCK_BUDGET_MS 5000u
#define O_RD 0u
#define O_WR 1u
#define O_RW 2u
#define O_CR 0x40u
#define O_TR 0x200u

#ifdef UB_SFTP_TEST
const char *ub_sftp_root = "";            /* the directory standing for "/" (sysfs, the RAM folder) */
int ub_sftp_test_writes = -1;             /* -1: as engage says; 0/1 forced (the test's engage) */
/* with forced writes: engage's facts arrive after this many waits for them (-1: known from the start) */
int ub_sftp_test_facts_after = -1;
/* with forced writes: the test's engage, read at every check (shared memory, so the test can change it during a
 * session): its PROTECTED topic bytes (len 0: no topic yet) and its STORE STATE attachment, through the same decoder
 * and the same decision as engage's; no pointer: a known, empty set */
struct ub_sftp_test_prot { uint32_t store_gen; uint16_t len; uint8_t topic[UB_BUS_BODY_MAX]; };
struct ub_sftp_test_prot *ub_sftp_test_prot;
#else
static const char *const ub_sftp_root = "";
#endif

#define RAM_MAX 131072u       /* a Helper file read whole at OPEN */
#ifdef UB_SFTP_TEST
/* the test's engage: never answering, or answering up to 200 ms late; below the bus client's 1 s HELLO expiry, whose
 * own read of the link would otherwise stand in for the wait's */
#define FACTS_WAIT_MS 800u
#else
#define FACTS_WAIT_MS 5000u   /* a session's first write waits at most this long for engage's first word */
#endif
#define POS_UNKNOWN (~0ull)   /* the handle's position after a failed move: the next read or write moves it again */
/* id: the client's handle, one per open and never repeated in a session, so a handle whose file was retired can
 * never name what its slot holds next. end: size at open, or written to; ram: the bytes are in ram_buf[slot] (no
 * libufs handle) */
struct file { u64 id; int used, write, writable, ram, append; u32 h; u64 pos, end; char path[UB_SP_PATH_MAX + 1]; };
struct dent { uint32_t name, size_lo, size_hi; uint8_t dir, tier, len, pad; };
struct snap { u64 id; int used; unsigned count, next, pool_used; struct dent e[DIR_ENTRIES]; char pool[DIR_POOL]; };
static struct session {
 struct ub_ufs_media pin, volume;
 struct ub_block_io io;
 struct ub_raw_work raw;
 uint32_t boot_lo,boot_hi;
 int qualified, bound, superseded, exclusive, pending, failed;
 int pinned, lost;                   /* lost: the stick changed under the session */
 int lock_fd, inited;
 struct file f[FILES];
 struct snap d[DIRS];
 u64 handles;                        /* given out so far */
 struct ub_bus_client bus;
 int bus_open, link_up, have_sys, have_store, have_prot;
 uint64_t facts_due;                 /* a write before engage's first word waits for it until then (0: never again) */
 int facts_waits;
 uint8_t sftp_flags, media_state, write_gate;
 uint32_t store_gen;                 /* the STORE STATE's attachment */
 struct { uint32_t gen; uint8_t flags, count; uint16_t len[UB_AUD_PROT_SLOTS], at[UB_AUD_PROT_SLOTS]; uint8_t pool[UB_BUS_BODY_MAX]; } prot;
 volatile sig_atomic_t term;
} X;
static uint8_t in_buf[UB_SW_PACKET_MAX + 4], out_buf[UB_SW_DATA_MAX + 2048], stat_buf[UB_UFS_STAT_BYTES] __attribute__((aligned(8)));
static uint8_t dirent_buf[UB_UFS_DIRENT_BYTES] __attribute__((aligned(8))), media_buf[1024] __attribute__((aligned(8)));
static uint8_t ram_buf[FILES][RAM_MAX];
static struct ub_sys_snapshot sys_snap;
struct ub_block_io *ub_writer_io(void) { return &X.io; }
#ifdef UB_SFTP_TEST
void ub_sftp_test_refresh(void);
extern struct ub_ufs_media ub_sftp_test_pin;
#endif
static int out_fd = 1;

static uint64_t now_ms(void *ctx) { struct timespec t; (void)ctx; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000u + (uint64_t)t.tv_nsec / 1000000u; }
static void sleep_ms(unsigned ms) { struct timespec t = {0, (long)ms * 1000000L}; while (nanosleep(&t, &t) && errno == EINTR) {} }
static void logline(const char *what) {
 char b[UB_SP_PATH_MAX+128]; int fd = open(UB_LOG_FILE, O_WRONLY | O_APPEND | O_CLOEXEC), n = snprintf(b, sizeof b, "sftp: %s\n", what);
 if (fd < 0) return;
 if (n > 0 && n < (int)sizeof b && write(fd, b, (size_t)n) < 0) {}
 close(fd);
}

/* ---- the bus: engage's facts ---------------------------------------------------------------------- */
/* The PROTECTED topic's body into the session: known only when it decodes whole with at most one entry per plan
 * (else not known: fail closed). */
static void prot_take(const uint8_t *b, uint16_t n) {
 uint32_t gen, at = UB_PROT_TOPIC_HDR; uint8_t count, flags;
 X.have_prot = 0;
 if (n > sizeof X.prot.pool || ub_prot_topic_get(b, n, &gen, &count, &flags) || count > UB_AUD_PROT_SLOTS) return;
 memcpy(X.prot.pool, b, n);
 for (unsigned i = 0; i < count; i++) { X.prot.len[i] = ub_bus_get16(b + at); X.prot.at[i] = (uint16_t)(at + 2u); at += 2u + X.prot.len[i]; }
 X.prot.gen = gen; X.prot.count = count; X.prot.flags = flags; X.have_prot = 1;
}
/* Keep the first qualified identity (engage's boot, generation, volume) across link loss. Only a fresh OPEN
 * may use a later one, and no writable handle crosses that change. */
static int release_file(struct file *f);
static void bind_volume(const struct ub_store_state_hdr *h) {
 int verified=h->media_state==UB_STORE_M_VERIFIED && ub_ident_sysfs_same(&X.pin,&h->volume);
 if (X.bound && (!verified || h->boot_lo!=X.boot_lo || h->boot_hi!=X.boot_hi ||
     X.store_gen!=h->media_gen || !ub_ufs_media_same(&X.volume,&h->volume))) {
  X.bound=0;
  X.superseded=1;
  for (unsigned i=0;i<FILES;i++) if (X.f[i].used && X.f[i].writable) release_file(&X.f[i]);
 }
 X.store_gen=h->media_gen;
 X.media_state=h->media_state;
 X.write_gate=h->write_gate && !h->write_hold;
 if (verified && !X.bound && X.write_gate) {
  X.volume=h->volume;
  X.boot_lo=h->boot_lo; X.boot_hi=h->boot_hi;
  X.bound=1;
 }
}
static void bus_events(void) {
 struct ub_bus_client_event ev;
 if (!X.bus_open) return;
 while (ub_bus_client_next(&X.bus, &ev)) {
  if (ev.kind == UB_BUS_CEV_LINK) {
   X.link_up = ev.u.link.state == UB_BUS_LINK_READY;
   if (!X.link_up) X.have_sys = X.have_store = X.have_prot = 0;   /* a new engage: nothing is known until it says */
  } else if (ev.kind == UB_BUS_CEV_EVENT && ev.u.event.topic == UB_SYS_TOPIC) {
   if (!ub_sys_topic_get(ev.u.event.body, ev.u.event.body_len, &sys_snap)) { X.have_sys = 1; X.sftp_flags = sys_snap.facts.sftp_flags; }
   else X.have_sys = 0;
  } else if (ev.kind == UB_BUS_CEV_EVENT && ev.u.event.topic == UB_STORE_TOPIC_STATE) {
   struct ub_store_state_hdr h;
   struct ub_store_state_dom doms[UB_STORE_D_MAX];
   if (!ub_store_state_get(ev.u.event.body, ev.u.event.body_len, &h, doms)) { X.have_store = 1; bind_volume(&h); }
   else X.have_store = 0;
  } else if (ev.kind == UB_BUS_CEV_EVENT && ev.u.event.topic == UB_SFTP_PROTECTED_TOPIC) prot_take(ev.u.event.body, ev.u.event.body_len);
 }
}
static void bus_open(void) {
 struct ub_bus_client_cfg cfg;
 memset(&cfg, 0, sizeof cfg);
 cfg.service = UB_BUS_SVC_ENGAGE; cfg.role = UB_BUS_ROLE_SFTP; cfg.server_role = UB_BUS_ROLE_ENGAGE;
 cfg.topics = UB_ENGAGE_SUB_SYSTEM | UB_ENGAGE_SUB_STORE_STATE | UB_ENGAGE_SUB_PROTECTED; cfg.now = now_ms;
 X.bus_open = !ub_bus_client_open(&X.bus, &cfg);
 bus_events();
}
/* engage's facts a write needs, all of them stated on a live link */
static int facts_known(void) {
#ifdef UB_SFTP_TEST
 if (ub_sftp_test_writes >= 0) return ub_sftp_test_facts_after < 0 || X.facts_waits >= ub_sftp_test_facts_after;
#endif
 return X.link_up && X.have_sys && X.have_store && X.have_prot;
}
/* One wait for engage's word on the bus: its descriptors until the client's next deadline or until. */
static void facts_pump(uint64_t until) {
 struct pollfd pf[4]; struct ub_bus_watch w[4]; unsigned nw; uint64_t now = now_ms(0), dl; int t;
 X.facts_waits++;
#ifdef UB_SFTP_TEST
 if (ub_sftp_test_writes >= 0) return;
#endif
 if (!X.bus_open) { X.facts_due = 0; return; }
 nw = ub_bus_client_watch(&X.bus, w, 4);
 dl = ub_bus_client_deadline(&X.bus);
 if (dl > until) dl = until;
 t = dl <= now ? 0 : (int)(dl - now);
 for (unsigned i = 0; i < nw; i++) { pf[i].fd = w[i].fd; pf[i].events = w[i].events; pf[i].revents = 0; }
 { struct timespec ts = {t / 1000, (long)(t % 1000) * 1000000L};   /* the op's signal mask stays (no new import) */
   if (ppoll(pf, nw, &ts, 0) < 0 && errno != EINTR) { X.facts_due = 0; return; } }
 for (unsigned i = 0; i < nw; i++) if (pf[i].revents) ub_bus_client_dispatch(&X.bus, pf[i].fd, pf[i].revents);
 ub_bus_client_tick(&X.bus);
 bus_events();
}
/* A session's link and engage's first topics are still on their way when a client's first packets arrive (a client
 * connects, authenticates and writes within milliseconds; engage answers within its loop). A write then waits for
 * engage's word, once per session and at most until facts_due (FACTS_WAIT_MS from the start); after that, or once
 * known, nothing waits, and whatever is not known refuses the write (fail closed). */
static void facts_await(void) {
 while (X.facts_due && !facts_known() && now_ms(0) < X.facts_due) facts_pump(X.facts_due);
 X.facts_due = 0;
}
static int writes_allowed(void) {
#ifdef UB_SFTP_TEST
 if (ub_sftp_test_writes >= 0) return facts_known() ? ub_sftp_test_writes : 0;
#endif
 return X.link_up && X.have_sys && X.have_store && !(X.sftp_flags & UB_SYS_SFTP_F_READ_ONLY) &&
        X.bound && X.media_state == UB_STORE_M_VERIFIED && X.write_gate;
}

/* ---- the stick: identity, lock, libufs ------------------------------------------------------------ */
static int lock_take(int mode);
static void lock_give(void);
/* A failed change must be classified before the next libufs call. Only definitive removal of this
 * disk, or another host number, spares the failed mark (byte F of the USB lock, platform/store/usb_lock.h). */
static int removed(void) {
 struct ub_ufs_media m;
 int st=ub_ident_sysfs(ub_sftp_root,&m);
 return st==UB_IDENT_NONE || (st==UB_IDENT_READABLE &&
  (m.disk!=X.pin.disk || ((m.flags & X.pin.flags & UB_UFS_ID_HOST) && m.host_no!=X.pin.host_no)));
}
static int change_result(int rc, int opening) {
 if (!rc) return 0;
 switch ((u32)rc) {
 case 0xffffd886u: case 0xffffd825u: case 0xffffd824u: case 0xffffd7bfu:
 case 0xffffd7c1u: case 0xffffd75fu: case 0xffffd88bu: case 0xffffd826u:
 case 0xffffd7c3u: case 0xffffd7c0u: case 0xffffd7beu: case 0xa415u: return rc;
 case 0xffffd884u: case 0xffffd827u: if (opening) return rc;
 }
 if (removed()) X.lost=1;
 else {
  X.failed=1;
  if (ub_usb_failed(X.lock_fd)) {
   logline("USB write failed and the failure mark could not be written");
   if (X.pending) X.pending=0; /* leave the in-progress mark (P) for the next lock holder */
   else if (!X.exclusive && !lock_take(LOCK_EX)) {
    if (ub_usb_failed(X.lock_fd)) logline("USB failure mark still unavailable");
    lock_give();
   }
  } else logline("USB writes paused after an uncertain change");
 }
 return rc;
}
static int release_file(struct file *f) {
 int rc;
 f->used=0;
 if (f->ram) return 0;
 rc=UB_TRANSFER(UFS_Close(f->h));
 if (f->writable && change_result(rc,0)) logline("USB writable close failed");
 return rc;
}
static void drop_handles(void) {
 for (unsigned i=0;i<FILES;i++) if (X.f[i].used) release_file(&X.f[i]);
 for (unsigned i=0;i<DIRS;i++) X.d[i].used=0;
}
/* 1 when the pinned stick is still the one in the player (and libufs knows a medium); else the session
 * loses its handles once and stays lost. */
static int same_stick(void) {
 struct ub_ufs_media now;
 if (!X.pinned || X.lost) { drop_handles(); return 0; }
 if (ub_ident_sysfs(ub_sftp_root, &now) != UB_IDENT_READABLE || !ub_ident_sysfs_same(&X.pin, &now) ||
     UB_TRANSFER(UFS_GetMediaInfo("/mnt/usb", media_buf))) {
  X.lost = 1; drop_handles(); logline("the USB stick changed: every handle closed");
  return 0;
 }
 return 1;
}
#ifdef UB_SFTP_TEST
void ub_sftp_test_lock_hook(int mode);   /* the lock is held, nothing decided yet */
#define LOCK_SEEN(mode) ub_sftp_test_lock_hook(mode)
#else
#define LOCK_SEEN(mode) ((void)0)
#endif
static int lock_take(int mode) {
 unsigned waited = 0;
 if (X.lock_fd < 0) return -1;
 for (;;) {
  if (!flock(X.lock_fd, mode | LOCK_NB)) { LOCK_SEEN(mode); return 0; }
  if (errno != EWOULDBLOCK && errno != EINTR) return -1;
  if (waited >= LOCK_BUDGET_MS) return -1;
  sleep_ms(LOCK_POLL_MS); waited += LOCK_POLL_MS;
 }
}
#ifdef UB_SFTP_TEST
int ub_sftp_test_unlock_hook(void);   /* the test's view of every unlock (a folder handle still open is the breach) */
#define UNLOCK_SEEN() (void)ub_sftp_test_unlock_hook()
#else
#define UNLOCK_SEEN() ((void)0)
#endif
static void lock_give(void) { UNLOCK_SEEN(); if (X.lock_fd >= 0) (void)flock(X.lock_fd, LOCK_UN); }
static int stat_path(const char *p, int *is_dir, u64 *size) {
 int rc;
 memset(stat_buf, 0, sizeof stat_buf);
 rc = UB_TRANSFER(UFS_Stat(p, stat_buf));
 if (rc) return rc;
 *is_dir = (ub_ufs_get32(stat_buf + UB_UFS_STAT_MODE_OFF) & UB_UFS_S_IFMT) == UB_UFS_S_IFDIR;
 *size = (u64)ub_ufs_get32(stat_buf + UB_UFS_STAT_SIZE_OFF) | (u64)ub_ufs_get32(stat_buf + UB_UFS_STAT_SIZE_OFF + 4) << 32;
 return 0;
}

/* ---- replies -------------------------------------------------------------------------------------- */
static int send_all(const uint8_t *b, uint32_t n) {
 while (n) { ssize_t w = write(out_fd, b, n); if (w < 0 && errno == EINTR) continue; if (w <= 0) return -1; b += w; n -= (uint32_t)w; }
 return 0;
}
static void finish(struct ub_sw_out *o) { uint32_t n; if (!ub_sw_end(o, &n) && send_all(out_buf, n)) X.term = 1; }
static void status(uint32_t id, uint32_t code, const char *msg) {
 struct ub_sw_out o;
 ub_sw_begin(&o, out_buf, sizeof out_buf, SSH_FXP_STATUS);
 ub_sw_put_u32(&o, id); ub_sw_put_u32(&o, code); ub_sw_put_str(&o, msg, (uint32_t)strlen(msg)); ub_sw_put_str(&o, "en", 2);
 finish(&o);
}
static void put_attrs(struct ub_sw_out *o, int is_dir, u64 size, int tier) {
 uint32_t perm = is_dir ? (tier == UB_SP_USER ? 040755u : 040555u) : (tier == UB_SP_USER ? 0100644u : 0100444u);
 ub_sw_put_u32(o, SSH_FILEXFER_ATTR_SIZE | SSH_FILEXFER_ATTR_PERMISSIONS);
 ub_sw_put_u64(o, size); ub_sw_put_u32(o, perm);
}
static void ufs_status(uint32_t id, int rc) {
 char m[48];
 if (rc == UB_UFS_ENOENT) { status(id, SSH_FX_NO_SUCH_FILE, "No such file"); return; }
 snprintf(m, sizeof m, "USB stick error %d", rc);
 status(id, SSH_FX_FAILURE, m);
}

/* ---- the files External Audio plays --------------------------------------------------------------------- */
/* rel (a stick path below /mnt/usb, no leading '/') names p[0..n): the same number of names, each equal in any ASCII
 * case or the client's an 8.3 short name standing for the protected one (the target bit only). */
static int prot_match(const char *rel, const uint8_t *p, unsigned n) {
 const char *a = rel; unsigned b = 0;
 for (;;) {
  char x[256], y[256]; unsigned i = 0, k = 0;
  while (*a && *a != '/') { if (i < 255) x[i++] = *a; a++; }
  while (b < n && p[b] != '/') { if (k < 255) y[k++] = (char)p[b]; b++; }
  x[i] = y[k] = 0;
  if (!i || !k) return 0;
  if (!(i == k && ub_un_same_name(x, y)) && !(ub_un_matching_names(x, y) & UB_UN_TARGET)) return 0;
  if (!*a && b == n) return 1;
  if (!*a || b == n) return 0;
  a++; b++;
 }
}
static const char *protected_file(const char *p) {
 const char *rel = p[sizeof UB_SP_ROOT - 1] ? p + sizeof UB_SP_ROOT : "";
#ifdef UB_SFTP_TEST
 if (ub_sftp_test_writes >= 0) {
  static const uint8_t none[UB_PROT_TOPIC_HDR];   /* media_gen 0, no entry, no flag */
  const struct ub_sftp_test_prot *t = ub_sftp_test_prot;
  X.have_store = 1; X.store_gen = t ? t->store_gen : 0;
  if (!t) prot_take(none, sizeof none); else if (t->len) prot_take(t->topic, t->len); else X.have_prot = 0;
 }
#endif
 if (!X.have_prot || !X.have_store || X.prot.flags || X.prot.gen != X.store_gen) {
  return "File may be playing: try again when playback stops";
 }
 for (unsigned i = 0; i < X.prot.count; i++)
  if (prot_match(rel, X.prot.pool + X.prot.at[i], X.prot.len[i])) return "File is in use by External Audio until you leave the disc";
 return 0;
}

static int prot_refuse(uint32_t id,const char *p) {
 const char *why=protected_file(p);
 if (why) status(id,SSH_FX_PERMISSION_DENIED,why);
 return why!=0;
}

/* No client output while the USB lock is held. The one first-facts wait
 * is over. Drain ready input, including revocations that arrived during I/O. */
static int current(const char *protect) {
 facts_pump(now_ms(0));
 if (X.superseded) return 0;
 return X.qualified && !X.failed && writes_allowed() && same_stick() && (!protect || !protected_file(protect));
}
static int exclusive(uint32_t id) {
 if (lock_take(LOCK_EX)) { status(id,SSH_FX_FAILURE,"USB stick busy, try again"); return 0; }
 X.exclusive=1;
 if (current(0) && ub_usb_ready(X.lock_fd)) return 1;
 X.exclusive=0; lock_give();
 status(id,SSH_FX_PERMISSION_DENIED,"USB writes paused or stick changed");
 return 0;
}
static int changing(const char *protect) {
 if (!current(protect)) return 0;
 if (X.pending) return ub_usb_mark(X.lock_fd)==UB_USB_PENDING;
 if (ub_usb_mark(X.lock_fd)!=UB_USB_CLEAN || ub_usb_pending(X.lock_fd,1)) return 0;
 X.pending=1;
 return ub_usb_mark(X.lock_fd)==UB_USB_PENDING;
}
static int finish_change(int rc) {
 if (!same_stick() || X.failed) rc=-1;
 if (X.pending && ub_usb_pending(X.lock_fd,0)) { X.failed=1; rc=-1; logline("USB change mark could not be cleared"); }
 X.pending=X.exclusive=0;
 lock_give();
 return rc;
}
/* A pending change is waited out under LOCK_SH, where only the mark is read again. The bus and the file are
 * looked at after the unlock: a new STATE may close files, and a failed close takes LOCK_EX. */
static int packet_allowed(const struct file *f) {
 if (!current(f->path)) return 0;
 int mark=ub_usb_mark(X.lock_fd);
 if (mark==UB_USB_CLEAN) return 1;
 if (mark!=UB_USB_PENDING || lock_take(LOCK_SH)) return 0;
 mark=ub_usb_mark(X.lock_fd);
 lock_give();
 return mark==UB_USB_CLEAN && current(f->path) && f->used;
}
static int sync_change(void) {
 if (!changing(0)) return -1;
 int rc=change_result(UB_TRANSFER(UFS_SyncMedia("/mnt/usb")),0);
 return rc || !same_stick() ? -1 : 0;
}
typedef char stick_path[UB_SP_PATH_MAX+1];
struct view { int kind; struct ub_vol_name file; };
static int inspect(const char *p, uint32_t avoid, int empty, struct view *f) {
 struct ufs3_raw raw;
 struct ub_vol v;
 uint8_t sector[512];
 uint32_t block;
 if (!current(0) || ub_ident_block_size(ub_sftp_root,X.pin.disk,&block) || block!=512) return 0;
#ifdef UB_SFTP_TEST
 ub_sftp_test_refresh();
#endif
 if (ub_raw_pinned(&X.raw,ub_sftp_root,&X.volume,&raw,&v)) return 0;
 memset(stat_buf,0,sizeof stat_buf);
 int rc=UB_TRANSFER(UFS_Stat(p,stat_buf));
 f->kind=ub_vol_inspect(&v,p+sizeof UB_SP_ROOT,rc,ub_ufs_get32(stat_buf+UB_UFS_STAT_MODE_OFF),
                        ub_ufs_get64(stat_buf+UB_UFS_STAT_SIZE_OFF),avoid,&f->file);
 int ok=f->kind!=UB_VOL_UNKNOWN && (!empty || (f->kind==UB_VOL_DIR && ub_vol_dir_empty(&v,&f->file.entry))) &&
        !ub_vol_check_digest(&v,sector);
 ufs3_raw_close(&raw);
 return ok && current(0);
}
static int matches(const char *p, const struct view *wanted) {
 struct view f;
 if (!inspect(p,0,0,&f)) return 0;
 return !wanted ? f.kind==UB_VOL_ABSENT : f.kind==wanted->kind &&
   f.file.entry.first==wanted->file.entry.first && f.file.entry.size==wanted->file.entry.size;
}
static int free_backup(const char *p, stick_path backup) {
 int n=snprintf(backup,UB_SP_PATH_MAX+1,"%s.sftp-old",p);
 return n>0 && n<=(int)UB_SP_PATH_MAX && ub_sp_tier(backup)==UB_SP_USER && matches(backup,0);
}
/* 1 verified, 0 a clean refusal with the source intact, -1 uncertain. */
static int move_name(const char *a, const char *b, const struct view *f, const char *protect) {
 if (!matches(a,f) || !matches(b,0) || !changing(protect)) return -1;
 int rc=change_result(UB_TRANSFER(UFS_Rename(a,b)),0);
 if (rc) return ub_rename_refused(rc) && matches(a,f) && matches(b,0) ? 0 : -1;
 return !sync_change() && matches(a,0) && matches(b,f) ? 1 : -1;
}
static void backup_reply(uint32_t id, uint32_t code, const char *what, const char *p) {
 char msg[UB_SP_PATH_MAX+96];
 snprintf(msg,sizeof msg,"%s %s",what,p+sizeof UB_SP_ROOT-1);
 logline(msg);
 status(id,code,msg);
}

/* ---- path arguments --------------------------------------------------------------------------------- */
/* The path in the packet, normalised, its tier; 0 when a status was sent. */
static int path_arg(struct ub_sw_cur *c, uint32_t id, char *out, int *tier) {
 uint32_t n; const uint8_t *s = ub_sw_str(c, &n); int r;
 if (!s) { status(id, SSH_FX_BAD_MESSAGE, "Bad message"); return 0; }
 r = ub_sp_normalize((const char *)s, n, out, UB_SP_PATH_MAX + 1);
 if (r == UB_SP_BAD_NAME) { status(id, SSH_FX_FAILURE, "Name contains characters not allowed on FAT/exFAT"); return 0; }
 if (r) { status(id, SSH_FX_FAILURE, "Path too long"); return 0; }
 *tier = ub_sp_tier(out);
 if (*tier == UB_SP_HIDDEN) { status(id, SSH_FX_NO_SUCH_FILE, "No such file"); return 0; }
 return 1;
}
/* The checks every stick operation makes before it calls libufs; write: it changes the stick. */
static int may(uint32_t id, int write, int tier) {
 if (!X.pinned) { status(id, SSH_FX_FAILURE, "No USB stick"); return 0; }
 if (!same_stick()) { status(id, SSH_FX_FAILURE, "USB stick removed or changed"); return 0; }
 if (write && tier != UB_SP_USER) { status(id, SSH_FX_PERMISSION_DENIED, "Helper files are read-only"); return 0; }
 if (write) facts_await();
 if (write && (!X.qualified || X.failed || !writes_allowed())) { status(id, SSH_FX_PERMISSION_DENIED, "Stick is read-only"); return 0; }
 return 1;
}
static void virt(const char *p, char *out, size_t cap) { snprintf(out, cap, "%s", p[sizeof UB_SP_ROOT - 1] ? p + sizeof UB_SP_ROOT - 1 : "/"); }

/* ---- operations ------------------------------------------------------------------------------------- */
static void op_realpath(struct ub_sw_cur *c, uint32_t id) {
 char p[UB_SP_PATH_MAX + 1], v[UB_SP_PATH_MAX + 2]; uint32_t n; const uint8_t *s = ub_sw_str(c, &n); struct ub_sw_out o;
 if (!s || ub_sp_normalize((const char *)s, n, p, sizeof p)) { status(id, SSH_FX_NO_SUCH_FILE, "No such file"); return; }
 virt(p, v, sizeof v);
 ub_sw_begin(&o, out_buf, sizeof out_buf, SSH_FXP_NAME);
 ub_sw_put_u32(&o, id); ub_sw_put_u32(&o, 1); ub_sw_put_str(&o, v, (uint32_t)strlen(v)); ub_sw_put_str(&o, v, (uint32_t)strlen(v)); ub_sw_put_u32(&o, 0);
 finish(&o);
}
static void op_stat(struct ub_sw_cur *c, uint32_t id) {
 char p[UB_SP_PATH_MAX + 1]; int tier, is_dir = 0, rc; u64 size = 0; struct ub_sw_out o;
 if (!path_arg(c, id, p, &tier) || !may(id, 0, tier)) return;
 if (lock_take(LOCK_SH)) { status(id, SSH_FX_FAILURE, "USB stick busy, try again"); return; }
 rc = stat_path(p, &is_dir, &size);
 lock_give();
 if (!same_stick()) { status(id, SSH_FX_FAILURE, "USB stick removed or changed"); return; }
 if (rc) { ufs_status(id, rc); return; }
 ub_sw_begin(&o, out_buf, sizeof out_buf, SSH_FXP_ATTRS); ub_sw_put_u32(&o, id); put_attrs(&o, is_dir, size, tier); finish(&o);
}
static u64 handle_arg(struct ub_sw_cur *c) {
 uint32_t n; const uint8_t *s = ub_sw_str(c, &n); struct ub_sw_cur h;
 if (!s || n != 8) return 0;   /* no handle has id 0 */
 ub_sw_cur_init(&h, s, n);
 return ub_sw_u64(&h);
}
static struct file *file_of(struct ub_sw_cur *c) {
 u64 id = handle_arg(c);
 for (unsigned i = 0; i < FILES; i++) if (X.f[i].used && X.f[i].id == id) return &X.f[i];
 return 0;
}
static struct snap *snap_of(struct ub_sw_cur *c) {
 u64 id = handle_arg(c);
 for (unsigned i = 0; i < DIRS; i++) if (X.d[i].used && X.d[i].id == id) return &X.d[i];
 return 0;
}
static void handle_reply(uint32_t request, u64 *id) {
 struct ub_sw_out o;
 *id = ++X.handles;
 ub_sw_begin(&o, out_buf, sizeof out_buf, SSH_FXP_HANDLE); ub_sw_put_u32(&o, request); ub_sw_put_u32(&o, 8); ub_sw_put_u64(&o, *id); finish(&o);
}
/* A Helper file into slot i's RAM: under LOCK_SH, stat, open, read to the end, close. 1 when the file is larger
 * than RAM_MAX (the caller opens it as any file); 0 when answered (the handle, or a status). */
static int open_ram(uint32_t id, const char *p, unsigned i) {
 int rc, is_dir = 0, ok = 0; u64 size = 0, got = 0; u32 h = 0;
 if (lock_take(LOCK_SH)) { status(id, SSH_FX_FAILURE, "USB stick busy, try again"); return 0; }
 rc = stat_path(p, &is_dir, &size);
 if (!rc && !is_dir && size > RAM_MAX) { lock_give(); return 1; }
 if (!rc && is_dir) { lock_give(); status(id, SSH_FX_FAILURE, "Not a file"); return 0; }
 if (!rc && !(rc = UB_ACQUIRE(UFS_Open(p, O_RD, 0666u, &h),UFS_Close(h)))) {
  for (;;) {
   u64 done = 0;
   if (got == RAM_MAX) break;
   if ((rc = UB_TRANSFER(UFS_Read(h, ram_buf[i] + got, RAM_MAX - got, &done))) || !done || done > RAM_MAX - got) break;
   got += done;
  }
  if (UB_TRANSFER(UFS_Close(h)) && !rc) rc = -1;
  ok = !rc && got == size;   /* the stat's size, read whole: the store does not change it under LOCK_SH */
 }
 lock_give();
 if (!same_stick()) { status(id, SSH_FX_FAILURE, "USB stick removed or changed"); return 0; }
 if (rc) { ufs_status(id, rc); return 0; }
 if (!ok) { status(id, SSH_FX_FAILURE, "The file changed while it was read, try again"); return 0; }
 X.f[i].used = 1; X.f[i].write = X.f[i].writable = 0; X.f[i].ram = 1; X.f[i].pos = 0; X.f[i].end = got; snprintf(X.f[i].path, sizeof X.f[i].path, "%s", p);
 handle_reply(id, &X.f[i].id);
 return 0;
}
static void op_open(struct ub_sw_cur *c, uint32_t id) {
 char p[UB_SP_PATH_MAX + 1]; int tier, rc, is_dir = 0, opened; uint32_t pf; struct ub_sw_attrs a; unsigned i; u32 fl, h = 0; u64 size;
 int write, create;
 if (!path_arg(c, id, p, &tier)) return;
 pf = ub_sw_u32(c); ub_sw_attrs(c, &a);
 if (c->bad) { status(id, SSH_FX_BAD_MESSAGE, "Bad message"); return; }
 write = (pf & (SSH_FXF_WRITE | SSH_FXF_CREAT | SSH_FXF_TRUNC | SSH_FXF_APPEND)) != 0;
 create = (pf & (SSH_FXF_CREAT | SSH_FXF_TRUNC)) != 0;
 if (!may(id, write, tier)) return;
 if (write && (bus_events(), prot_refuse(id, p))) return;
 for (i = 0; i < FILES && X.f[i].used; i++) {}
 if (i == FILES) { status(id, SSH_FX_FAILURE, "Too many open files"); return; }
 /* write access whenever the open changes the stick (a client may create or truncate without WRITE: paramiko's "x" is
  * CREAT|EXCL alone): DFAT refuses read access with O_TRUNC and a create with read access (-10101 at UFS_Open; stock
  * 1.82 = 1.85: mode check 0x2834b7b4 FAT32 / 0x2834b804 exFAT, create 0x2834ba80 / 0x2834cd74). The handle still
  * writes only when the client asked WRITE or APPEND. */
 fl = write ? ((pf & SSH_FXF_READ) ? O_RW : O_WR) : O_RD;
 if (pf & SSH_FXF_CREAT) fl |= O_CR;
 if (pf & SSH_FXF_TRUNC) fl |= O_TR;
 if (!write && tier == UB_SP_READONLY && !open_ram(id, p, i)) return;
 size=0; opened=0;
 if (write) {
  struct view prior;
  stick_path backup;
  int displaced=0;
  if (!exclusive(id)) return;
  rc=-1;
  if (!inspect(p,0,0,&prior) || prior.kind==UB_VOL_DIR) goto done;
  if ((pf & SSH_FXF_EXCL) && prior.kind!=UB_VOL_ABSENT) {
   finish_change(-1); status(id,SSH_FX_FAILURE,"File exists"); return;
  }
  if (prior.kind==UB_VOL_ABSENT && !(fl & O_CR)) { rc=UB_UFS_ENOENT; goto done; }
  if (prior.kind==UB_VOL_SHARED) {
   if (!(fl & O_TR) || !free_backup(p,backup)) goto done;
   displaced=1;
   if (move_name(p,backup,&prior,p)!=1 || !matches(p,0)) goto done;
   fl|=O_CR;
  }
  if (create ? !changing(p) : (!current(p) || ub_usb_mark(X.lock_fd)!=UB_USB_CLEAN)) goto done;
  int native;
  rc=UB_TRANSFER((native=UFS_Open(p,fl,0666u,&h)));
  opened=!native;
  rc=change_result(rc,1);
  if (!rc && create) rc=sync_change();
  if (!rc && (stat_path(p,&is_dir,&size) || is_dir || ((fl&O_TR) && size) || !current(p))) rc=-1;
done:
  if (!same_stick() || X.failed) rc=-1;
  if (rc && opened) { change_result(UB_TRANSFER(UFS_Close(h)),0); opened=0; }
  rc=finish_change(rc);
  if (rc && opened) { change_result(UB_TRANSFER(UFS_Close(h)),0); opened=0; }
  if (displaced) {
   if (rc) { backup_reply(id,SSH_FX_FAILURE,"Open failed. Check backup",backup); return; }
   logline(backup);
  }
 } else {
  rc=UB_ACQUIRE(UFS_Open(p,fl,0666u,&h),UFS_Close(h));
  opened=!rc;
  if (opened && lock_take(LOCK_SH)) { (void)UFS_Close(h); status(id,SSH_FX_FAILURE,"USB stick busy, try again"); return; }
  if (opened) { rc=stat_path(p,&is_dir,&size); lock_give(); }
  if (!same_stick()) rc=-1;
  if (rc && opened) (void)UFS_Close(h);
 }
 if (rc) { ufs_status(id,rc); return; }
 X.f[i].writable=write;
 X.f[i].used = 1; X.f[i].write = (pf & (SSH_FXF_WRITE | SSH_FXF_APPEND)) != 0; X.f[i].ram = 0; X.f[i].append = (pf & SSH_FXF_APPEND) != 0; X.f[i].h = h; X.f[i].pos = 0; X.f[i].end = size; snprintf(X.f[i].path, sizeof X.f[i].path, "%s", p);
 handle_reply(id, &X.f[i].id);
}
static void op_close(struct ub_sw_cur *c, uint32_t id) {
 struct ub_sw_cur again = *c; struct snap *d = snap_of(c); struct file *f; int rc;
 if (d) { d->used = 0; status(id, SSH_FX_OK, "OK"); return; }
 if (!(f = file_of(&again))) { status(id, SSH_FX_FAILURE, "Bad handle"); return; }
 rc = release_file(f);
 if (rc) ufs_status(id, rc); else status(id, SSH_FX_OK, "OK");
}
/* f at off: UFS_Seek with whence SET (0); 0 only when the library answers exactly off (else the position is unknown
 * and the next request moves it again). */
static int seek_to(uint32_t id, struct file *f, u64 off) {
 long long pos = -1; int rc;
 if (off == f->pos) return 0;
 if (off > 0x7fffffffffffffffull) { status(id, SSH_FX_FAILURE, "Offset out of range"); return -1; }
 rc = UB_TRANSFER(UFS_Seek(f->h, (long long)off, 0, &pos));
 if (!same_stick()) { status(id, SSH_FX_FAILURE, "USB stick removed or changed"); return -1; }
 if (rc || pos < 0 || (u64)pos != off) {
  f->pos = POS_UNKNOWN;
  if (rc) ufs_status(id, rc); else status(id, SSH_FX_FAILURE, "Cannot move to that place in the file");
  return -1;
 }
 f->pos = off;
 return 0;
}
static void op_read(struct ub_sw_cur *c, uint32_t id) {
 struct file *f = file_of(c); u64 off = ub_sw_u64(c), done = 0; uint32_t len = ub_sw_u32(c); struct ub_sw_out o; int rc;
 if (c->bad || !f) { status(id, f ? SSH_FX_BAD_MESSAGE : SSH_FX_FAILURE, f ? "Bad message" : "Bad handle"); return; }
 if (!may(id, 0, UB_SP_USER)) return;
 if (off >= f->end) { status(id, SSH_FX_EOF, "End of file"); return; }
 if (f->ram) {
  u64 n = f->end - off < len ? f->end - off : len;
  if (n > UB_SW_DATA_MAX) n = UB_SW_DATA_MAX;
  ub_sw_begin(&o, out_buf, sizeof out_buf, SSH_FXP_DATA); ub_sw_put_u32(&o, id);
  ub_sw_put_str(&o, ram_buf[f - X.f] + off, (uint32_t)n);
  finish(&o);
  return;
 }
 if (seek_to(id, f, off)) return;
 if (len > UB_SW_DATA_MAX) len = UB_SW_DATA_MAX;
 ub_sw_begin(&o, out_buf, sizeof out_buf, SSH_FXP_DATA); ub_sw_put_u32(&o, id); ub_sw_put_u32(&o, 0);
 rc = UB_TRANSFER(UFS_Read(f->h, out_buf + o.n, len, &done));
 if (!same_stick()) { status(id, SSH_FX_FAILURE, "USB stick removed or changed"); return; }
 if (rc) { ufs_status(id, rc); return; }
 if (!done) { status(id, SSH_FX_EOF, "End of file"); return; }
 if (done > len) { status(id, SSH_FX_FAILURE, "USB stick error"); return; }
 /* the DATA string's length, then its bytes already in place */
 out_buf[o.n - 4] = (uint8_t)(done >> 24); out_buf[o.n - 3] = (uint8_t)(done >> 16); out_buf[o.n - 2] = (uint8_t)(done >> 8); out_buf[o.n - 1] = (uint8_t)done;
 o.n += (uint32_t)done; f->pos += done;
 finish(&o);
}
static void op_write(struct ub_sw_cur *c, uint32_t id) {
 struct file *f = file_of(c); u64 off = ub_sw_u64(c), done = 0; uint32_t n; const uint8_t *data = ub_sw_str(c, &n); int rc;
 if (c->bad || !f) { status(id, f ? SSH_FX_BAD_MESSAGE : SSH_FX_FAILURE, f ? "Bad message" : "Bad handle"); return; }
 if (!f->write) { status(id, SSH_FX_PERMISSION_DENIED, "Not open for writing"); return; }
 if (!may(id, 1, UB_SP_USER)) return;
 bus_events();
 if (!f->used) { status(id,SSH_FX_FAILURE,"File handle expired"); return; }
 if (prot_refuse(id, f->path)) return;   /* a handle opened before the file began to play */
 if (f->append) off = f->end;
 if (off > f->end) { status(id, SSH_FX_OP_UNSUPPORTED, "Writing past the end of the file is not supported"); return; }
 if (seek_to(id, f, off)) return;
 if (!packet_allowed(f)) { status(id,SSH_FX_PERMISSION_DENIED,"USB writes paused or stick changed"); return; }
 rc = UB_TRANSFER(UFS_Write(f->h, data, n, &done));
 rc = change_result(done>n ? -1 : rc,0);
 if (!same_stick()) { status(id, SSH_FX_FAILURE, "USB stick removed or changed"); return; }
 if (rc || done != n) {
  f->pos = POS_UNKNOWN;
  if (rc) ufs_status(id, rc); else status(id, SSH_FX_FAILURE, "The USB stick is full, or the file is at the largest size its file system allows");
  return;
 }
 f->pos += n;
 if (f->pos > f->end) f->end = f->pos;
 status(id, SSH_FX_OK, "OK");
}
static void op_fstat(struct ub_sw_cur *c, uint32_t id) {
 struct file *f = file_of(c); int is_dir = 0, rc, tier; u64 size = 0; struct ub_sw_out o;
 if (!f) { status(id, SSH_FX_FAILURE, "Bad handle"); return; }
 tier = ub_sp_tier(f->path);
 if (!may(id, 0, tier)) return;
 if (f->ram) { ub_sw_begin(&o, out_buf, sizeof out_buf, SSH_FXP_ATTRS); ub_sw_put_u32(&o, id); put_attrs(&o, 0, f->end, tier); finish(&o); return; }
 if (lock_take(LOCK_SH)) { status(id, SSH_FX_FAILURE, "USB stick busy, try again"); return; }
 rc = stat_path(f->path, &is_dir, &size);
 lock_give();
 if (rc) { ufs_status(id, rc); return; }
 if (f->write && f->end > size) size = f->end;   /* written bytes not flushed into the entry yet */
 ub_sw_begin(&o, out_buf, sizeof out_buf, SSH_FXP_ATTRS); ub_sw_put_u32(&o, id); put_attrs(&o, is_dir, size, tier); finish(&o);
}
/* SETSTAT/FSETSTAT: permissions, owner and times are accepted without effect (FAT has none of them: clients
 * send them after an upload); a size other than the current one is refused (UFS_FTruncate closes and reopens
 * the file by path with its open flags and restores a 32-bit position, DFAT 0x28341570: not used). */
static void setstat_common(uint32_t id, const char *p, int tier, const struct ub_sw_attrs *a) {
 int is_dir = 0, rc; u64 size = 0;
 if (!(a->flags & SSH_FILEXFER_ATTR_SIZE)) { status(id, SSH_FX_OK, "OK"); return; }
 if (!may(id, 0, tier)) return;
 if (lock_take(LOCK_SH)) { status(id, SSH_FX_FAILURE, "USB stick busy, try again"); return; }
 rc = stat_path(p, &is_dir, &size);
 lock_give();
 if (rc) { ufs_status(id, rc); return; }
 if (size == a->size) status(id, SSH_FX_OK, "OK");
 else status(id, SSH_FX_OP_UNSUPPORTED, "Changing a file's size is not supported");
}
static void op_setstat(struct ub_sw_cur *c, uint32_t id) {
 char p[UB_SP_PATH_MAX + 1]; int tier; struct ub_sw_attrs a;
 if (!path_arg(c, id, p, &tier)) return;
 ub_sw_attrs(c, &a);
 if (c->bad) { status(id, SSH_FX_BAD_MESSAGE, "Bad message"); return; }
 setstat_common(id, p, tier, &a);
}
static void op_fsetstat(struct ub_sw_cur *c, uint32_t id) {
 struct file *f = file_of(c); struct ub_sw_attrs a;
 ub_sw_attrs(c, &a);
 if (!f || c->bad) { status(id, f ? SSH_FX_BAD_MESSAGE : SSH_FX_FAILURE, f ? "Bad message" : "Bad handle"); return; }
 if ((a.flags & SSH_FILEXFER_ATTR_SIZE) && f->write && a.size == f->end) { status(id, SSH_FX_OK, "OK"); return; }
 setstat_common(id, f->path, ub_sp_tier(f->path), &a);
}
/* OPENDIR: the whole folder into RAM under LOCK_SH, its handle closed before the unlock and before the
 * answer; hidden names are never in it. */
static void op_opendir(struct ub_sw_cur *c, uint32_t id) {
 char p[UB_SP_PATH_MAX + 1], child[UB_SP_PATH_MAX + 1]; int tier, rc, is_dir = 0; u64 size = 0; unsigned i, scans = 0; u32 h; struct snap *d;
 if (!path_arg(c, id, p, &tier) || !may(id, 0, tier)) return;
 for (i = 0; i < DIRS && X.d[i].used; i++) {}
 if (i == DIRS) { status(id, SSH_FX_FAILURE, "Too many open folders"); return; }
 d = &X.d[i]; d->count = d->next = d->pool_used = 0;
 if (lock_take(LOCK_SH)) { status(id, SSH_FX_FAILURE, "USB stick busy, try again"); return; }
 rc = stat_path(p, &is_dir, &size);
 if (!rc && !is_dir) { lock_give(); status(id, SSH_FX_FAILURE, "Not a folder"); return; }
 if (!rc) rc = UB_ACQUIRE(UFS_OpenDir(p, &h),UFS_CloseDir(h));
 if (rc) { lock_give(); ufs_status(id, rc); return; }
 while (scans++ < 4 * DIR_ENTRIES) {
  void *res = 0; const char *name = (const char *)dirent_buf + UB_UFS_DIRENT_NAME_OFF; unsigned nl, pl = (unsigned)strlen(p);
  memset(dirent_buf, 0, sizeof dirent_buf);
  rc = UB_TRANSFER(UFS_ReadDir(h, dirent_buf, &res));
  if (rc == UB_UFS_READDIR_SKIP) continue;
  if (rc || !res) break;
  for (nl = 0; nl < UB_UFS_DIRENT_BYTES - UB_UFS_DIRENT_NAME_OFF - 1 && name[nl]; nl++) {}
  if (!nl || nl > 255 || (name[0] == '.' && (nl == 1 || (nl == 2 && name[1] == '.')))) continue;
  if (pl + 1 + nl > UB_SP_PATH_MAX) continue;
  memcpy(child, p, pl); child[pl] = '/'; memcpy(child + pl + 1, name, nl); child[pl + 1 + nl] = 0;
  {
   int t = ub_sp_tier(child);
   struct dent *e;
   if (t == UB_SP_HIDDEN) continue;
   if (d->count == DIR_ENTRIES || d->pool_used + nl > DIR_POOL) break;   /* truncated: the rest is not listed */
   e = &d->e[d->count++];
   e->name = d->pool_used; e->len = (uint8_t)(nl > 255 ? 255 : nl); e->tier = (uint8_t)t; e->dir = dirent_buf[UB_UFS_DIRENT_TYPE_OFF] == UB_UFS_DIRENT_DIR;
   memcpy(d->pool + d->pool_used, name, nl); d->pool_used += nl;
   e->size_lo = e->size_hi = 0;
  }
 }
 if (UB_TRANSFER(UFS_CloseDir(h)) || rc) { lock_give(); status(id,SSH_FX_FAILURE,"Folder read failed"); return; }
 /* sizes of the files, still under the lock (a folder's own size is 0) */
 for (unsigned k = 0; k < d->count; k++) {
  struct dent *e = &d->e[k]; unsigned pl = (unsigned)strlen(p);
  if (e->dir) continue;
  memcpy(child, p, pl); child[pl] = '/'; memcpy(child + pl + 1, d->pool + e->name, e->len); child[pl + 1 + e->len] = 0;
  if (!stat_path(child, &is_dir, &size)) { e->size_lo = (uint32_t)size; e->size_hi = (uint32_t)(size >> 32); }
 }
 lock_give();
 if (!same_stick()) { status(id, SSH_FX_FAILURE, "USB stick removed or changed"); return; }
 d->used = 1;
 handle_reply(id, &d->id);
}
static void op_readdir(struct ub_sw_cur *c, uint32_t id) {
 struct snap *d = snap_of(c); struct ub_sw_out o; uint32_t count = 0, count_at;
 if (!d) { status(id, SSH_FX_FAILURE, "Bad handle"); return; }
 if (d->next >= d->count) { status(id, SSH_FX_EOF, "End of folder"); return; }
 ub_sw_begin(&o, out_buf, sizeof out_buf, SSH_FXP_NAME); ub_sw_put_u32(&o, id); count_at = o.n; ub_sw_put_u32(&o, 0);
 while (d->next < d->count && count < 100 && o.n + 700 < o.cap) {
  const struct dent *e = &d->e[d->next++]; char ln[320]; u64 size = (u64)e->size_hi << 32 | e->size_lo;
  int ll = snprintf(ln, sizeof ln, "%s 1 0 0 %llu Jan  1  2000 %.*s", e->dir ? (e->tier == UB_SP_USER ? "drwxr-xr-x" : "dr-xr-xr-x") : (e->tier == UB_SP_USER ? "-rw-r--r--" : "-r--r--r--"),
                    (unsigned long long)size, (int)e->len, d->pool + e->name);
  ub_sw_put_str(&o, d->pool + e->name, e->len);
  ub_sw_put_str(&o, ln, ll > 0 && ll < (int)sizeof ln ? (uint32_t)ll : 0);
  put_attrs(&o, e->dir, size, e->tier);
  count++;
 }
 out_buf[count_at] = (uint8_t)(count >> 24); out_buf[count_at + 1] = (uint8_t)(count >> 16); out_buf[count_at + 2] = (uint8_t)(count >> 8); out_buf[count_at + 3] = (uint8_t)count;
 finish(&o);
}
/* A single change and its mandatory UFS_SyncMedia, all under the same lock. */
static void op_change(struct ub_sw_cur *c, uint32_t id, int type) {
 stick_path p;
 int tier,rc=-1;
 struct view f;
 if (!path_arg(c,id,p,&tier)) return;
 if (type==SSH_FXP_MKDIR) { struct ub_sw_attrs a; ub_sw_attrs(c,&a); if (c->bad) { status(id,SSH_FX_BAD_MESSAGE,"Bad message"); return; } }
 if (!may(id,1,tier) || (type==SSH_FXP_REMOVE && prot_refuse(id,p)) || !exclusive(id)) return;
 if (!inspect(p,0,type==SSH_FXP_RMDIR,&f)) goto out;
 if (type==SSH_FXP_MKDIR ? f.kind!=UB_VOL_ABSENT :
     type==SSH_FXP_RMDIR ? f.kind!=UB_VOL_DIR : f.kind!=UB_VOL_EMPTY && f.kind!=UB_VOL_LOCAL) {
  if (f.kind==UB_VOL_ABSENT) rc=UB_UFS_ENOENT;
  goto out;
 }
 if (!changing(type==SSH_FXP_REMOVE ? p : 0)) goto out;
 rc=change_result(UB_TRANSFER(type==SSH_FXP_REMOVE ? UFS_Unlink(p) :
                  type==SSH_FXP_MKDIR ? UFS_MkDir(p,0755u) : UFS_RmDir(p)),0);
 if (!rc && (sync_change() || !inspect(p,0,0,&f) || f.kind!=(type==SSH_FXP_MKDIR ? UB_VOL_DIR : UB_VOL_ABSENT))) rc=-1;
out:
 rc=finish_change(rc);
 if (rc) ufs_status(id,rc); else status(id,SSH_FX_OK,"OK");
}
/* An alias identifies an entry by its parent and ordinal before any move.
 * Equal allocation starts alone never prove identity. */
static void rename_request(struct ub_sw_cur *c, uint32_t id, int replace) {
 stick_path a,b,t;
 int ta,tb,rc=-1,retain=0,published=0;
 struct view src,dst;
 const char *why="Cannot verify rename";
 if (!path_arg(c,id,a,&ta) || !path_arg(c,id,b,&tb)) return;
 if (!may(id,1,ta) || !may(id,1,tb) || (replace && prot_refuse(id,b)) || !exclusive(id)) return;
 if (!inspect(a,0,0,&src) || src.kind==UB_VOL_ABSENT) goto out;
 if (replace && !strcmp(a,b)) { rc=0; goto out; }
 if (!inspect(b,0,0,&dst)) goto out;
 int same_parent=src.file.parent==dst.file.parent;
 int alias=dst.kind!=UB_VOL_ABSENT && same_parent && src.file.match==dst.file.match;
 if (dst.kind!=UB_VOL_ABSENT && !replace) { why="A file of that name exists"; goto out; }
 if (!alias && src.kind==UB_VOL_DIR && dst.kind!=UB_VOL_ABSENT) { why="A folder cannot replace a file"; goto out; }
 if (!alias && dst.kind==UB_VOL_DIR) { why="A folder of that name exists"; goto out; }
 if (src.kind==UB_VOL_DIR && !inspect(b,src.file.entry.first,0,&dst)) goto out;
 if (!same_parent && (src.kind==UB_VOL_SHARED || (dst.kind!=UB_VOL_ABSENT && src.file.entry.first &&
      src.file.entry.first==dst.file.entry.first))) goto out;
 if (dst.kind==UB_VOL_ABSENT) {
  rc=move_name(a,b,&src,replace ? b : 0)==1 ? 0 : -1;
  goto out;
 }
 if (!free_backup(b,t)) goto out;
 retain=1;
 int moved=move_name(b,t,&dst,b);
 if (moved!=1) { if (!moved) retain=0; goto out; }
 moved=move_name(alias?t:a,b,alias?&dst:&src,b);
 if (moved!=1) {
  if (!moved && move_name(t,alias?a:b,&dst,b)==1) { retain=0; why="Rename refused. Original kept"; }
  goto out;
 }
 published=1;
 rc=0;
 if (alias) retain=0;
 else if (dst.kind!=UB_VOL_SHARED && matches(t,&dst) && changing(t)) {
  rc=change_result(UB_TRANSFER(UFS_Unlink(t)),0);
  if (!rc) rc=sync_change();
  if (!rc && matches(t,0)) retain=0; else rc=-1;
 }
out:
 rc=finish_change(rc);
 if (retain) backup_reply(id,rc ? SSH_FX_FAILURE : SSH_FX_OK,
              !published ? "Rename uncertain. Check" : rc ? "Published. Check backup" : "Published. Backup retained at",t);
 else status(id,rc ? SSH_FX_FAILURE : SSH_FX_OK,rc ? why : "OK");
}
static void op_rename(struct ub_sw_cur *c, uint32_t id) { rename_request(c,id,0); }
static void op_posix_rename(struct ub_sw_cur *c, uint32_t id) { rename_request(c,id,1); }
static void op_extended(struct ub_sw_cur *c, uint32_t id) {
 static const char posix_rename[] = "posix-rename@openssh.com";
 uint32_t n; const uint8_t *name = ub_sw_str(c, &n);
 if (!name) { status(id, SSH_FX_BAD_MESSAGE, "Bad message"); return; }
 if (n == sizeof posix_rename - 1 && !memcmp(name, posix_rename, n)) { op_posix_rename(c, id); return; }
 status(id, SSH_FX_OP_UNSUPPORTED, "Not supported");
}
static void handle_packet(const uint8_t *p, uint32_t n) {
 struct ub_sw_cur c; uint8_t type; uint32_t id;
 ub_sw_cur_init(&c, p, n);
 type = ub_sw_u8(&c);
 if (type == SSH_FXP_INIT) {
  struct ub_sw_out o;
  ub_sw_begin(&o, out_buf, sizeof out_buf, SSH_FXP_VERSION); ub_sw_put_u32(&o, 3);
  ub_sw_put_str(&o, "posix-rename@openssh.com", 24); ub_sw_put_str(&o, "1", 1);
  finish(&o);
  return;
 }
 id = ub_sw_u32(&c);
 if (c.bad) { X.term = 1; return; }   /* not even an id: the session is broken */
 switch (type) {
 case SSH_FXP_REALPATH: op_realpath(&c, id); break;
 case SSH_FXP_STAT: case SSH_FXP_LSTAT: op_stat(&c, id); break;
 case SSH_FXP_FSTAT: op_fstat(&c, id); break;
 case SSH_FXP_OPEN: op_open(&c, id); break;
 case SSH_FXP_CLOSE: op_close(&c, id); break;
 case SSH_FXP_READ: op_read(&c, id); break;
 case SSH_FXP_WRITE: op_write(&c, id); break;
 case SSH_FXP_SETSTAT: op_setstat(&c, id); break;
 case SSH_FXP_FSETSTAT: op_fsetstat(&c, id); break;
 case SSH_FXP_OPENDIR: op_opendir(&c, id); break;
 case SSH_FXP_READDIR: op_readdir(&c, id); break;
 case SSH_FXP_REMOVE: case SSH_FXP_MKDIR: case SSH_FXP_RMDIR: op_change(&c, id, type); break;
 case SSH_FXP_RENAME: op_rename(&c, id); break;
 case SSH_FXP_EXTENDED: op_extended(&c, id); break;
 default: status(id, SSH_FX_OP_UNSUPPORTED, "Not supported"); break;
 }
}

/* ---- the session ------------------------------------------------------------------------------------ */
static void on_term(int sig) { (void)sig; X.term = 1; }
static int take_slot(void) {
 char path[96];
 for (unsigned i = 0; i < UB_SFTP_SESSIONS; i++) {
  int fd;
  snprintf(path, sizeof path, "%s/tmp/.ub820_sftp/slot%u", ub_sftp_root, i);
  fd = open(path, O_RDWR | O_CREAT | O_CLOEXEC | O_NOFOLLOW, 0600);
  if (fd < 0) continue;
  if (!flock(fd, LOCK_EX | LOCK_NB)) return fd;   /* held until the process ends */
  close(fd);
 }
 return -1;
}
#ifdef UB_SFTP_TEST
int ub_sftp_session(int in, int out);
int ub_sftp_session(int in, int out)
#else
static int ub_sftp_session(int in, int out)
#endif
{
 uint32_t have = 0;
 char lock_path[160];
 sigset_t stop_sigs, waiting;
 out_fd = out;
 memset(&X, 0, sizeof X); X.lock_fd = -1;
 if (take_slot() < 0) { logline("a fifth session was refused (at most 4)"); return 2; }
 signal(SIGPIPE, SIG_IGN); signal(SIGTERM, on_term); signal(SIGHUP, on_term);
 /* SIGTERM and SIGHUP (Off, the client gone) are taken only while the session waits for its client (ppoll): never
  * inside a libufs call, whose semaphore wait a signal would cut short. */
 sigemptyset(&stop_sigs); sigaddset(&stop_sigs, SIGTERM); sigaddset(&stop_sigs, SIGHUP);
 sigprocmask(SIG_BLOCK, &stop_sigs, &waiting);
 sigdelset(&waiting, SIGTERM); sigdelset(&waiting, SIGHUP);
 int prepared=ub_writer_prepare();
 if (prepared==UB_INDETERMINATE) return 2;
 X.qualified=prepared==UB_APPLIED;
 X.inited = !UB_TRANSFER(UFS_Init());
 X.pinned = X.inited && ub_ident_sysfs(ub_sftp_root, &X.pin) == UB_IDENT_READABLE && !UB_TRANSFER(UFS_GetMediaInfo("/mnt/usb", media_buf));
 snprintf(lock_path, sizeof lock_path, "%s%s", ub_sftp_root, UB_UFS_LOCK_PATH);
 X.lock_fd = open(lock_path, O_RDWR | O_CLOEXEC | O_NOFOLLOW);   /* engage's inode: never created here */
#ifdef UB_SFTP_TEST
 if (ub_sftp_test_writes>=0) X.volume=ub_sftp_test_pin;
#endif
 bus_open();
 X.facts_due = now_ms(0) + FACTS_WAIT_MS;
 logline(X.pinned ? "session started" : "session started without a readable USB stick");
 while (!X.term) {
  struct pollfd pf[1 + 4]; struct ub_bus_watch w[4]; unsigned nw = X.bus_open ? ub_bus_client_watch(&X.bus, w, 4) : 0;
  uint64_t dl = X.bus_open ? ub_bus_client_deadline(&X.bus) : 0, now = now_ms(0);
  int timeout = !X.bus_open ? -1 : dl <= now ? 0 : dl - now > 1000 ? 1000 : (int)(dl - now);
  struct timespec ts = {timeout / 1000, (long)(timeout % 1000) * 1000000L};
  pf[0].fd = in; pf[0].events = POLLIN; pf[0].revents = 0;
  for (unsigned i = 0; i < nw; i++) { pf[1 + i].fd = w[i].fd; pf[1 + i].events = w[i].events; pf[1 + i].revents = 0; }
  if (ppoll(pf, 1 + nw, timeout < 0 ? 0 : &ts, &waiting) < 0 && errno != EINTR) break;
  if (X.term) break;
  for (unsigned i = 0; i < nw; i++) if (pf[1 + i].revents) ub_bus_client_dispatch(&X.bus, pf[1 + i].fd, pf[1 + i].revents);
  if (X.bus_open) { ub_bus_client_tick(&X.bus); bus_events(); }
  if (pf[0].revents & (POLLIN | POLLHUP | POLLERR)) {
   ssize_t r = read(in, in_buf + have, sizeof in_buf - have);
   if (r < 0 && errno == EINTR) continue;
   if (r <= 0) break;                                  /* the client went: the session ends */
   have += (uint32_t)r;
   for (;;) {
    uint32_t len;
    if (X.term || have < 4) break;
    len = (uint32_t)in_buf[0] << 24 | (uint32_t)in_buf[1] << 16 | (uint32_t)in_buf[2] << 8 | in_buf[3];
    if (!len || len > UB_SW_PACKET_MAX) { X.term = 1; break; }   /* not SFTP: the session ends */
    if (have < 4 + len) break;
    X.superseded=0; /* a new request may bind to the replacement, an active one cannot */
    handle_packet(in_buf + 4, len);
    if (have>4+len) {
     struct timespec zero={0};
     (void)ppoll(0,0,&zero,&waiting); /* deliver a pending Off between buffered packets */
    }
    if (X.bus_open) bus_events();
    memmove(in_buf, in_buf + 4 + len, have - 4 - len); have -= 4 + len;
   }
  }
 }
 drop_handles();
 if (X.lock_fd >= 0) close(X.lock_fd);
 if (X.bus_open) ub_bus_client_close(&X.bus);
 logline("session ended");
 return 0;
}

#ifndef UB_SFTP_TEST
/* Entry: the C runtime through the player's own __libc_start_main (no start files of the build machine's libc). */
extern int __libc_start_main(int (*main)(int, char **, char **), int argc, char **argv, void (*init)(void), void (*fini)(void),
                             void (*rtld_fini)(void), void *stack_end);
int sftp_entry(int argc, char **argv, char **envp);
int sftp_entry(int argc, char **argv, char **envp) { (void)argc; (void)argv; (void)envp; return ub_sftp_session(0, 1); }
__asm__(
 ".text\n.arm\n.align 2\n.global _start\n.type _start,%function\n"
 "_start:\n"
 " mov fp, #0\n"
 " mov lr, #0\n"
 " pop {r1}\n"
 " mov r2, sp\n"
 " push {r2}\n"
 " push {r0}\n"
 " mov r3, #0\n"
 " push {r3}\n"
 " ldr r0, =sftp_entry\n"
 " bl __libc_start_main\n"
 " udf #0\n"
 ".ltorg\n"
);
#endif
