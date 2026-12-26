/* The user's fonts from the stick (UB_ST_USER_FONT_DIR): the one header of their limits, their vocabulary and the two
 * byte formats both ends share. Pure: no I/O, no allocation, no other Helper header than the looks' names.
 *
 * Writers and readers:
 *   index   engage's user-font owner (features/subtitles/helper/user_fonts.h) puts it as a bus blob whose ref rides
 *           in the STYLE topic (style_wire.h); the room reads it. Display data only: the room never sends a file
 *           name back, it saves the family user:<id>.
 *   record  the font checker (tools/fontcheck/fontcheck.c) writes one to its stdout; the owner reads it after it
 *           reaped the checker with exit 0.
 * Little-endian, byte by byte (any alignment). Every reader refuses a field outside its rule, so a reader that
 * accepted a buffer can show every field without checking it again. */
#ifndef UB_FONT_INDEX_H
#define UB_FONT_INDEX_H
#include <stddef.h>
#include <stdint.h>
#include "lib/subtext/include/ub_subtext_looks.h"

/* ---- shared limits ----------------------------------------------------
 * per font file, all fonts offered together, fonts offered; the store's ceiling for a user file
 * (platform/store/ufs_abi.h UB_UFS_USER_FILE_MAX) is at least UB_UF_FILE_MAX (asserted where both are seen). */
#define UB_UF_FILE_MAX   (16u << 20)
#define UB_UF_TOTAL_MAX  (32u << 20)
#define UB_UF_FONTS_MAX  16u
#define UB_UF_BATCH_MAX  UB_UF_FILE_MAX   /* the listed bytes of one batch of reads: a single font always fits alone */
#define UB_UF_ROWS       32u              /* rows the index carries (fonts and greyed files); the rest is "more" */
#define UB_UF_CHECK_MS   20000u           /* one checker's wall time, from its fork (and its own alarm) */
#define UB_UF_TEXT_MAX   4u               /* user fonts TEXT keeps registered at once */
/* TEXT's engine heap (engines/text_limits.h) holds the largest font beside the looks' work; TEXT registers ten
 * fonts of the engine's sixteen before any user font (5 ROM, 2 CJK, 3 bundled). */
_Static_assert(UB_UF_FILE_MAX <= (24u << 20), "a user font fits TEXT's engine heap");
_Static_assert(10u + UB_UF_TEXT_MAX <= 16u, "TEXT's user fonts fit the engine's font slots");
_Static_assert(UB_UF_FONTS_MAX <= UB_UF_ROWS && UB_UF_FILE_MAX <= UB_UF_TOTAL_MAX, "limits in order");

/* ---- the checker's sandbox (engage sets the rlimits before exec, the checker sets CORE and AS again) ------------ */
#include "platform/store/jail.h"
#define UB_UF_JAIL_DIR       UB_CHILD_JAIL   /* empty, the checker's root after it loaded the library */
#define UB_UF_CHECK_UID      65534u                            /* the unused uid and gid it drops to */
#define UB_UF_CHECK_AS       (160u << 20)
#define UB_UF_CHECK_CPU_S    15u
#define UB_UF_CHECK_FSIZE    4096u
#define UB_UF_CHECK_NOFILE   16u
#define UB_UF_CHECK_EXIT_SIGNAL 70   /* a fatal signal, handled (no core, no record) */
#define UB_UF_CHECK_EXIT_SETUP  71   /* a setup or sandbox step failed (no record) */

/* ---- vocabulary (the end member bounds every reader; switches list every member, no default) ---- */
enum ub_font_scan {
 UB_FS_NO_STICK = 0,   /* no readable stick */
 UB_FS_READING,        /* the folder is being listed or its files read */
 UB_FS_CHECKING,       /* fonts are being checked */
 UB_FS_DONE,           /* every row is final */
 UB_FS_NO_ENGINE,      /* the text engine is not published (the checker needs it) */
 UB_FS_FAILED,         /* the listing failed for this attachment */
 UB_FS_UNAVAILABLE,    /* the RAM directory or the checker's authority is missing */
 UB_FS_END
};
enum ub_font_why {
 UB_FW_OK = 0,         /* checked; offered */
 UB_FW_TOO_LARGE,      /* larger than UB_UF_FILE_MAX */
 UB_FW_OVER_BUDGET,    /* would take the fonts over UB_UF_TOTAL_MAX */
 UB_FW_TOO_MANY,       /* past UB_UF_FONTS_MAX */
 UB_FW_EMPTY,          /* zero bytes */
 UB_FW_COLLECTION,     /* .ttc / .otc */
 UB_FW_WEBFONT,        /* .woff / .woff2 */
 UB_FW_NAME,           /* a name the store cannot pass back (ub_ufs_user_file) */
 UB_FW_UNREADABLE,     /* reads failed, its size changed, or it could not be kept in RAM */
 UB_FW_NOT_FONT,       /* the checker could not use it */
 UB_FW_CHECK_FAILED,   /* the checker crashed, ran out of time or memory, or reported nothing valid */
 UB_FW_SAME_AS,        /* the same bytes as an earlier row (same_as) */
 UB_FW_PENDING,        /* not final yet (the scan runs) */
 UB_FW_END
};
enum ub_font_verdict { UB_FC_OK = 1, UB_FC_NOT_FONT, UB_FC_RESOURCE, UB_FC_END };

/* ---- bytes ---------------------------------------------------------------------------------------------------- */
static inline void ub_fi_put16(uint8_t *o, uint16_t v) { o[0] = (uint8_t)v; o[1] = (uint8_t)(v >> 8); }
static inline void ub_fi_put32(uint8_t *o, uint32_t v) { o[0] = (uint8_t)v; o[1] = (uint8_t)(v >> 8); o[2] = (uint8_t)(v >> 16); o[3] = (uint8_t)(v >> 24); }
static inline uint16_t ub_fi_get16(const uint8_t *b) { return (uint16_t)(b[0] | b[1] << 8); }
static inline uint32_t ub_fi_get32(const uint8_t *b) { return (uint32_t)b[0] | (uint32_t)b[1] << 8 | (uint32_t)b[2] << 16 | (uint32_t)b[3] << 24; }
static inline int ub_fi_zero(const uint8_t *b, size_t n) { uint8_t a = 0; for (size_t i = 0; i < n; i++) a |= b[i]; return !a; }

/* A string field of cap bytes: its text, a NUL, then NULs. 1 when s[0..cap) is one and every text byte passes ok. */
static inline int ub_fi_field_ok(const uint8_t *s, size_t cap, size_t *len) {
 size_t n = 0;
 while (n < cap && s[n]) n++;
 if (n == cap || !ub_fi_zero(s + n, cap - n)) return 0;
 *len = n;
 return 1;
}
/* One display unit of s[0..n): its length in bytes, with *ok 1 when it is shown as it is (printable ASCII, or a
 * well-formed UTF-8 sequence of a code point from U+00A0 that is no surrogate, at most U+10FFFF), 0 when it shows as
 * '?' (a control byte, DEL, a C1 control, a malformed or cut sequence: one byte). */
static inline size_t ub_fi_unit(const uint8_t *s, size_t n, int *ok) {
 uint8_t c = s[0];
 uint32_t cp;
 size_t k, i;
 *ok = 0;
 if (c < 0x80) { *ok = c >= 0x20 && c != 0x7f; return 1; }
 if (c >= 0xc2 && c <= 0xdf) { k = 2; cp = c & 0x1fu; }
 else if (c >= 0xe0 && c <= 0xef) { k = 3; cp = c & 0x0fu; }
 else if (c >= 0xf0 && c <= 0xf4) { k = 4; cp = c & 0x07u; }
 else return 1;
 if (n < k) return 1;
 for (i = 1; i < k; i++) { if ((s[i] & 0xc0) != 0x80) return 1; cp = cp << 6 | (s[i] & 0x3fu); }
 if ((k == 3 && cp < 0x800) || (k == 4 && (cp < 0x10000 || cp > 0x10ffff)) || (cp >= 0xd800 && cp <= 0xdfff) || cp < 0xa0) return 1;
 *ok = 1;
 return k;
}
/* 1 when s[0..n) is display-safe text: every unit shown as it is. */
static inline int ub_font_text_ok(const uint8_t *s, size_t n) {
 for (size_t i = 0; i < n;) { int ok; size_t k = ub_fi_unit(s + i, n - i, &ok); if (!ok) return 0; i += k; }
 return 1;
}
/* 1 when s[0..n) is printable ASCII. */
static inline int ub_font_ascii_ok(const uint8_t *s, size_t n) {
 for (size_t i = 0; i < n; i++) if (s[i] < 0x20 || s[i] > 0x7e) return 0;
 return 1;
}

/* ---- the family and the id --------------------------------------------------------------------------------- */
#define UB_FONT_ID_HEX 16u
#define UB_FONT_FAMILY_PREFIX "user:"
#define UB_FONT_FAMILY_BYTES 22u            /* "user:" + 16 hex + NUL */
static inline int ub_font_id_ok(const char *id) {
 for (unsigned i = 0; i < UB_FONT_ID_HEX; i++) if (!((id[i] >= '0' && id[i] <= '9') || (id[i] >= 'a' && id[i] <= 'f'))) return 0;
 return 1;
}
/* id: the first 16 lower-case hex digits of a SHA-256, NUL-terminated */
static inline void ub_font_id_of(char id[UB_FONT_ID_HEX + 1], const uint8_t sha256[32]) {
 static const char hex[] = "0123456789abcdef";
 for (unsigned i = 0; i < UB_FONT_ID_HEX / 2; i++) { id[2 * i] = hex[sha256[i] >> 4]; id[2 * i + 1] = hex[sha256[i] & 15u]; }
 id[UB_FONT_ID_HEX] = 0;
}
/* The one composer of a user font's family (the look's font.family): "user:" and the id's 16 lower-case hex. */
static inline void ub_font_family_put(char out[UB_FONT_FAMILY_BYTES], const char id[UB_FONT_ID_HEX]) {
 const char *p = UB_FONT_FAMILY_PREFIX;
 unsigned n = 0;
 while (*p) out[n++] = *p++;
 for (unsigned i = 0; i < UB_FONT_ID_HEX; i++) out[n++] = id[i];
 out[n] = 0;
}
/* The one reader of a user font's family (TEXT, the room): 1 when family is "user:" and exactly 16 hex digits of
 * either case (the library's grammar, st_style.c family_ok: a look may be written by hand), with id their lower-case
 * form, NUL-terminated (the RAM file's name); 0 for any other family. */
static inline int ub_font_family_get(const char *family, char id[UB_FONT_ID_HEX + 1]) {
 const char *p = UB_FONT_FAMILY_PREFIX;
 unsigned n = 0;
 if (!family) return 0;
 for (; p[n]; n++) if (family[n] != p[n]) return 0;
 for (unsigned i = 0; i < UB_FONT_ID_HEX; i++) {
  char c = family[n + i];
  if (c >= 'A' && c <= 'F') c = (char)(c - 'A' + 'a');
  if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return 0;
  id[i] = c;
 }
 if (family[n + UB_FONT_ID_HEX]) return 0;
 id[UB_FONT_ID_HEX] = 0;
 return 1;
}

/* ---- the index (a bus blob) ---------------------------------------------------------------------------------
 * header 16 B: u32 magic "UFIX", u16 version 1, u16 entry bytes 240, u8 state (enum ub_font_scan), u8 count <= 32,
 *   u8 more (rows not carried, saturating at 255), u8 0, u32 0
 * count entries of 240 B: char id[16] (16 lower-case hex for OK and SAME_AS rows, else 16 zero bytes), u8 why
 *   (enum ub_font_why), u8 same_as (SAME_AS: the earlier OK row it repeats, else 0), u8[6] 0, char name[96] (the
 *   font's name, printable ASCII, may be empty), char file[120] (the file's name made display-safe by
 *   ub_font_file_put, not empty); both NUL-terminated and NUL-padded */
#define UB_FONT_INDEX_HDR   16u
#define UB_FONT_INDEX_ENTRY 240u
#define UB_FONT_INDEX_MAX   (UB_FONT_INDEX_HDR + UB_FONT_INDEX_ENTRY * UB_UF_ROWS)   /* 7,696 */
#define UB_FONT_NAME_BYTES  96u
#define UB_FONT_FILE_BYTES  120u
#define UB_FONT_INDEX_MAGIC ((uint32_t)'U' | (uint32_t)'F' << 8 | (uint32_t)'I' << 16 | (uint32_t)'X' << 24)
_Static_assert(16u + 1u + 1u + 6u + UB_FONT_NAME_BYTES + UB_FONT_FILE_BYTES == UB_FONT_INDEX_ENTRY, "index entry 240 B");
_Static_assert(UB_UF_ROWS <= 255u, "count is a byte");
struct ub_font_index_hdr { uint8_t state, count, more; };
struct ub_font_row {
 char id[UB_FONT_ID_HEX + 1];
 uint8_t why, same_as;
 char name[UB_FONT_NAME_BYTES], file[UB_FONT_FILE_BYTES];
};
static inline uint32_t ub_font_index_bytes(unsigned count) { return UB_FONT_INDEX_HDR + UB_FONT_INDEX_ENTRY * count; }

/* The file's name as the room shows it: printable ASCII and well-formed UTF-8 from U+00A0 kept, every other byte
 * '?'; longer than 119 bytes: cut on a unit boundary at most 116 bytes and "..." added. Always NUL-terminated and
 * NUL-padded to UB_FONT_FILE_BYTES; never empty for a name of at least one byte. */
static inline void ub_font_file_put(char out[UB_FONT_FILE_BYTES], const uint8_t *name, size_t n) {
 const size_t room = UB_FONT_FILE_BYTES - 1u, cut = room - 3u;
 size_t total = 0, used = 0, i, k;
 int ok;
 for (i = 0; i < n; i += k) { k = ub_fi_unit(name + i, n - i, &ok); total += ok ? k : 1u; }
 for (i = 0; i < n; i += k) {
  size_t w;
  k = ub_fi_unit(name + i, n - i, &ok);
  w = ok ? k : 1u;
  if (total > room && used + w > cut) break;
  if (ok) for (size_t j = 0; j < k; j++) out[used++] = (char)name[i + j];
  else out[used++] = '?';
 }
 if (total > room) { out[used++] = '.'; out[used++] = '.'; out[used++] = '.'; }
 while (used < UB_FONT_FILE_BYTES) out[used++] = 0;
}
/* A font name as the index carries it: printable ASCII kept, any other byte '?', cut to cap - 1 bytes, NUL-padded. */
static inline void ub_font_ascii_put(char *out, size_t cap, const char *in) {
 size_t n = 0;
 while (in && in[n] && n + 1u < cap) { uint8_t c = (uint8_t)in[n]; out[n] = c >= 0x20 && c <= 0x7e ? (char)c : '?'; n++; }
 while (n < cap) out[n++] = 0;
}

static inline void ub_font_index_put_hdr(uint8_t *out, const struct ub_font_index_hdr *h) {
 ub_fi_put32(out, UB_FONT_INDEX_MAGIC); ub_fi_put16(out + 4, 1); ub_fi_put16(out + 6, UB_FONT_INDEX_ENTRY);
 out[8] = h->state; out[9] = h->count; out[10] = h->more; out[11] = 0; ub_fi_put32(out + 12, 0);
}
/* row i of the index at out (the header's buffer) */
static inline void ub_font_index_put_row(uint8_t *out, unsigned i, const struct ub_font_row *r) {
 uint8_t *o = out + UB_FONT_INDEX_HDR + UB_FONT_INDEX_ENTRY * i;
 int named = r->why == UB_FW_OK || r->why == UB_FW_SAME_AS;
 size_t k;
 for (k = 0; k < UB_FONT_ID_HEX; k++) o[k] = named ? (uint8_t)r->id[k] : 0;
 o[16] = r->why; o[17] = r->why == UB_FW_SAME_AS ? r->same_as : 0;
 for (k = 18; k < 24; k++) o[k] = 0;
 for (k = 0; k < UB_FONT_NAME_BYTES; k++) o[24 + k] = (uint8_t)r->name[k];
 for (k = 0; k < UB_FONT_FILE_BYTES; k++) o[120 + k] = (uint8_t)r->file[k];
}
static inline void ub_font_index_row(const uint8_t *b, unsigned i, struct ub_font_row *r) {
 const uint8_t *o = b + UB_FONT_INDEX_HDR + UB_FONT_INDEX_ENTRY * i;
 size_t k;
 for (k = 0; k < UB_FONT_ID_HEX; k++) r->id[k] = (char)o[k];
 r->id[UB_FONT_ID_HEX] = 0;
 r->why = o[16]; r->same_as = o[17];
 for (k = 0; k < UB_FONT_NAME_BYTES; k++) r->name[k] = (char)o[24 + k];
 for (k = 0; k < UB_FONT_FILE_BYTES; k++) r->file[k] = (char)o[120 + k];
}
/* 0: b[0..n) is a whole valid index (every row too: ub_font_index_row then needs no check); -1: refused. */
static inline int ub_font_index_get(const uint8_t *b, uint32_t n, struct ub_font_index_hdr *h) {
 unsigned i;
 h->state = h->count = h->more = 0;
 if (!b || n < UB_FONT_INDEX_HDR || ub_fi_get32(b) != UB_FONT_INDEX_MAGIC || ub_fi_get16(b + 4) != 1u ||
     ub_fi_get16(b + 6) != UB_FONT_INDEX_ENTRY || b[8] >= UB_FS_END || b[9] > UB_UF_ROWS || b[11] || ub_fi_get32(b + 12) ||
     n != ub_font_index_bytes(b[9]))
  return -1;
 for (i = 0; i < b[9]; i++) {
  const uint8_t *o = b + UB_FONT_INDEX_HDR + UB_FONT_INDEX_ENTRY * i;
  size_t len;
  uint8_t why = o[16];
  int named = why == UB_FW_OK || why == UB_FW_SAME_AS;
  if (why >= UB_FW_END || !ub_fi_zero(o + 18, 6)) return -1;
  if (named ? !ub_font_id_ok((const char *)o) : !ub_fi_zero(o, UB_FONT_ID_HEX)) return -1;
  if (why == UB_FW_SAME_AS) {
   if (o[17] >= i || b[UB_FONT_INDEX_HDR + UB_FONT_INDEX_ENTRY * o[17] + 16] != UB_FW_OK) return -1;
  } else if (o[17]) return -1;
  if (!ub_fi_field_ok(o + 24, UB_FONT_NAME_BYTES, &len) || !ub_font_ascii_ok(o + 24, len)) return -1;
  if (!ub_fi_field_ok(o + 120, UB_FONT_FILE_BYTES, &len) || !len || !ub_font_text_ok(o + 120, len)) return -1;
 }
 h->state = b[8]; h->count = b[9]; h->more = b[10];
 return 0;
}

/* ---- the checker's record (its stdout, one write) -----------------------------------------------------------
 *   +0 u32 magic "UFCK"  +4 u8 k (the candidate row)  +5 u8 verdict (enum ub_font_verdict)  +6 u16 detail (the step
 *   that decided: UB_FC_D_*, << 8, | the library's code negated)  +8 u32 seq (the scan)  +12 u32 bytes (the font's
 *   size, 1..UB_UF_FILE_MAX)  +16 u32 ino_lo  +20 u32 dev_lo (of fd 0: the staged file it was given)
 *   +24 u8 sha256[32] (of the bytes it mapped)  +56 u32 ft_used (FreeType's memory after the renders)
 *   +60 char family[64]  +124 char style[56] (printable ASCII, NUL-terminated, NUL-padded)  +180 u8[12] 0 */
#define UB_FC_RECORD_BYTES 192u
#define UB_FC_MAGIC ((uint32_t)'U' | (uint32_t)'F' << 8 | (uint32_t)'C' << 16 | (uint32_t)'K' << 24)
#define UB_FC_FAMILY_BYTES 64u
#define UB_FC_STYLE_BYTES 56u
enum { UB_FC_D_NONE = 0, UB_FC_D_MAP, UB_FC_D_ENGINE, UB_FC_D_ADD, UB_FC_D_INFO, UB_FC_D_LAYOUT, UB_FC_D_RENDER, UB_FC_D_BLANK };
struct ub_fc_record {
 uint8_t k, verdict;
 uint16_t detail;
 uint32_t seq, bytes, ino_lo, dev_lo;
 uint8_t sha256[32];
 uint32_t ft_used;
 char family[UB_FC_FAMILY_BYTES], style[UB_FC_STYLE_BYTES];
};
_Static_assert(60u + UB_FC_FAMILY_BYTES + UB_FC_STYLE_BYTES + 12u == UB_FC_RECORD_BYTES, "checker record 192 B");
static inline void ub_fc_record_put(uint8_t out[UB_FC_RECORD_BYTES], const struct ub_fc_record *r) {
 size_t i;
 ub_fi_put32(out, UB_FC_MAGIC); out[4] = r->k; out[5] = r->verdict; ub_fi_put16(out + 6, r->detail);
 ub_fi_put32(out + 8, r->seq); ub_fi_put32(out + 12, r->bytes); ub_fi_put32(out + 16, r->ino_lo); ub_fi_put32(out + 20, r->dev_lo);
 for (i = 0; i < 32; i++) out[24 + i] = r->sha256[i];
 ub_fi_put32(out + 56, r->ft_used);
 for (i = 0; i < UB_FC_FAMILY_BYTES; i++) out[60 + i] = (uint8_t)r->family[i];
 for (i = 0; i < UB_FC_STYLE_BYTES; i++) out[124 + i] = (uint8_t)r->style[i];
 for (i = 180; i < UB_FC_RECORD_BYTES; i++) out[i] = 0;
}
/* 0: b[0..n) is one valid record answering (seq, k); -1: refused (any other length, magic, request, verdict, size,
 * a name field outside its rule, a pad byte). */
static inline int ub_fc_record_get(const uint8_t *b, uint32_t n, uint32_t seq, uint8_t k, struct ub_fc_record *r) {
 size_t i, len;
 if (!b || n != UB_FC_RECORD_BYTES || ub_fi_get32(b) != UB_FC_MAGIC || b[4] != k || ub_fi_get32(b + 8) != seq ||
     !b[5] || b[5] >= UB_FC_END || !ub_fi_zero(b + 180, UB_FC_RECORD_BYTES - 180))
  return -1;
 r->k = b[4]; r->verdict = b[5]; r->detail = ub_fi_get16(b + 6); r->seq = ub_fi_get32(b + 8);
 r->bytes = ub_fi_get32(b + 12); r->ino_lo = ub_fi_get32(b + 16); r->dev_lo = ub_fi_get32(b + 20);
 if (!r->bytes || r->bytes > UB_UF_FILE_MAX) return -1;
 for (i = 0; i < 32; i++) r->sha256[i] = b[24 + i];
 r->ft_used = ub_fi_get32(b + 56);
 if (!ub_fi_field_ok(b + 60, UB_FC_FAMILY_BYTES, &len) || !ub_font_ascii_ok(b + 60, len)) return -1;
 if (!ub_fi_field_ok(b + 124, UB_FC_STYLE_BYTES, &len) || !ub_font_ascii_ok(b + 124, len)) return -1;
 for (i = 0; i < UB_FC_FAMILY_BYTES; i++) r->family[i] = (char)b[60 + i];
 for (i = 0; i < UB_FC_STYLE_BYTES; i++) r->style[i] = (char)b[124 + i];
 return 0;
}
#endif
