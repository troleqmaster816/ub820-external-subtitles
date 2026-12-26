/* The user fonts' header (features/subtitles/model/font_index.h), host, ASan/UBSan:
 *   C1  the index: round trip of 32 rows of every kind, the display-safe file name over an edge corpus (NUL-free
 *       control bytes, 0x1a, DEL, C1 controls, CP932 bytes, broken, overlong and surrogate UTF-8, a cut inside a code
 *       point, the longest names), and every refusal
 *   C2  the vocabulary: every scan state and every row reason round-trips, the end and past it are refused; the
 *       switches below list every member and have no default (-Wswitch: an appended value without its case fails
 *       the build)
 *   C3  the checker's record: round trip, and every refusal (another request's seq or k, length, magic, verdict,
 *       size, a name field outside its rule, a pad byte)
 * and the limits against the store's ceiling and TEXT's engine. */
#include "features/subtitles/model/font_index.h"
#include "platform/store/ufs_abi.h"
#include "lib/subtext/include/ub_subtext_looks.h"
#include <stdio.h>
#include <string.h>

static int fails;
#define CHECK(c) do { if (!(c)) { fails++; printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); } } while (0)

_Static_assert(UB_UF_FILE_MAX <= UB_UFS_USER_FILE_MAX, "a user font is a user file the store reads");
_Static_assert(UB_FONT_INDEX_MAX == 7696u, "the largest index");

static const char *scan_name(enum ub_font_scan s) {
 switch (s) {
 case UB_FS_NO_STICK: return "no stick";
 case UB_FS_READING: return "reading";
 case UB_FS_CHECKING: return "checking";
 case UB_FS_DONE: return "done";
 case UB_FS_NO_ENGINE: return "no engine";
 case UB_FS_FAILED: return "failed";
 case UB_FS_UNAVAILABLE: return "unavailable";
 case UB_FS_END: break;
 }
 return 0;
}
static const char *why_name(enum ub_font_why w) {
 switch (w) {
 case UB_FW_OK: return "ok";
 case UB_FW_TOO_LARGE: return "too large";
 case UB_FW_OVER_BUDGET: return "over budget";
 case UB_FW_TOO_MANY: return "too many";
 case UB_FW_EMPTY: return "empty";
 case UB_FW_COLLECTION: return "collection";
 case UB_FW_WEBFONT: return "web font";
 case UB_FW_NAME: return "name";
 case UB_FW_UNREADABLE: return "unreadable";
 case UB_FW_NOT_FONT: return "not a font";
 case UB_FW_CHECK_FAILED: return "check failed";
 case UB_FW_SAME_AS: return "same as";
 case UB_FW_PENDING: return "pending";
 case UB_FW_END: break;
 }
 return 0;
}

/* the display-safe name of n bytes, and its length */
static size_t shown(const char *in, size_t n, char out[UB_FONT_FILE_BYTES]) {
 size_t k = 0;
 ub_font_file_put(out, (const uint8_t *)in, n);
 while (k < UB_FONT_FILE_BYTES && out[k]) k++;
 return k;
}
static void file_names(void) {
#define C(in, want) {in, sizeof in - 1u, want}
 static const struct { const char *in; size_t n; const char *want; } c[] = {
  C("Open Sans, Bold.otf", "Open Sans, Bold.otf"),
  C("Za\xc5\xbc\xc3\xb3\xc5\x82\xc4\x87 g\xc4\x99\xc5\x9bl\xc4\x85.ttf", "Za\xc5\xbc\xc3\xb3\xc5\x82\xc4\x87 g\xc4\x99\xc5\x9bl\xc4\x85.ttf"),
  C("a\x01" "b.ttf", "a?b.ttf"),
  C("Za\x1a\x1a.ttf", "Za??.ttf"),                         /* CP932's substitute byte */
  C("x\x7fy", "x?y"),
  C("\xc2\x85" "c1", "??c1"),                              /* a C1 control, well-formed: not shown */
  C("\xc2\xa0nb", "\xc2\xa0nb"),                           /* U+00A0: the first shown */
  C("\x82\xa0\x82\xa2.ttf", "????.ttf"),                   /* CP932 bytes */
  C("\xe2\x82.ttf", "??.ttf"),                             /* a cut sequence */
  C("\xc0\x80", "??"),                                     /* overlong */
  C("\xed\xa0\x80", "???"),                                /* a surrogate */
  C("\xf4\x90\x80\x80", "????"),                           /* past U+10FFFF */
  C("\xf0\x9f\x98\x80.ttf", "\xf0\x9f\x98\x80.ttf"),       /* four bytes, kept */
  C("\xe0\x80\xaf", "???"),                                /* overlong three */
 };
 char out[UB_FONT_FILE_BYTES], in[300];
 size_t n, i;
 for (i = 0; i < sizeof c / sizeof c[0]; i++) {
  n = shown(c[i].in, c[i].n, out);
  if (n != strlen(c[i].want) || memcmp(out, c[i].want, n)) { printf("FAIL file name %zu: \"%s\"\n", i, out); fails++; }
  CHECK(ub_font_text_ok((const uint8_t *)out, n));
 }
 /* 119 bytes fit; 120 are cut to 116 and "..." */
 memset(in, 'a', sizeof in);
 n = shown(in, 119, out); CHECK(n == 119 && out[118] == 'a');
 n = shown(in, 120, out); CHECK(n == 119 && !memcmp(out + 116, "...", 3) && out[115] == 'a');
 /* two-byte letters: never cut inside one */
 for (i = 0; i + 1 < 254; i += 2) { in[i] = (char)0xc4; in[i + 1] = (char)0x85; }
 n = shown(in, 254, out);
 CHECK(n <= 119 && !memcmp(out + n - 3, "...", 3) && ub_font_text_ok((const uint8_t *)out, n) && (n - 3) % 2 == 0);
 /* three-byte letters, and a name of only invalid bytes */
 for (i = 0; i + 2 < 255; i += 3) { in[i] = (char)0xe2; in[i + 1] = (char)0x80; in[i + 2] = (char)0x94; }
 n = shown(in, 255, out);
 CHECK(n <= 119 && ub_font_text_ok((const uint8_t *)out, n) && (n - 3) % 3 == 0);
 memset(in, 0x81, 255);
 n = shown(in, 255, out); CHECK(n == 119 && out[0] == '?');
 for (i = n; i < UB_FONT_FILE_BYTES; i++) CHECK(!out[i]);
 /* every byte alone: shown, or '?' */
 for (i = 1; i < 256; i++) {
  char b = (char)i;
  n = shown(&b, 1, out);
  CHECK(n == 1 && (uint8_t)out[0] == (i < 0x20 || i >= 0x7f ? '?' : i) && ub_font_text_ok((const uint8_t *)out, 1));
 }
}

static void row_fill(struct ub_font_row *r, unsigned i) {
 memset(r, 0, sizeof *r);
 r->why = (uint8_t)(i % UB_FW_END);
 if (r->why == UB_FW_SAME_AS) r->same_as = 0;   /* row 0 is OK */
 snprintf(r->id, sizeof r->id, "%016x", 0xabcdef00u + i);
 snprintf(r->name, sizeof r->name, "Font %u Bold", i);
 ub_font_file_put(r->file, (const uint8_t *)"Za\xc5\xbc\xc3\xb3\xc5\x82\xc4\x87.ttf", 14);
}
static uint8_t idx[UB_FONT_INDEX_MAX + UB_FONT_INDEX_ENTRY];   /* room for a 33rd row */
static uint32_t index_make(unsigned count, uint8_t state, uint8_t more) {
 struct ub_font_index_hdr h = {state, (uint8_t)count, more};
 struct ub_font_row r;
 ub_font_index_put_hdr(idx, &h);
 for (unsigned i = 0; i < count; i++) { row_fill(&r, i); ub_font_index_put_row(idx, i, &r); }
 return ub_font_index_bytes(count);
}
static void index_codec(void) {
 struct ub_font_index_hdr h;
 struct ub_font_row r, w;
 uint32_t n = index_make(UB_UF_ROWS, UB_FS_DONE, 255), i;
 CHECK(n == UB_FONT_INDEX_MAX && ub_font_index_get(idx, n, &h) == 0 && h.count == UB_UF_ROWS && h.state == UB_FS_DONE && h.more == 255);
 for (i = 0; i < UB_UF_ROWS; i++) {
  row_fill(&w, i);
  ub_font_index_row(idx, i, &r);
  if (w.why != UB_FW_OK && w.why != UB_FW_SAME_AS) memset(w.id, 0, UB_FONT_ID_HEX);   /* only fonts carry an id */
  CHECK(r.why == w.why && r.same_as == w.same_as && !memcmp(r.id, w.id, UB_FONT_ID_HEX) && !strcmp(r.name, w.name) && !strcmp(r.file, w.file));
 }
 n = index_make(0, UB_FS_NO_STICK, 0); CHECK(n == 16 && ub_font_index_get(idx, n, &h) == 0 && !h.count);
 /* refusals */
#define REFUSED(edit) do { n = index_make(4, UB_FS_DONE, 0); edit; CHECK(ub_font_index_get(idx, n, &h) == -1); } while (0)
 REFUSED(idx[0] ^= 1);                                   /* magic */
 REFUSED(idx[4] = 2);                                    /* version */
 REFUSED(idx[6] = 239);                                  /* entry size */
 REFUSED(idx[8] = UB_FS_END);                            /* state past the end */
 REFUSED(idx[11] = 1);                                   /* pad */
 REFUSED(idx[13] = 1);                                   /* reserved */
 REFUSED(n -= 1);                                        /* length */
 REFUSED(n += 1);
 REFUSED(idx[9] = 5);                                    /* count against the length */
 {
  uint8_t *e1 = idx + 16 + 240, *e3 = idx + 16 + 3 * 240;   /* row 1 TOO_LARGE, row 3 TOO_MANY */
  REFUSED(e1[16] = UB_FW_END);                          /* why past the end */
  REFUSED(e1[0] = 'a');                                 /* an id on a row that is no font */
  REFUSED(idx[16] = 'A');                               /* row 0 (OK): upper-case hex */
  REFUSED(idx[16 + 15] = 'g');
  REFUSED(e1[18] = 1);                                  /* pad */
  REFUSED(e1[17] = 1);                                  /* same_as on a row that is not SAME_AS */
  REFUSED(e1[24 + 2] = 0x7f);                           /* name: DEL */
  REFUSED(e1[24 + 3] = (uint8_t)0xc3);                  /* name: not ASCII */
  REFUSED(e1[24 + 40] = 'x');                           /* name: a byte after its NUL */
  REFUSED(memset(e1 + 24, 'x', 96));                    /* name: no NUL */
  REFUSED(memset(e1 + 120, 0, 120));                    /* file: empty */
  REFUSED(e1[120] = 0xc2; e1[121] = 0x85);              /* file: a C1 control */
  REFUSED(e1[120] = 0x1a);                              /* file: CP932's substitute */
  REFUSED(memset(e1 + 120, 'x', 120));                  /* file: no NUL */
  /* SAME_AS: backwards to an OK row only */
  REFUSED(e3[16] = UB_FW_SAME_AS; memcpy(e3, "0123456789abcdef", 16); e3[17] = 3);   /* itself */
  REFUSED(e3[16] = UB_FW_SAME_AS; memcpy(e3, "0123456789abcdef", 16); e3[17] = 1);   /* a row that is no font */
  REFUSED(e3[16] = UB_FW_OK; memcpy(e3, "0123456789abcdef", 16);                      /* forwards, to a later OK row */
          e1[16] = UB_FW_SAME_AS; memcpy(e1, "0123456789abcdef", 16); e1[17] = 3);
  n = index_make(4, UB_FS_DONE, 0); e3[16] = UB_FW_SAME_AS; memcpy(e3, "0123456789abcdef", 16); e3[17] = 0;
  CHECK(ub_font_index_get(idx, n, &h) == 0);
 }
 /* more than 32 rows */
 {
  struct ub_font_index_hdr hh = {UB_FS_DONE, UB_UF_ROWS + 1u, 0};
  n = index_make(UB_UF_ROWS, UB_FS_DONE, 0);
  ub_font_index_put_hdr(idx, &hh); memset(idx + n, 0, 240); n += 240;
  row_fill(&r, 0); r.why = UB_FW_TOO_MANY; ub_font_index_put_row(idx, UB_UF_ROWS, &r);
  CHECK(ub_font_index_get(idx, n, &h) == -1);
 }
}

static void vocabulary(void) {
 struct ub_font_index_hdr h;
 struct ub_font_row r;
 uint32_t n;
 unsigned v;
 for (v = 0; v <= UB_FS_END; v++) {
  n = index_make(0, (uint8_t)v, 0);
  CHECK((ub_font_index_get(idx, n, &h) == 0) == (v < UB_FS_END) && (scan_name((enum ub_font_scan)v) != 0) == (v < UB_FS_END));
 }
 for (v = 0; v <= UB_FW_END; v++) {
  n = index_make(2, UB_FS_DONE, 0);
  row_fill(&r, 1); r.why = (uint8_t)v; r.same_as = 0; ub_font_index_put_row(idx, 1, &r);
  CHECK((ub_font_index_get(idx, n, &h) == 0) == (v < UB_FW_END) && (why_name((enum ub_font_why)v) != 0) == (v < UB_FW_END));
  if (v < UB_FW_END) { struct ub_font_row g; ub_font_index_row(idx, 1, &g); CHECK(g.why == v); }
 }
}

static void record(void) {
 struct ub_fc_record w, r;
 uint8_t b[UB_FC_RECORD_BYTES + 1];
 memset(&w, 0, sizeof w);
 w.k = 31; w.verdict = UB_FC_OK; w.detail = 0x0305; w.seq = 0xfffffffeu; w.bytes = UB_UF_FILE_MAX; w.ino_lo = 0x89abcdefu; w.dev_lo = 0x801u;
 for (unsigned i = 0; i < 32; i++) w.sha256[i] = (uint8_t)(0xc0 + i);
 w.ft_used = 358608u;
 ub_font_ascii_put(w.family, sizeof w.family, "Noto Serif JP");
 ub_font_ascii_put(w.style, sizeof w.style, "Regular\x01\xc3");      /* the composer: '?' for the rest */
 CHECK(!strcmp(w.style, "Regular??"));
 ub_fc_record_put(b, &w);
 CHECK(ub_fc_record_get(b, UB_FC_RECORD_BYTES, 0xfffffffeu, 31, &r) == 0 && !memcmp(&r, &w, sizeof w));
 CHECK(b[0] == 'U' && b[1] == 'F' && b[2] == 'C' && b[3] == 'K' && b[56] == 0xd0 && b[57] == 0x78 && b[58] == 0x05);
#define RREF(edit) do { ub_fc_record_put(b, &w); edit; CHECK(ub_fc_record_get(b, UB_FC_RECORD_BYTES, 0xfffffffeu, 31, &r) == -1); } while (0)
 RREF(b[0] = 'X');
 RREF(b[4] = 30);                                         /* another candidate */
 RREF(b[8] ^= 1);                                         /* another scan */
 RREF(b[5] = 0);
 RREF(b[5] = UB_FC_END);
 RREF(memset(b + 12, 0, 4));                              /* size 0 */
 RREF(b[12] = 1; b[13] = 0; b[14] = 0; b[15] = 1);        /* over UB_UF_FILE_MAX */
 RREF(b[60 + 3] = 0x7f);
 RREF(memset(b + 60, 'A', 64));                           /* family: no NUL */
 RREF(b[124 + 50] = 'x');                                 /* style: a byte after its NUL */
 RREF(b[191] = 1);                                        /* pad */
 ub_fc_record_put(b, &w);
 CHECK(ub_fc_record_get(b, UB_FC_RECORD_BYTES - 1, 0xfffffffeu, 31, &r) == -1 && ub_fc_record_get(b, UB_FC_RECORD_BYTES + 1, 0xfffffffeu, 31, &r) == -1);
 CHECK(ub_fc_record_get(b, UB_FC_RECORD_BYTES, 0xfffffffeu, 31, &r) == 0);
}

static void ids(void) {
 uint8_t sha[32];
 char id[UB_FONT_ID_HEX + 1], fam[UB_FONT_FAMILY_BYTES];
 for (unsigned i = 0; i < 32; i++) sha[i] = (uint8_t)(0xfa - i);
 ub_font_id_of(id, sha);
 CHECK(!strcmp(id, "faf9f8f7f6f5f4f3") && ub_font_id_ok(id));
 ub_font_family_put(fam, id);
 CHECK(!strcmp(fam, "user:faf9f8f7f6f5f4f3") && strlen(fam) + 1u == UB_FONT_FAMILY_BYTES);
 CHECK(!ub_font_id_ok("FAF9F8F7F6F5F4F3") && !ub_font_id_ok("faf9f8f7f6f5f4f") && !ub_font_id_ok("faf9f8f7f6f5f4fg"));
 CHECK(!strcmp(UB_UF_JAIL_DIR, "/tmp/.ub820_fonts/jail"));
 /* the family's reader: the composer's output back to its id; upper-case hex (a look written by hand) to the
  * lower-case id; any other family refused */
 {
  char got[UB_FONT_ID_HEX + 1];
  static const char *const bad[] = {"user:faf9f8f7f6f5f4f", "user:faf9f8f7f6f5f4f3a", "user:faf9f8f7f6f5f4fg", "User:faf9f8f7f6f5f4f3",
                                    "user faf9f8f7f6f5f4f3", "bundled:NotoSans", "rom:F015T", "user:", "", "user:faf9f8f7f6f5f4f3\n"};
  memset(got, 'x', sizeof got);
  CHECK(ub_font_family_get(fam, got) && !strcmp(got, id));
  memset(got, 'x', sizeof got);
  CHECK(ub_font_family_get("user:FAF9f8F7f6F5f4F3", got) && !strcmp(got, "faf9f8f7f6f5f4f3"));
  for (unsigned i = 0; i < sizeof bad / sizeof bad[0]; i++) CHECK(!ub_font_family_get(bad[i], got));
  CHECK(!ub_font_family_get(0, got));
 }
}

int main(void) {
 file_names();
 index_codec();
 vocabulary();
 record();
 ids();
 printf(fails ? "font_index_check FAILED (%d)\n" : "font_index_check passed (C1 index and file names, C2 vocabulary, C3 checker record, ids and the family reader)%.0d\n", fails);
 return fails != 0;
}
