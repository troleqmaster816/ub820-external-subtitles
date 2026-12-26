/* features/sftp/sftp_doc.h: the SFTP document's one grammar (reader and writer, round trip over edge bytes) and the
 * merge on the fresh read (a valid seed on the stick is never replaced; New password changes only the
 * password). Cases: roundtrip, refuse, merge. */
#define UB_CASE_TEST "sftp_doc_test"
#include <stdio.h>
#include <string.h>
#include "features/sftp/sftp_doc.h"

static int failures;
#define CHECK(c) do { if (!(c)) { failures++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#include "tests/ub_test_case.h"

static struct ub_sftp_secrets mk(const char *pass, int seed_byte) {
 struct ub_sftp_secrets s; memset(&s, 0, sizeof s);
 if (pass) { memcpy(s.pass, pass, 8); s.pass[8] = 0; s.have_pass = 1; }
 if (seed_byte >= 0) { memset(s.seed, seed_byte, sizeof s.seed); s.have_seed = 1; }
 return s;
}
static int parse_str(const char *t, struct ub_sftp_secrets *s) { return ub_sftp_doc_parse((const uint8_t *)t, strlen(t), s); }
static void test_roundtrip(void) {
 struct ub_sftp_secrets a = mk("K7M3P9Q2", 0xa5), b; uint8_t out[UB_SFTP_DOC_MAX]; size_t n = ub_sftp_doc_compose(&a, out);
 CHECK(n == 18 + 8 + 64 + 1);
 CHECK(!ub_sftp_doc_parse(out, n, &b) && b.have_pass && b.have_seed && !strcmp(b.pass, a.pass) && !memcmp(b.seed, a.seed, 32));
 CHECK(!memcmp(out, "password=K7M3P9Q2\nhostkey=a5a5", 30));
 {
  struct ub_sftp_secrets only = mk(0, 0x01); n = ub_sftp_doc_compose(&only, out);
  CHECK(!ub_sftp_doc_parse(out, n, &b) && !b.have_pass && b.have_seed && b.seed[31] == 1);
 }
 CHECK(!parse_str("", &b) && !b.have_pass && !b.have_seed);                              /* an empty document */
 CHECK(!parse_str("hostkey=00000000000000000000000000000000000000000000000000000000000000ff\npassword=ABCDEFGH\n", &b) && b.have_pass && b.seed[31] == 0xff);
}
static void test_refuse(void) {
 struct ub_sftp_secrets b;
 CHECK(parse_str("password=K7M3P9Q2", &b) < 0);                                          /* no final LF */
 CHECK(parse_str("password=K7M3P9Q2\r\n", &b) < 0);                                      /* CR */
 CHECK(ub_sftp_doc_parse((const uint8_t *)"password=K7M3\0P9Q\n", 18, &b) < 0);          /* NUL */
 CHECK(parse_str("password=K7M3P9Q0\n", &b) < 0);                                        /* '0' is not in the alphabet */
 CHECK(parse_str("password=K7M3P9Q22\n", &b) < 0);                                       /* 9 characters */
 CHECK(parse_str("password=k7m3p9q2\n", &b) < 0);                                        /* lower case */
 CHECK(parse_str("password=K7M3P9Q2\npassword=K7M3P9Q2\n", &b) < 0);                     /* twice */
 CHECK(parse_str("hostkey=00\n", &b) < 0);
 CHECK(parse_str("hostkey=0000000000000000000000000000000000000000000000000000000000000G00\n", &b) < 0);
 CHECK(parse_str("other=1\n", &b) < 0 && parse_str("\n", &b) < 0);
 {
  char big[200]; memset(big, 'A', sizeof big); big[199] = '\n';
  CHECK(ub_sftp_doc_parse((const uint8_t *)big, sizeof big, &b) < 0);                   /* over UB_SFTP_DOC_MAX */
 }
}
static void test_merge(void) {
 struct ub_sftp_secrets stick = mk("STICKPAS", 0x11), ours = mk("OURSPASS", 0x22), out;
 ub_sftp_doc_merge(&stick, 1, &ours, 0, &out);                                            /* a valid stick: its seed and password */
 CHECK(out.seed[0] == 0x11 && !strcmp(out.pass, "STICKPAS"));
 ub_sftp_doc_merge(&stick, 1, &ours, 1, &out);                                            /* New password staged: ours, the stick's seed */
 CHECK(out.seed[0] == 0x11 && !strcmp(out.pass, "OURSPASS"));
 ub_sftp_doc_merge(&stick, 0, &ours, 0, &out);                                            /* an unparsable stick document: ours */
 CHECK(out.seed[0] == 0x22 && !strcmp(out.pass, "OURSPASS"));
 {
  struct ub_sftp_secrets half = mk(0, 0x33);                                              /* a stick seed, no password */
  ub_sftp_doc_merge(&half, 1, &ours, 0, &out);
  CHECK(out.seed[0] == 0x33 && !strcmp(out.pass, "OURSPASS") && out.have_pass && out.have_seed);
 }
}
int main(void) {
 UB_CASE(0, test_roundtrip);
 UB_CASE(0, test_refuse);
 UB_CASE(0, test_merge);
 if (ub_case_finish()) failures++;
 printf("sftp_doc_test %s (%d failures): roundtrip, refuse, merge (S2)\n", failures ? "FAILED" : "passed", failures);
 return failures != 0;
}
