/* The SFTP document sub/ub820_sftp.cfg (store domain UB_STORE_D_SFTP, a DOCUMENT; producer: engage's
 * [sftp] module): the server's two secrets, one grammar for reading and writing it.
 *
 *   password=<8 characters of UB_SFTP_ALPHABET>\n
 *   hostkey=<64 lowercase hex digits: the Ed25519 seed>\n
 *
 * Exactly these lines, each at most once, in any order, every line ended by LF; nothing else (no CR,
 * no NUL, no other key, no blank line). A document outside this grammar is unparsable as a whole:
 * the store keeps it aside as sub/ub820_sftp.cfg.bad before it is replaced (DOCUMENT kind, before).
 * Pure: no I/O, no state. */
#ifndef UB_SFTP_DOC_H
#define UB_SFTP_DOC_H
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define UB_SFTP_PASS_LEN 8u
#define UB_SFTP_SEED_LEN 32u
/* 32 symbols, no 0/O/1/I/L: 5 bits each, 40 bits in 8 characters */
#define UB_SFTP_ALPHABET "23456789ABCDEFGHJKLMNPQRSTUVWXYZ"
#define UB_SFTP_DOC_MAX 96u   /* 18 + 73 bytes when both lines are present */

struct ub_sftp_secrets {
 uint8_t have_pass, have_seed;
 char pass[UB_SFTP_PASS_LEN + 1];
 uint8_t seed[UB_SFTP_SEED_LEN];
};

static inline int ub_sftp_pass_ok(const char *p, size_t n) {
 if (n != UB_SFTP_PASS_LEN) return 0;
 for (size_t i = 0; i < n; i++) if (!p[i] || !memchr(UB_SFTP_ALPHABET, p[i], sizeof UB_SFTP_ALPHABET - 1)) return 0;
 return 1;
}
static inline int ub_sftp_hex(char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1; }
/* 0 and s filled (have_* for the lines present); -1 the bytes are not a document of this grammar
 * (s then says nothing). An empty document (n 0) is a valid one with neither line. */
static inline int ub_sftp_doc_parse(const uint8_t *b, size_t n, struct ub_sftp_secrets *s) {
 size_t i = 0;
 memset(s, 0, sizeof *s);
 if (n > UB_SFTP_DOC_MAX) return -1;
 while (i < n) {
  const char *line = (const char *)b + i;
  const uint8_t *lf = memchr(b + i, '\n', n - i);
  size_t len;
  if (!lf) return -1;                                   /* the last line has no LF */
  len = (size_t)(lf - (b + i));
  if (len > 9 && !memcmp(line, "password=", 9)) {
   if (s->have_pass || !ub_sftp_pass_ok(line + 9, len - 9)) return -1;
   memcpy(s->pass, line + 9, UB_SFTP_PASS_LEN); s->pass[UB_SFTP_PASS_LEN] = 0; s->have_pass = 1;
  } else if (len == 8 + 2 * UB_SFTP_SEED_LEN && !memcmp(line, "hostkey=", 8)) {
   if (s->have_seed) return -1;
   for (unsigned k = 0; k < UB_SFTP_SEED_LEN; k++) {
    int h = ub_sftp_hex(line[8 + 2 * k]), l = ub_sftp_hex(line[9 + 2 * k]);
    if (h < 0 || l < 0) return -1;
    s->seed[k] = (uint8_t)(h << 4 | l);
   }
   s->have_seed = 1;
  } else return -1;
  i += len + 1;
 }
 return 0;
}
/* The document of s (the lines it has, password first): its length, at most UB_SFTP_DOC_MAX. */
static inline size_t ub_sftp_doc_compose(const struct ub_sftp_secrets *s, uint8_t out[UB_SFTP_DOC_MAX]) {
 static const char hx[] = "0123456789abcdef";
 size_t n = 0;
 if (s->have_pass) { memcpy(out, "password=", 9); memcpy(out + 9, s->pass, UB_SFTP_PASS_LEN); out[17] = '\n'; n = 18; }
 if (s->have_seed) {
  memcpy(out + n, "hostkey=", 8); n += 8;
  for (unsigned k = 0; k < UB_SFTP_SEED_LEN; k++) { out[n++] = (uint8_t)hx[s->seed[k] >> 4]; out[n++] = (uint8_t)hx[s->seed[k] & 15]; }
  out[n++] = '\n';
 }
 return n;
}
/* The merge on the fresh read of the stick: the seed is the stick's when its document is
 * valid and holds one (a valid seed on the stick is never replaced), else ours; the password is ours
 * when a New password is staged, else the stick's when valid, else ours. *out is what to write. */
static inline void ub_sftp_doc_merge(const struct ub_sftp_secrets *stick, int stick_valid, const struct ub_sftp_secrets *ours,
                                     int pass_staged, struct ub_sftp_secrets *out) {
 *out = *ours;
 if (stick_valid && stick->have_seed) { memcpy(out->seed, stick->seed, UB_SFTP_SEED_LEN); out->have_seed = 1; }
 if (!pass_staged && stick_valid && stick->have_pass) { memcpy(out->pass, stick->pass, sizeof out->pass); out->have_pass = 1; }
}
#endif
