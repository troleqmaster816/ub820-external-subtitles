/* The SFTP server's path policy (tools/sftp/ub-sftp-ufs.c, with Helper's modules): one decision before every
 * operation and every listed name. Pure, no I/O.
 *
 * Normalise: the client's path (absolute, or relative to "/") becomes a stick path under /mnt/usb; "." and ".."
 * are resolved and clamped at "/" (never above /mnt/usb). Refused as a name: NUL or a control byte, a name
 * ending in '.' or ' ' (FAT drops them, so "X." would reach "X"), FAT's forbidden \ : * ? " < > |, and a stick
 * path over UB_SP_PATH_MAX bytes (DFAT's 260-character limit, with room).
 *
 * Tiers of a normalised path:
 *   HIDDEN    never listed; every operation answers "no such file" (also as a rename source or target, a
 *             folder to make, a file to create): the loader file (8.3, so any case is its only alias)
 *             at any depth; the secrets directly in sub/ with every alias that may stand for them
 *             (platform/store/ufs_names.h: n, n.old, the parking names, their 8.3 short names):
 *             ssh_hostkey (and every ssh_hostkey.*), authorized_keys, ssh_password, sftp_authorized_keys,
 *             ub820_sftp.cfg; and the staging names (.new, .old, .tp0-.tp9) of Helper's own files in sub/
 *             and below ub820/.
 *   READONLY  listed and readable, never written, removed or renamed (or made, or written into as a new
 *             name): every ub_ufs_owned() path, sub/engage, and the folders /mnt/usb, /mnt/usb/sub and
 *             /mnt/usb/ub820 themselves.
 *   USER      the rest: the user's own files, also sub/modules.cfg and sub/disc_style.cfg. */
#ifndef UB_SFTP_POLICY_H
#define UB_SFTP_POLICY_H
#include <stddef.h>
#include "platform/store/ufs_abi.h"
#include "platform/store/ufs_names.h"

#define UB_SP_ROOT "/mnt/usb"
#define UB_SP_PATH_MAX 255u
enum { UB_SP_HIDDEN = 0, UB_SP_READONLY = 1, UB_SP_USER = 2 };
enum { UB_SP_OK = 0, UB_SP_BAD_NAME = -1, UB_SP_TOO_LONG = -2 };

static inline int ub_sp_name_char_ok(unsigned char c) {
 return c >= 0x20 && c != 0x7f && c != '\\' && c != ':' && c != '*' && c != '?' && c != '"' && c != '<' && c != '>' && c != '|';
}
/* in[0..n) to out ("/mnt/usb" or "/mnt/usb/a/b"). UB_SP_OK, UB_SP_BAD_NAME or UB_SP_TOO_LONG. */
static inline int ub_sp_normalize(const char *in, size_t n, char *out, size_t cap) {
 size_t o = sizeof UB_SP_ROOT - 1, i = 0, depth_at[64];
 unsigned depth = 0;
 if (cap < sizeof UB_SP_ROOT) return UB_SP_TOO_LONG;
 for (size_t k = 0; k < sizeof UB_SP_ROOT - 1; k++) out[k] = UB_SP_ROOT[k];
 while (i < n) {
  size_t s, len;
  while (i < n && in[i] == '/') i++;
  s = i;
  while (i < n && in[i] != '/') { if (!ub_sp_name_char_ok((unsigned char)in[i])) return UB_SP_BAD_NAME; i++; }
  len = i - s;
  if (!len || (len == 1 && in[s] == '.')) continue;
  if (len == 2 && in[s] == '.' && in[s + 1] == '.') { if (depth) o = depth_at[--depth]; continue; }   /* clamped at "/" */
  if (in[s + len - 1] == '.' || in[s + len - 1] == ' ') return UB_SP_BAD_NAME;
  if (depth == sizeof depth_at / sizeof *depth_at) return UB_SP_TOO_LONG;
  if (o + 1 + len > UB_SP_PATH_MAX || o + 1 + len >= cap) return UB_SP_TOO_LONG;
  depth_at[depth++] = o;
  out[o++] = '/';
  for (size_t k = 0; k < len; k++) out[o++] = in[s + k];
 }
 out[o] = 0;
 return UB_SP_OK;
}
/* name: the last name of a stick path */
static inline const char *ub_sp_last(const char *p) { const char *n = p; for (; *p; p++) if (*p == '/') n = p + 1; return n; }
/* p is exactly /mnt/usb/<dir> (dir: "sub" or "ub820"), any case */
static inline int ub_sp_is(const char *p, const char *rel) {
 const char *r = UB_SP_ROOT "/";
 while (*r) if (*p++ != *r++) return 0;
 return ub_un_same_name(p, rel);
}
/* p is directly in /mnt/usb/<dir> (dir "sub", any case); *name its name */
static inline int ub_sp_in(const char *p, const char *dir, const char **name) {
 const char *r = UB_SP_ROOT "/";
 unsigned k = 0;
 while (*r) if (*p++ != *r++) return 0;
 while (dir[k] && ub_un_upper(p[k]) == ub_un_upper(dir[k])) k++;
 if (dir[k] || p[k] != '/' || !p[k + 1]) return 0;
 for (const char *c = p + k + 1; *c; c++) if (*c == '/') return 0;
 *name = p + k + 1;
 return 1;
}
static inline int ub_sp_staging(const char *name) {
 unsigned n = ub_un_slen(name);
 if (n < 4 || name[n - 4] != '.') return 0;
 return ub_un_same_name(name + n - 3, "new") || ub_un_same_name(name + n - 3, "old") || ub_un_is_tp(name + n - 3);
}
/* p below /mnt/usb/ub820 (any case) */
static inline int ub_sp_below_ub820(const char *p) {
 const char *r = UB_SP_ROOT "/";
 while (*r) if (*p++ != *r++) return 0;
 return ub_un_upper(p[0]) == 'U' && ub_un_upper(p[1]) == 'B' && p[2] == '8' && p[3] == '2' && p[4] == '0' && p[5] == '/';
}
static inline int ub_sp_tier(const char *p) {
 static const char *const secrets[] = {"authorized_keys", "ssh_password", "sftp_authorized_keys", "ub820_sftp.cfg", "ssh_hostkey",
                                      "ub820_sftp.cfg.bad", "ssh_hostkey.bad"};   /* the .bad copies: their 8.3 aliases too */
 const char *name, *c = p;
 /* protect the loader file at any depth */
 for (;;) {
  const char *e = c;
  while (*e && *e != '/') e++;
  if ((size_t)(e - c) == 10) {
   char comp[11];
   for (unsigned k = 0; k < 10; k++) comp[k] = c[k];
   comp[10] = 0;
   if (ub_un_same_name(comp, "LOADER.MKV")) return UB_SP_HIDDEN;
  }
  if (!*e) break;
  c = e + 1;
 }
 if (ub_sp_in(p, "sub", &name)) {
  for (unsigned k = 0; k < sizeof secrets / sizeof *secrets; k++) if (ub_un_matching_names(name, secrets[k])) return UB_SP_HIDDEN;
  {
   static const char fam[] = "ssh_hostkey.";
   unsigned k = 0;
   while (fam[k] && ub_un_upper(name[k]) == ub_un_upper(fam[k])) k++;
   if (!fam[k]) return UB_SP_HIDDEN;                                       /* every ssh_hostkey.* */
  }
  if (ub_un_same_name(name, "ub820_sftp.cfg.bad")) return UB_SP_HIDDEN;
  if (ub_sp_staging(name)) return UB_SP_HIDDEN;
  if (ub_un_same_name(name, "engage")) return UB_SP_READONLY;
  /* FAT resolves a short name to its long-named file: an 8.3 alias (NAME~N.EXT) in sub/ may be one of
   * Helper's files; such a name is read-only here (the user's own files keep their long names) */
  if (ub_un_short_83(name)) for (const char *t = name; *t; t++) if (*t == '~') return UB_SP_READONLY;
 }
 if (ub_sp_below_ub820(p) && ub_sp_staging(ub_sp_last(p))) return UB_SP_HIDDEN;
 if (!p[sizeof UB_SP_ROOT - 1] || ub_sp_is(p, "sub") || ub_sp_is(p, "ub820")) return UB_SP_READONLY;
 {
  /* FAT names have no case: the owned rule (lower case) is asked of the ASCII-folded path */
  char low[UB_SP_PATH_MAX + 1];
  unsigned k = 0;
  for (; p[k] && k < UB_SP_PATH_MAX; k++) low[k] = p[k] >= 'A' && p[k] <= 'Z' ? (char)(p[k] + 32) : p[k];
  low[k] = 0;
  if (p[k] || ub_ufs_owned(low)) return UB_SP_READONLY;
 }
 return UB_SP_USER;
}
#endif
