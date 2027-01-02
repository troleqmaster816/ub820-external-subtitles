/* The ufs tool's interface with the store.
 *
 * tools/ufs/ufs3.c (linked against the player's libc 2.20 and libufs, no libc
 * headers; built with the project include root) and platform/store/store.c
 * (engage) both include this header, so it is freestanding: <stdint.h> and
 * <stddef.h> only, no division, no syscalls.
 *
 * One child process = one run = 1..UB_UFS_OPS_MAX ops in one MODE, all against
 * the one attachment named by the expected identity:
 *   mode "r" (readable): every check is the sysfs CONTINUITY check (sysfs
 *     sample, vendor presence, sysfs sample: disk, host number, size); it never
 *     opens /dev/sdX; allowed ops: probe, read, load without the .old fallback;
 *   mode "v" (verified): every check compares the full identity (sysfs plus the
 *     raw volume record read from /dev/sdX); the run's first check is the full
 *     TIE (plus the anchor comparison, below) and records P_PROBE; all
 *     ops allowed. An expected identity without UB_UFS_ID_VOLUME is accepted in
 *     mode v only for a run whose first op is probe: that probe DISCOVERS the
 *     volume (sysfs sample, raw locate, vendor presence, tie, full sample) and
 *     reports it with P_VOLUME right before P_PROBE (every raw disk read
 *     happens in this child, never in engage).
 * The child:
 *   - calls UFS_Init only when the first op needs the provider (a write's size
 *     check comes first); UFS_Init failing writes no record and exits
 *     UB_UFS_NO_LAYER;
 *   - checks before UFS_Init that fd UB_UFS_FD_LOCK is the store's lock (same
 *     inode as UB_UFS_LOCK_PATH, flock(LOCK_EX|LOCK_NB) succeeds on it) and fd
 *     UB_UFS_FD_RECORDS a FIFO, and every argv path; else exits UB_UFS_USAGE;
 *   - ignores SIGPIPE. Before any run containing a mutation the tool
 *     requires a qualified writer and a clear USB lock. It stops the run
 *     on every failed mutation, also without an explicit stop flag;
 *   - checks before every path-resolved provider call, after every handle-bound
 *     sequence, and after its last call; a failed check ends its provider calls;
 *     a presence step is one bracket: one check
 *     before its first call and one after its last, like a handle-bound sequence;
 *     its calls (UFS_Stat, a raw walk of the parent folder) have no effect on the
 *     stick;
 *   - never retries a provider call (the store's job backoff is the
 *     retry); every nonzero libufs result is a failure (ReadDir's skip code
 *     inside a listing excepted, below);
 *   - opens a libufs directory handle only inside a list op, on a user folder
 *     (UB_UFS_USER_DIRS), and closes it before any record and any other call;
 *     presence never enumerates (UFS_Stat and the raw view);
 *   - writes and makes folders only at owned destinations (ub_ufs_owned below);
 *   - writes every record with one write() before the call it announces,
 *     retrying on EINTR, ignoring EPIPE (no reader: the parent is gone); any
 *     other error or a short write ends the run at once: no further provider
 *     call and no further record (exit 14 before the op's first target rename,
 *     10 after);
 *   - closes an open handle before recording that a call on it failed;
 *   - exits 0 when every executed op ended DONE or ABSENT; otherwise with the
 *     class of the op that stopped the run. Per-op results are in the records.
 *
 * argv: ufs v3 <mode r|v> <token:8 hex> <expect:64 hex> <op>[!] <args>... (<= 4 ops)
 *   probe                         identity check only
 *   read  <stick path> <ram path> a file Helper only reads (no .old fallback), streamed to RAM
 *   readh | reads <len> <size-hi> <size-lo> <relative path> <ram path>
 *       verified READ only, one op. Each integer is eight hex digits. The
 *       relative path has exactly len UTF-8 bytes. readh requires the file's
 *       catalogue size, reads derives the .sync leaf and requires size zero.
 *   load  <stick path> <ram path> a file "write" produces (.old fallback in mode v only)
 *   write <ram path> <stick path> .new / read-back / .old replacement (mode v)
 *   mkdir <stick dir>             one directory level (mode v; the /mnt/usb/ub820 layout)
 *   list  <user dir> <ram path>   one user folder's entries as a UFSL listing (below; mode r or v)
 * "!" stops the run unless that op ends DONE (ABSENT stops it too). Stick paths
 * satisfy ub_ufs_stick_path_ok(op) and RAM paths ub_ufs_ram_path_ok(): strict
 * components [A-Za-z0-9._-]{1,64}, not "." or "..", room for ".0.new" on write or ".old" within
 * UB_UFS_PATH_MAX; a read may instead name a user file (one free leaf directly in a
 * user folder); a write's <stick path> and a mkdir's <stick dir> satisfy
 * ub_ufs_owned(). Anything else is UB_UFS_USAGE before UFS_Init.
 */
#ifndef UB_STORE_UFS_ABI_H
#define UB_STORE_UFS_ABI_H
#include <stddef.h>
#include <stdint.h>

#define UB_UFS_ABI            3u
#define UB_UFS_OPS_MAX        4u
#define UB_UFS_PATH_MAX       255u                   /* bytes, without NUL, suffix included */
#define UB_UFS_FILE_MAX       (1024u * 1024u)        /* largest file a run copies (a user file: below) */
#define UB_UFS_USER_FILE_MAX  (32u << 20)            /* the ceiling for one user file; a feature's own limit
                                                      * is at most this (asserted in its header) */
#define UB_UFS_USER_RUN_MAX   (32u << 20)            /* user-file bytes one run may stage, whatever was listed */
#define UB_UFS_READ_CHUNK     (64u * 1024u)          /* a read streams to RAM in chunks of at most this */
#define UB_UFS_EXACT_MAX      896u
#define UB_UFS_SYNC_MAX       4096u
enum ub_ufs_exact { UB_UFS_HEAD = 1, UB_UFS_SYNC = 2 };
#define UB_UFS_RAM_PREFIX     "/tmp/.ub820/store/job/"
#define UB_UFS_STICK_PREFIX   "/mnt/usb/"
#define UB_UFS_LOCK_PATH      "/tmp/.ub820/store/usb_owner.lock"
#define UB_UFS_FD_RECORDS     3                      /* pipe write end */
#define UB_UFS_FD_LOCK        4                      /* usb_owner.lock: the job's open file description */

/* Anchors for the full tie: Helper's own files, compared byte for byte as read
 * through the libufs mount and as located from the raw volume. At most UB_UFS_ANCHOR_MAX present
 * ones are compared, each up to UB_UFS_ANCHOR_BYTES, in this order (paths below /mnt/usb). */
#define UB_UFS_ANCHOR_MAX     3u
#define UB_UFS_ANCHOR_BYTES   (64u * 1024u)
#define UB_UFS_ANCHOR_LIST(X) \
 X("sub/ub820_menu.cfg") X("sub/ub820_subtitles.cfg") X("sub/ub820_encodings.cfg") \
 X("sub/subtitle_style.cfg") X("sub/engage")

enum ub_ufs_mode { UB_UFS_MODE_READABLE = 'r', UB_UFS_MODE_VERIFIED = 'v' };
enum ub_ufs_op {
 UB_UFS_OP_PROBE = 1,
 UB_UFS_OP_READ  = 2,
 UB_UFS_OP_LOAD  = 3,
 UB_UFS_OP_WRITE = 4,
 UB_UFS_OP_MKDIR = 5,
 UB_UFS_OP_LIST  = 6
};
/* Write-ness is a property of the opcode alone (the store's gate is derived from it). */
static inline int ub_ufs_op_writes(unsigned op) { return op == UB_UFS_OP_WRITE || op == UB_UFS_OP_MKDIR; }
/* The ops with a RAM output (its lifetime and cleanup are the store's): the one predicate for every
 * "does this op produce a file in RAM" test in the tool and the store. */
static inline int ub_ufs_op_outputs(unsigned op) {
 return op == UB_UFS_OP_READ || op == UB_UFS_OP_LOAD || op == UB_UFS_OP_LIST;
}

/* Op results (P_END rc) and run exit statuses. 1, 4..8, 11 are never used; 127 is the parent's
 * "exec failed" code from the forked child. */
enum ub_ufs_class {
 UB_UFS_DONE       = 0,   /* complete; checks passed, the last one after the last call */
 UB_UFS_USAGE      = 2,   /* argv, mode/op mismatch or inherited descriptors refused; no provider call */
 UB_UFS_NO_LAYER   = 3,   /* writer qualification or UFS_Init failed before any stick call */
 UB_UFS_TOO_LARGE  = 9,   /* a source exceeds its limit: a read's ub_ufs_read_max (or the run's user-file
                           * budget), a write's RAM source UB_UFS_FILE_MAX (fstat, before the stick) */
 UB_UFS_UNKNOWN    = 10,  /* this op issued a target rename and did not end verified */
 UB_UFS_ABSENT     = 12,  /* read/load: the presence step shows no such name (an op result) */
 UB_UFS_CONTINUITY = 13,  /* this op's check failed before its first target rename; staging may remain */
 UB_UFS_FAILED     = 14,  /* provider error, a failed read-back, or a lost mandatory record, before this
                           * op's first target rename; staging removed when the check still passed */
 UB_UFS_RESTORED   = 15,  /* write: old value verified intact after a clean refusal */
 UB_UFS_EXEC       = 127  /* parent side: the tool could not be executed */
};

/* Every provider call the tool makes, enumerated (record field "call"). */
enum ub_ufs_call {
 UB_UFS_C_NONE         = 0,
 UB_UFS_C_INIT         = 1,   /* UFS_Init */
 UB_UFS_C_MEDIAINFO    = 2,   /* UFS_GetMediaInfo("/mnt/usb"): vendor presence inside a check */
 UB_UFS_C_ANCHOR_OPEN  = 3,   /* full tie: an anchor opened through the mount */
 UB_UFS_C_ANCHOR_READ  = 4,
 UB_UFS_C_ANCHOR_CLOSE = 5,
 UB_UFS_C_OPENDIR      = 6,   /* list only (its grammar rows admit no other op): the */
 UB_UFS_C_READDIR      = 7,   /* user folder's handle; presence never enumerates a folder */
 UB_UFS_C_CLOSEDIR     = 8,
 UB_UFS_C_OPEN_SRC     = 9,   /* read/load: the file itself */
 UB_UFS_C_READ         = 10,
 UB_UFS_C_CLOSE_SRC    = 11,
 UB_UFS_C_OPEN_OLD     = 12,  /* load (mode v): <to>.old after a verified presence step */
 UB_UFS_C_OPEN_NEW     = 13,  /* write: <to>.new, create + truncate */
 UB_UFS_C_WRITE        = 14,
 UB_UFS_C_CLOSE_NEW    = 15,
 UB_UFS_C_OPEN_BACK    = 16,  /* write: <to>.new opened again read-only for the read-back */
 UB_UFS_C_READ_BACK    = 17,
 UB_UFS_C_CLOSE_BACK   = 18,
 UB_UFS_C_UNLINK_NEW   = 19,  /* staging cleanup */
 UB_UFS_C_ASIDE        = 20,  /* preserve an inherited companion */
 UB_UFS_C_SYNC         = 21,  /* mandatory drain */
 UB_UFS_C_HOLD         = 22,  /* lock evidence missing or writes paused */
 UB_UFS_C_RENAME_R1    = 23,  /* write: <to> -> <to>.old   (first target rename) */
 UB_UFS_C_RENAME_R2    = 24,  /* write: <to>.new -> <to>   (the first target rename when <to> was absent) */
 UB_UFS_C_RENAME_BACK  = 25,  /* write: <to>.old -> <to>   (rollback after R2 failed) */
 UB_UFS_C_UNLINK_OLD   = 26,  /* write: <to>.old after R2 verified (cleanup, advisory) */
 UB_UFS_C_MKDIR        = 27,
 UB_UFS_C_STAT         = 28,  /* UFS_Stat inside a presence step or mkdir's confirmation */
 UB_UFS_C_RAW          = 29,  /* a raw volume read inside an op: a presence walk, mkdir's lookup, W1b's
                               * read-back (not a provider call: it owes no check) */
 UB_UFS_C_COUNT        = 30   /* failed_calls stays a 32-bit mask */
};

_Static_assert(UB_UFS_C_COUNT <= 32u, "a call is a bit of a 32-bit mask");

/* UFS_Stat (stock libufs): 104 bytes out; the mode at +0x10 (0x4000|... a directory,
 * 0x8000|... a file), the 64-bit size at +0x30. "No such name, or a malformed folder on the way" is
 * exactly UB_UFS_ENOENT; any other nonzero result is a failure (never test < 0). */
#define UB_UFS_STAT_BYTES    104u
#define UB_UFS_STAT_MODE_OFF 0x10u
#define UB_UFS_STAT_SIZE_OFF 0x30u
#define UB_UFS_S_IFMT        0xF000u
#define UB_UFS_S_IFDIR       0x4000u
#define UB_UFS_S_IFREG       0x8000u
#define UB_UFS_ENOENT        ((int32_t)0xffffd886)
/* UFS_ReadDir(u32 handle, void *entry, void **result) (stock libufs 0x28394c50 -> 0x283a9918 -> DFAT
 * 0x28340ea0, the same in 1.82 and 1.85; confirmed): entry at least 0x120 bytes; on success +0x08 u16 the
 * name's length in bytes, +0x0a u8 type (4 a folder), +0x0b the name (the valid long name converted by
 * the mount's code page: UTF-8 on /mnt/usb, which devc_usb mounts with argument 7; else the 8.3 name),
 * NUL-terminated within 0xff bytes of a zeroed record; *result = entry, or NULL at the end; on an error
 * *result is not written. UB_UFS_READDIR_SKIP: this entry's path or name is over the 260-character
 * limit (0x2835732c); a single-reference reader continues after it. */
#define UB_UFS_DIRENT_BYTES   0x120u
#define UB_UFS_DIRENT_LEN_OFF 0x08u
#define UB_UFS_DIRENT_TYPE_OFF 0x0au
#define UB_UFS_DIRENT_NAME_OFF 0x0bu
#define UB_UFS_DIRENT_DIR     4u
#define UB_UFS_READDIR_SKIP  ((int32_t)0xffffd88b)
/* A listing: at most UB_UFS_LIST_MAX entries kept, UB_UFS_LIST_SCAN_MAX ReadDir calls (then it ends
 * truncated), UB_UFS_LIST_SKIPS skip results (one more fails the op). */
#define UB_UFS_LIST_MAX       128u
#define UB_UFS_LIST_SCAN_MAX  1024u
#define UB_UFS_LIST_SKIPS     16u

/* Owned destinations: the only stick paths the store writes or makes as folders.
 * True iff the path is /mnt/usb/ub820 or below it, or one name directly in /mnt/usb/sub/
 * that starts with "ub820_" or "subtitle_style", or is "ssh_hostkey" or starts with "ssh_hostkey.";
 * and its last name does not end in ".new", ".old" or ".tp0".."tp9" (any case: the tool's own staging
 * and backup names and the firmware's parking names are never a destination). Reads stay free. */
static inline int ub_ufs_owned(const char *p) {
 static const char root[] = "/mnt/usb/";
 const char *s, *name;
 size_t n = 0, i;
 for (i = 0; root[i]; i++) if (p[i] != root[i]) return 0;
 s = p + i;
 name = s;
 for (const char *c = s; *c; c++) if (*c == '/') name = c + 1;
 while (name[n]) n++;
 if (!n) return 0;
 if (n >= 4 && name[n - 4] == '.') {
  char a = (char)(name[n - 3] | 0x20), b = (char)(name[n - 2] | 0x20), c = (char)(name[n - 1] | 0x20);
  if ((a == 'n' && b == 'e' && c == 'w') || (a == 'o' && b == 'l' && c == 'd')) return 0;
  if (a == 't' && b == 'p' && name[n - 1] >= '0' && name[n - 1] <= '9') return 0;
 }
 if (s[0] == 'u' && s[1] == 'b' && s[2] == '8' && s[3] == '2' && s[4] == '0' && (!s[5] || s[5] == '/')) return 1;
 if (!(s[0] == 's' && s[1] == 'u' && s[2] == 'b' && s[3] == '/') || name != s + 4) return 0;
 {
  static const char *const pre[] = {"ub820_", "subtitle_style", "ssh_hostkey."};
  for (unsigned k = 0; k < 3; k++) {
   for (i = 0; pre[k][i] && name[i] == pre[k][i]; i++) {}
   if (!pre[k][i]) return 1;
  }
  for (i = 0; "ssh_hostkey"[i] && name[i] == "ssh_hostkey"[i]; i++) {}
  return !"ssh_hostkey"[i] && !name[i];
 }
}

/* ---- stick and RAM path grammar: one copy for the tool and the store ---------------------------- */
/* User folders (below /mnt/usb/): the user's own files that the store lists and reads and never writes,
 * renames or makes. No user folder is, or is below, an owned destination (store_abi_check). */
#define UB_UFS_USER_DIRS(X) X("sub/fonts")

/* The strict grammar: the prefix, then components [A-Za-z0-9._-]{1,64}, not "." or "..", and room
 * for a 4-byte suffix (".new", ".old", ".ufs") within UB_UFS_PATH_MAX. */
static inline int ub_ufs_strict_path_ok(const char *p, const char *pre) {
 size_t n = 0, k = 0, comp = 0;
 if (!p) return 0;
 for (; pre[k]; k++) if (p[k] != pre[k]) return 0;
 while (p[n]) n++;
 if (n + 4 > UB_UFS_PATH_MAX) return 0;
 for (const char *c = p + k;; c++) {
  if (*c == '/' || !*c) {
   if (!comp || (comp <= 2 && c[-1] == '.' && (comp == 1 || c[-2] == '.'))) return 0;   /* "." and ".." */
   comp = 0;
   if (!*c) return 1;
   continue;
  }
  if (!((*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z') || (*c >= '0' && *c <= '9') || *c == '.' || *c == '_' || *c == '-')) return 0;
  if (++comp > 64) return 0;
 }
}
/* Canonical UTF-8, excluding embedded NUL. Count UTF-16 name units so a
 * companion suffix never confuses the on-disk limit with the byte limit. */
static inline int ub_ufs_utf8(const uint8_t *p, size_t n, size_t *units) {
 size_t count = 0;
 if (n && !p) return 0;
 for (size_t i = 0; i < n;) {
  unsigned c = p[i++];
  if (!c) return 0;
  count++;
  if (c < 128) continue;
  if (c < 194 || c > 244) return 0;
  unsigned tail = c < 224 ? 1 : c < 240 ? 2 : 3;
  if (n-i < tail || (c == 224 && p[i] < 160) || (c == 237 && p[i] >= 160) ||
      (c == 240 && p[i] < 144) || (c == 244 && p[i] >= 144)) return 0;
  if (tail == 3) count++;
  while (tail--) if ((p[i++] & 192) != 128) return 0;
 }
 if (units) *units = count;
 return 1;
}

/* Exact raw reads take the original key, without a suffix. The provider
 * grammar and all target, staging and write bounds are independent. */
static inline int ub_ufs_exact_path(const uint8_t *p, size_t n) {
 if (!n || n > UB_UFS_EXACT_MAX || !ub_ufs_utf8(p,n,NULL)) return 0;
 size_t start = 0;
 for (size_t i = 0; i <= n; i++) {
  if (i == n || p[i] == '/') {
   size_t len = i-start;
   if (!len || len > 255 || (p[start] == '.' && (len == 1 || (len == 2 && p[start+1] == '.')))) return 0;
   start = i+1;
  } else if (p[i] < 32 || p[i] == 127 || p[i] == '\\') return 0;
 }
 return 1;
}

/* A leaf a user folder may hold, by bytes alone (no charset is assumed: the provider's bytes are passed
 * back unchanged): 1..254 bytes (255 may be ReadDir's cut of a longer name), no byte below 0x20 (so no
 * NUL and no code-page substitute 0x1a), no 0x7f, no '/' or '\', not "." or "..". */
static inline int ub_ufs_leaf_ok(const char *s, size_t n) {
 if (!s || n < 1 || n > 254) return 0;
 if (s[0] == '.' && (n == 1 || (n == 2 && s[1] == '.'))) return 0;
 for (size_t i = 0; i < n; i++) {
  unsigned char c = (unsigned char)s[i];
  if (c < 0x20 || c == 0x7f || c == '/' || c == '\\') return 0;
 }
 return 1;
}
/* p after "/mnt/usb/" starts with the user folder d; the length of the match, else 0. */
static inline size_t ub_ufs_user_dir_at(const char *p, const char *d) {
 static const char root[] = UB_UFS_STICK_PREFIX;
 size_t i = 0, k = 0;
 for (; root[i]; i++) if (p[i] != root[i]) return 0;
 for (; d[k]; k++) if (p[i + k] != d[k]) return 0;
 return i + k;
}
/* p is exactly /mnt/usb/<a user folder> */
static inline int ub_ufs_user_dir(const char *p) {
 static const char *const dirs[] = {
#define UB_UFS_UD(d) d,
  UB_UFS_USER_DIRS(UB_UFS_UD)
#undef UB_UFS_UD
 };
 if (!p) return 0;
 for (unsigned k = 0; k < sizeof dirs / sizeof dirs[0]; k++) {
  size_t m = ub_ufs_user_dir_at(p, dirs[k]);
  if (m && !p[m]) return 1;
 }
 return 0;
}
/* p is /mnt/usb/<a user folder>/<leaf>, ub_ufs_leaf_ok(leaf), the whole path within
 * UB_UFS_PATH_MAX - 4 (presence's ".old", the RAM side's ".ufs"; so a leaf ReadDir may have cut at
 * 255 bytes never passes). */
static inline int ub_ufs_user_file(const char *p) {
 static const char *const dirs[] = {
#define UB_UFS_UD(d) d,
  UB_UFS_USER_DIRS(UB_UFS_UD)
#undef UB_UFS_UD
 };
 size_t n = 0;
 if (!p) return 0;
 while (p[n]) n++;
 if (n + 4 > UB_UFS_PATH_MAX) return 0;
 for (unsigned k = 0; k < sizeof dirs / sizeof dirs[0]; k++) {
  size_t m = ub_ufs_user_dir_at(p, dirs[k]);
  if (m && p[m] == '/' && ub_ufs_leaf_ok(p + m + 1, n - m - 1)) return 1;
 }
 return 0;
}
/* OpenSubtitles downloads use this generated numeric name, optionally followed by a safe title
 * stem. They use the user-file size ceiling so a bounded READ can test a later no-overwrite write. */
static inline int ub_ufs_downloaded_subtitle(const char *p) {
 static const char prefix[] = "/mnt/usb/sub/ub820_subtitle_";
 const char *s = p;
 size_t i, tail = 0;
 if (!p) return 0;
 for (i = 0; i < sizeof prefix - 1u; i++) if (!p[i] || p[i] != prefix[i]) return 0;
 s = p + i;
 if (*s < '0' || *s > '9') return 0;
 do s++; while (*s >= '0' && *s <= '9');
 if (*s == '.') return s[1] == 's' && s[2] == 'r' && s[3] == 't' && !s[4];
 if (*s++ != '_') return 0;
 while (*s) {
  if (!((*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z') ||
        (*s >= '0' && *s <= '9') || *s == '_' || *s == '-' || *s == '.')) return 0;
  if (++tail > 38u) return 0;
  s++;
 }
 return tail >= 5u && tail <= 38u && s[-4] == '.' && s[-3] == 's' &&
        s[-2] == 'r' && s[-1] == 't' && tail - 4u <= 34u;
}
/* The one stick-path rule per op: read a strict path or a user file; load strict; list a user folder;
 * write and mkdir strict and owned. */
static inline int ub_ufs_stick_path_ok(unsigned op, const char *p) {
 switch (op) {
 case UB_UFS_OP_READ: return ub_ufs_strict_path_ok(p, UB_UFS_STICK_PREFIX) || ub_ufs_user_file(p);
 case UB_UFS_OP_LOAD: return ub_ufs_strict_path_ok(p, UB_UFS_STICK_PREFIX);
 case UB_UFS_OP_LIST: return ub_ufs_user_dir(p);
 case UB_UFS_OP_WRITE: {
  if (!ub_ufs_strict_path_ok(p, UB_UFS_STICK_PREFIX) || !ub_ufs_owned(p)) return 0;
  size_t n = 0;
  while (p[n]) n++;
  return n + 6 <= UB_UFS_PATH_MAX; /* .0.new */
 }
 case UB_UFS_OP_MKDIR: return ub_ufs_strict_path_ok(p, UB_UFS_STICK_PREFIX) && ub_ufs_owned(p);
 default: return 0;
 }
}
static inline int ub_ufs_ram_path_ok(const char *p) { return ub_ufs_strict_path_ok(p, UB_UFS_RAM_PREFIX); }
/* The size limit of a read of p (a load's is UB_UFS_FILE_MAX). */
static inline uint32_t ub_ufs_read_max(const char *p) {
 return ub_ufs_user_file(p) || ub_ufs_downloaded_subtitle(p) ? UB_UFS_USER_FILE_MAX : UB_UFS_FILE_MAX;
}

/* Phases (record field "phase"). Each record is written before the call it announces. */
enum ub_ufs_phase {
 UB_UFS_P_BEGIN          = 1,  /* op starts; aux = enum ub_ufs_op */
 UB_UFS_P_PROBE          = 2,  /* emitted exactly once per run, by its first check when it passes:
                                * mode v: the full tie passed (rc = enum ub_ufs_fs of the volume,
                                * aux = anchors compared, 1..UB_UFS_ANCHOR_MAX);
                                * mode r: the continuity check passed (rc = 0, aux = 0) */
 UB_UFS_P_CHECK_FAIL     = 3,  /* a check before/after "call" failed; aux = enum ub_ufs_mismatch */
 UB_UFS_P_CALL_FAIL      = 4,  /* "call" returned rc != 0 */
 UB_UFS_P_STAGED         = 5,  /* write: <to>.new written, closed, read back equal, verified; aux = bytes */
 UB_UFS_P_REPLACE_INTENT = 6,  /* write: verified; the next call is this op's first target rename */
 UB_UFS_P_REPLACED       = 7,  /* write: R2 returned 0 and the check after it passed */
 UB_UFS_P_FROM_OLD       = 8,  /* load: reading <to>.old (interrupted replacement), mode v */
 UB_UFS_P_END            = 9,  /* op ended; rc = its enum ub_ufs_class; aux = UB_UFS_END_* flags */
 UB_UFS_P_VOLUME         = 10  /* mode v probe op, right before P_PROBE: the volume the tie used
                                * (call = C_NONE, rc = (int32_t)vol_lba, aux = vbr_digest, never 0);
                                * engage pins it at T2 (store.c) */
};
#define UB_UFS_END_CLEANUP_UNVERIFIED 1u   /* write DONE: replacement verified, the advisory unlink of
                                            * <to>.old was not (its check after failed) */
enum ub_ufs_mismatch {
 UB_UFS_MM_DISKS        = 1,  /* not exactly one sd disk */
 UB_UFS_MM_KERNEL       = 2,  /* disk, host number, size or volume record differs from expected */
 UB_UFS_MM_VENDOR       = 3,  /* UFS_GetMediaInfo("/mnt/usb") failed: nothing mounted there */
 UB_UFS_MM_BRACKET      = 4,  /* the kernel sample after the vendor calls differs from the one before */
 UB_UFS_MM_ANCHOR       = 5,  /* an anchor differs between the mount and the raw volume */
 UB_UFS_MM_UNVERIFIABLE = 6,  /* not exactly one volume of a supported file system, or no anchor present:
                               * the tie cannot be shown (READABLE only) */
 UB_UFS_MM_RAW          = 7   /* the raw read of /dev/sdX failed */
};

/* One progress record, 16 bytes, little-endian on the pipe (byte-wise codec):
 *   +0 u32 token   +4 u8 n (0, 1, 2, ...)   +5 u8 op   +6 u8 phase   +7 u8 call
 *   +8 i32 rc      +12 u32 aux */
#define UB_UFS_RECORD_BYTES 16u
#define UB_UFS_RECORDS_PER_OP 12u    /* table bound recomputed by store_grammar_test */
#define UB_UFS_RECORDS_MAX  128u     /* 2 KiB per run; the pipe holds 64 KiB */
struct ub_ufs_record { uint32_t token; uint8_t n, op, phase, call; int32_t rc; uint32_t aux; };
_Static_assert(sizeof(struct ub_ufs_record) == UB_UFS_RECORD_BYTES, "ufs record 16 B");
_Static_assert(offsetof(struct ub_ufs_record, rc) == 8 && offsetof(struct ub_ufs_record, aux) == 12, "ufs record");
_Static_assert(UB_UFS_OPS_MAX * UB_UFS_RECORDS_PER_OP <= UB_UFS_RECORDS_MAX, "worst-case records fit");
_Static_assert(UB_UFS_RECORDS_MAX * UB_UFS_RECORD_BYTES <= 4096u, "a run's records never fill the pipe");

/* The kernel-side identity (32 bytes; 64 lowercase hex characters on argv), read the same way by
 * engage and the child:
 *   +0  u16 version        3
 *   +2  u8  disk           0..4 = sda..sde, the only present sd disk
 *   +3  u8  flags          UB_UFS_ID_HOST: host_no parsed; UB_UFS_ID_VOLUME: exactly one volume of a
 *                          supported file system located, starting below 2^32 sectors
 *   +4  u32 host_no        SCSI host number H of readlink(/sys/block/sdX/device) ".../H:C:T:L", or 0
 *   +8  u32 vol_lba        first sector of the located volume (0: partitionless, or none)
 *   +12 u32 vbr_digest     FNV-1a 32 of the located volume's boot sector as its file system's digest
 *                          gives it (FAT32: all 512 bytes; exFAT: bytes 106, 107, 112 as zero); 0
 *                          without ID_VOLUME; a computed 0 is stored as 1
 *   +16 u64 disk_sectors   /sys/block/sdX/size
 *   +24 u8  fs             enum ub_ufs_fs of that volume (UB_UFS_FS_NONE without ID_VOLUME)
 *   +25 u8[3], +28 u32     reserved, 0
 * Readable: version 3, disk < 5, disk_sectors != 0. Same: every field equal. */
#define UB_UFS_MEDIA_BYTES 32u
#define UB_UFS_MEDIA_HEX   64u
#define UB_UFS_ID_HOST     1u
#define UB_UFS_ID_VOLUME   2u
/* File systems the tool can verify (the one extension point): a value here plus one implementation of
 * the tool's internal interface (platform/store/volume.h). Both FAT32 and exFAT must appear in
 * ub_vol_fs_table and be recognised by ub_ufs_gram_known_fs. */
enum ub_ufs_fs { UB_UFS_FS_NONE = 0, UB_UFS_FS_FAT32 = 1, UB_UFS_FS_EXFAT = 2 /* 3..255 reserved */ };
struct ub_ufs_media {
 uint16_t version; uint8_t disk, flags;
 uint32_t host_no, vol_lba, vbr_digest;
 uint64_t disk_sectors;
 uint8_t fs, reserved8[3];
 uint32_t reserved32;
};
_Static_assert(sizeof(struct ub_ufs_media) == UB_UFS_MEDIA_BYTES, "media identity 32 B");
_Static_assert(offsetof(struct ub_ufs_media, host_no) == 4 && offsetof(struct ub_ufs_media, disk_sectors) == 16,
               "media identity");
_Static_assert(offsetof(struct ub_ufs_media, fs) == 24 && offsetof(struct ub_ufs_media, reserved32) == 28, "media identity");

static inline int ub_ufs_media_readable(const struct ub_ufs_media *m) {
 return m->version == 3u && m->disk < 5u && m->disk_sectors != 0u && !m->reserved8[0] && !m->reserved8[1] &&
        !m->reserved8[2] && m->reserved32 == 0u && ((m->flags & UB_UFS_ID_VOLUME) != 0u) == (m->fs != UB_UFS_FS_NONE);
}
/* The tie can be attempted: one volume of a supported file system located (else VERIFIED is unreachable:
 * the generic "no safe save on this stick" state). No caller branches on which file system it is. */
static inline int ub_ufs_media_verifiable(const struct ub_ufs_media *m) {
 return ub_ufs_media_readable(m) && (m->flags & UB_UFS_ID_VOLUME) != 0u && m->fs != UB_UFS_FS_NONE;
}
static inline int ub_ufs_gram_known_fs(int32_t fs) { return fs == UB_UFS_FS_FAT32 || fs == UB_UFS_FS_EXFAT; }
static inline int ub_ufs_media_pinned(const struct ub_ufs_media *m) {
 return ub_ufs_media_verifiable(m) && ub_ufs_gram_known_fs(m->fs) &&
        !(m->flags & ~(UB_UFS_ID_HOST | UB_UFS_ID_VOLUME)) &&
        ((m->flags & UB_UFS_ID_HOST) || !m->host_no) && m->vbr_digest && m->vol_lba < m->disk_sectors;
}
static inline int ub_ufs_media_same(const struct ub_ufs_media *a, const struct ub_ufs_media *b) {
 return ub_ufs_media_readable(a) && ub_ufs_media_readable(b) && a->disk == b->disk && a->flags == b->flags &&
        a->host_no == b->host_no && a->vol_lba == b->vol_lba && a->vbr_digest == b->vbr_digest && a->fs == b->fs &&
        a->disk_sectors == b->disk_sectors;
}

static inline uint32_t ub_ufs_fnv1a(const uint8_t *p, size_t n) {
 uint32_t h = 2166136261u;
 for (size_t i = 0; i < n; i++) h = (h ^ p[i]) * 16777619u;
 return h;
}

/* ---- byte-wise codecs (no casts over buffers, any alignment) ------------- */
static inline uint32_t ub_ufs_get32(const uint8_t *p) {
 return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static inline void ub_ufs_put32(uint8_t *p, uint32_t v) {
 p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}
static inline void ub_ufs_record_put(uint8_t out[UB_UFS_RECORD_BYTES], const struct ub_ufs_record *r) {
 ub_ufs_put32(out, r->token);
 out[4] = r->n; out[5] = r->op; out[6] = r->phase; out[7] = r->call;
 ub_ufs_put32(out + 8, (uint32_t)r->rc);
 ub_ufs_put32(out + 12, r->aux);
}
/* 0 decoded; -1 not a record of this run (token) or out-of-range fields. */
static inline int ub_ufs_record_get(const uint8_t in[UB_UFS_RECORD_BYTES], uint32_t token, struct ub_ufs_record *r) {
 r->token = ub_ufs_get32(in);
 r->n = in[4]; r->op = in[5]; r->phase = in[6]; r->call = in[7];
 r->rc = (int32_t)ub_ufs_get32(in + 8);
 r->aux = ub_ufs_get32(in + 12);
 if (r->token != token || r->op >= UB_UFS_OPS_MAX || r->phase < UB_UFS_P_BEGIN || r->phase > UB_UFS_P_VOLUME ||
     r->call >= UB_UFS_C_COUNT) return -1;
 return 0;
}
static inline void ub_ufs_media_put(uint8_t out[UB_UFS_MEDIA_BYTES], const struct ub_ufs_media *m) {
 out[0] = (uint8_t)m->version; out[1] = (uint8_t)(m->version >> 8); out[2] = m->disk; out[3] = m->flags;
 ub_ufs_put32(out + 4, m->host_no); ub_ufs_put32(out + 8, m->vol_lba); ub_ufs_put32(out + 12, m->vbr_digest);
 ub_ufs_put32(out + 16, (uint32_t)m->disk_sectors); ub_ufs_put32(out + 20, (uint32_t)(m->disk_sectors >> 32));
 out[24] = m->fs; out[25] = m->reserved8[0]; out[26] = m->reserved8[1]; out[27] = m->reserved8[2];
 ub_ufs_put32(out + 28, m->reserved32);
}
static inline void ub_ufs_media_get(const uint8_t in[UB_UFS_MEDIA_BYTES], struct ub_ufs_media *m) {
 m->version = (uint16_t)(in[0] | (in[1] << 8)); m->disk = in[2]; m->flags = in[3];
 m->host_no = ub_ufs_get32(in + 4); m->vol_lba = ub_ufs_get32(in + 8); m->vbr_digest = ub_ufs_get32(in + 12);
 m->disk_sectors = (uint64_t)ub_ufs_get32(in + 16) | ((uint64_t)ub_ufs_get32(in + 20) << 32);
 m->fs = in[24]; m->reserved8[0] = in[25]; m->reserved8[1] = in[26]; m->reserved8[2] = in[27];
 m->reserved32 = ub_ufs_get32(in + 28);
}
/* 64 lowercase hex characters (no NUL written) <-> 32 bytes. 0 ok, -1 bad character or length. */
static inline void ub_ufs_hex_put(char out[UB_UFS_MEDIA_HEX], const uint8_t in[UB_UFS_MEDIA_BYTES]) {
 static const char d[] = "0123456789abcdef";
 for (unsigned i = 0; i < UB_UFS_MEDIA_BYTES; i++) { out[2 * i] = d[in[i] >> 4]; out[2 * i + 1] = d[in[i] & 15u]; }
}
static inline int ub_ufs_hex_get(uint8_t out[UB_UFS_MEDIA_BYTES], const char *in) {
 for (unsigned i = 0; i < UB_UFS_MEDIA_HEX; i++) {
  char c = in[i]; unsigned v;
  if (c >= '0' && c <= '9') v = (unsigned)(c - '0');
  else if (c >= 'a' && c <= 'f') v = (unsigned)(c - 'a' + 10);
  else return -1;
  if (i & 1u) out[i >> 1] = (uint8_t)(out[i >> 1] | v); else out[i >> 1] = (uint8_t)(v << 4);
 }
 return in[UB_UFS_MEDIA_HEX] == 0 ? 0 : -1;
}

/* ---- the listing a list op writes (the tool writes it, its owner reads it) ----------------------
 * Header 16 B: +0 "UFSL", +4 u16 version 1, +6 u16 count, +8 u32 seen, +12 u8 truncated, +13 u8
 * skipped, +14 u16 unusable. Then count entries of 272 B: +0 u64 size, +8 u8 kind, +9 u8 0, +10 u16
 * name_len, +12 name[256] NUL-padded, +268 u8[4] 0. Little-endian.
 *   seen      entries ReadDir returned with rc 0, "." and ".." not counted
 *   unusable  of those, entries whose length field and name disagree (not listed)
 *   count     entries listed (at most UB_UFS_LIST_MAX, in ReadDir's order)
 *   truncated 1: more usable entries than count, or the scan bound ended the listing
 *   skipped   ReadDir skip results (UB_UFS_READDIR_SKIP), at most UB_UFS_LIST_SKIPS
 * Names are the bytes ReadDir gave (no grammar here: the owner applies ub_ufs_leaf_ok). */
#define UB_UFS_LIST_MAGIC   0x4c534655u           /* "UFSL" */
#define UB_UFS_LIST_VERSION 1u
#define UB_UFS_LIST_HDR     16u
#define UB_UFS_LIST_ENTRY   272u
#define UB_UFS_LIST_NAME    256u
#define UB_UFS_LIST_BYTES_MAX (UB_UFS_LIST_HDR + UB_UFS_LIST_MAX * UB_UFS_LIST_ENTRY)
_Static_assert(UB_UFS_LIST_BYTES_MAX <= UB_UFS_FILE_MAX, "a listing fits the tool's buffer");
enum ub_ufs_list_kind {
 UB_UFS_LK_FILE  = 1,   /* Stat showed a regular file: size from Stat */
 UB_UFS_LK_DIR   = 2,   /* ReadDir's type says folder: size 0, no Stat */
 UB_UFS_LK_OTHER = 3    /* Stat did not confirm a regular file (no such name, another type, a path
                         * too long to Stat): size 0 */
};
struct ub_ufs_list_hdr { uint16_t count; uint8_t truncated, skipped; uint32_t seen; uint16_t unusable; };
struct ub_ufs_list_entry { uint64_t size; uint8_t kind; uint16_t name_len; char name[UB_UFS_LIST_NAME]; };
static inline uint64_t ub_ufs_get64(const uint8_t *p) { return (uint64_t)ub_ufs_get32(p) | ((uint64_t)ub_ufs_get32(p + 4) << 32); }
static inline void ub_ufs_put64(uint8_t *p, uint64_t v) { ub_ufs_put32(p, (uint32_t)v); ub_ufs_put32(p + 4, (uint32_t)(v >> 32)); }
static inline void ub_ufs_list_put_header(uint8_t out[UB_UFS_LIST_HDR], const struct ub_ufs_list_hdr *h) {
 ub_ufs_put32(out, UB_UFS_LIST_MAGIC);
 out[4] = (uint8_t)UB_UFS_LIST_VERSION; out[5] = 0;
 out[6] = (uint8_t)h->count; out[7] = (uint8_t)(h->count >> 8);
 ub_ufs_put32(out + 8, h->seen);
 out[12] = h->truncated; out[13] = h->skipped;
 out[14] = (uint8_t)h->unusable; out[15] = (uint8_t)(h->unusable >> 8);
}
/* name_len bytes of e->name are copied; the rest of the field and the reserved bytes are zero. */
static inline void ub_ufs_list_put_entry(uint8_t out[UB_UFS_LIST_ENTRY], const struct ub_ufs_list_entry *e) {
 for (unsigned i = 0; i < UB_UFS_LIST_ENTRY; i++) out[i] = 0;
 ub_ufs_put64(out, e->size);
 out[8] = e->kind;
 out[10] = (uint8_t)e->name_len; out[11] = (uint8_t)(e->name_len >> 8);
 for (unsigned i = 0; i < e->name_len && i < UB_UFS_LIST_NAME - 1; i++) out[12 + i] = (uint8_t)e->name[i];
}
/* Entry i of a listing ub_ufs_list_get accepted. */
static inline void ub_ufs_list_entry(const uint8_t *b, unsigned i, struct ub_ufs_list_entry *e) {
 const uint8_t *p = b + UB_UFS_LIST_HDR + (size_t)i * UB_UFS_LIST_ENTRY;
 e->size = ub_ufs_get64(p);
 e->kind = p[8];
 e->name_len = (uint16_t)(p[10] | (p[11] << 8));
 for (unsigned k = 0; k < UB_UFS_LIST_NAME; k++) e->name[k] = (char)p[12 + k];
}
/* The whole listing, header and every entry: 0 accepted (*h), -1 refused. */
static inline int ub_ufs_list_get(const uint8_t *b, uint32_t n, struct ub_ufs_list_hdr *h) {
 if (!b || n < UB_UFS_LIST_HDR || ub_ufs_get32(b) != UB_UFS_LIST_MAGIC || b[4] != UB_UFS_LIST_VERSION || b[5]) return -1;
 h->count = (uint16_t)(b[6] | (b[7] << 8));
 h->seen = ub_ufs_get32(b + 8);
 h->truncated = b[12]; h->skipped = b[13];
 h->unusable = (uint16_t)(b[14] | (b[15] << 8));
 if (h->count > UB_UFS_LIST_MAX || n != UB_UFS_LIST_HDR + (uint32_t)h->count * UB_UFS_LIST_ENTRY) return -1;
 if (h->truncated > 1 || h->skipped > UB_UFS_LIST_SKIPS || h->unusable > h->seen || h->count > h->seen - h->unusable) return -1;
 if (h->seen - h->unusable > h->count && !h->truncated) return -1;      /* entries left out, not said */
 if (h->truncated && h->seen <= h->count) return -1;
 for (unsigned i = 0; i < h->count; i++) {
  const uint8_t *p = b + UB_UFS_LIST_HDR + (size_t)i * UB_UFS_LIST_ENTRY;
  uint64_t size = ub_ufs_get64(p);
  unsigned len = (unsigned)(p[10] | (p[11] << 8)), k;
  if (p[9] || p[268] || p[269] || p[270] || p[271]) return -1;
  if (p[8] < UB_UFS_LK_FILE || p[8] > UB_UFS_LK_OTHER || (p[8] != UB_UFS_LK_FILE && size) || size > (1ull << 63)) return -1;
  if (len < 1 || len >= UB_UFS_LIST_NAME) return -1;
  for (k = 0; k < len; k++) if (!p[12 + k]) return -1;                   /* no NUL inside */
  for (; k < UB_UFS_LIST_NAME; k++) if (p[12 + k]) return -1;           /* NUL-padded */
 }
 return 0;
}
#endif
