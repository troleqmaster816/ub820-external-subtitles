/* The protected audio file codec (platform/bus/aud_protect.h) and engage's mirror (platform/supervisor/prot_mirror.h), host only, one
 * case per transition of the protection state: codec round trip and refusals; admission (role, boot,
 * the peer's own incarnation); a new incarnation clears; GONE of the bound incarnation clears, another's does not;
 * INCOMPLETE from the newest record's unacked mask; entries of another attachment left out; OVERFLOW.
 * Cases: codec, admit, incarnation, gone, incomplete, media, overflow. */
#define UB_CASE_TEST "prot_mirror_test"
#include <stdio.h>
#include <string.h>
#include "platform/supervisor/prot_mirror.h"

static int failures;
#define CHECK(c) do { if (!(c)) { failures++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#include "tests/ub_test_case.h"

#define BOOT 0x1122334455667788ull
static struct ub_prot_mirror M;
static uint8_t body[UB_AUD_PROT_MAX], topic[UB_BUS_BODY_MAX];
static uint16_t rec(uint32_t pid, uint64_t birth, uint8_t slot, uint8_t held, const char *path, uint32_t gen, uint16_t unacked) {
 struct ub_aud_prot r; memset(&r, 0, sizeof r);
 r.boot = BOOT; r.pid = pid; r.birth = birth; r.slot = slot; r.held = held; r.media_gen = gen; r.unacked = unacked;
 if (held) { r.path_len = (uint16_t)strlen(path); memcpy(r.path, path, r.path_len); }
 return ub_aud_prot_put(body, &r);
}
static int admit(uint32_t pid, uint64_t birth, uint8_t slot, uint8_t held, const char *path, uint32_t gen, uint16_t unacked) {
 uint16_t n = rec(pid, birth, slot, held, path, gen, unacked);
 return n ? ub_prot_admit(&M, BOOT, 1, pid, birth, body, n) : -2;
}
/* the rendered topic: its flags and the paths joined by '|' */
static int render(uint32_t gen, char *out, size_t cap) {
 uint16_t n = ub_prot_render(&M, gen, topic, sizeof topic); uint32_t g; uint8_t count, flags; uint32_t at = UB_PROT_TOPIC_HDR;
 out[0] = 0;
 if (ub_prot_topic_get(topic, n, &g, &count, &flags) || g != gen) return -1;
 for (unsigned i = 0; i < count; i++) { uint16_t l = ub_bus_get16(topic + at); strncat(out, (const char *)topic + at + 2, l < cap - strlen(out) - 2 ? l : 0); strcat(out, "|"); at += 2u + l; }
 return flags;
}
static void test_codec(void) {
 struct ub_aud_prot r; uint16_t n = rec(7, 70, 3, 1, "Music/a.flac", 5, 0x0011);
 CHECK(n == UB_AUD_PROT_HDR + 12 && !ub_aud_prot_get(body, n, &r) && r.slot == 3 && r.held == 1 && r.unacked == 0x0011 && r.path_len == 12 && !memcmp(r.path, "Music/a.flac", 12));
 CHECK(ub_aud_prot_get(body, (uint16_t)(n - 1), &r) == -1);                    /* length */
 body[30] = 1; CHECK(ub_aud_prot_get(body, n, &r) == -1); body[30] = 0;         /* reserved */
 CHECK(rec(7, 70, 3, 1, "x", 5, 1u << 3) == 0);                                  /* its own unacked bit */
 CHECK(rec(7, 70, 16, 0, "", 5, 0) == 0 && rec(7, 70, 2, 1, "", 5, 0) == 0);     /* slot, an empty held path */
 n = rec(7, 70, 2, 0, "", 5, 0); body[27] = 1; CHECK(ub_aud_prot_get(body, n, &r) == -1);   /* held without a path */
}
static void test_admit(void) {
 char s[256];
 ub_prot_clear(&M);
 uint16_t n = rec(7, 70, 1, 1, "a.wav", 5, 0);
 CHECK(ub_prot_admit(&M, BOOT, 0, 7, 70, body, n) == -1);                        /* not role BDV */
 CHECK(ub_prot_admit(&M, BOOT + 1, 1, 7, 70, body, n) == -1);                    /* another engage's boot */
 CHECK(ub_prot_admit(&M, BOOT, 1, 8, 70, body, n) == -1 && ub_prot_admit(&M, BOOT, 1, 7, 71, body, n) == -1);   /* not its own */
 CHECK(render(5, s, sizeof s) == 0 && !s[0]);
 CHECK(admit(7, 70, 1, 1, "a.wav", 5, 0) == 0 && render(5, s, sizeof s) == 0 && !strcmp(s, "a.wav|"));
 CHECK(admit(7, 70, 1, 0, "", 5, 0) == 0 && render(5, s, sizeof s) == 0 && !s[0]);   /* freed */
}
static void test_incarnation(void) {
 char s[256];
 ub_prot_clear(&M);
 CHECK(admit(7, 70, 1, 1, "a.wav", 5, 0) == 0 && admit(9, 90, 2, 1, "b.wav", 5, 0) == 0);
 CHECK(render(5, s, sizeof s) == 0 && !strcmp(s, "b.wav|"));                     /* the old bdv's slot is gone */
}
static void test_gone(void) {
 char s[256];
 ub_prot_clear(&M);
 CHECK(admit(7, 70, 1, 1, "a.wav", 5, 0) == 0);
 CHECK(!ub_prot_gone(&M, 7, 71) && !ub_prot_gone(&M, 8, 70) && render(5, s, sizeof s) == 0 && !strcmp(s, "a.wav|"));
 CHECK(ub_prot_gone(&M, 7, 70) && render(5, s, sizeof s) == 0 && !s[0]);
}
static void test_incomplete(void) {
 char s[256];
 ub_prot_clear(&M);
 CHECK(admit(7, 70, 0, 1, "a.wav", 5, 0x0006) == 0 && render(5, s, sizeof s) == UB_PROT_F_INCOMPLETE && !s[0]);
 CHECK(admit(7, 70, 1, 1, "b.wav", 5, 0x0004) == 0 && render(5, s, sizeof s) == UB_PROT_F_INCOMPLETE);
 CHECK(admit(7, 70, 2, 0, "", 5, 0) == 0 && render(5, s, sizeof s) == 0 && !strcmp(s, "a.wav|b.wav|"));
}
static void test_media(void) {
 char s[256];
 ub_prot_clear(&M);
 CHECK(admit(7, 70, 0, 1, "a.wav", 5, 0) == 0 && admit(7, 70, 1, 1, "b.wav", 6, 0) == 0);
 CHECK(render(6, s, sizeof s) == 0 && !strcmp(s, "b.wav|") && render(0, s, sizeof s) == 0 && !s[0]);
}
static void test_overflow(void) {
 char s[256], p[961];
 ub_prot_clear(&M);
 memset(p, 'x', 960); p[960] = 0;
 for (uint8_t i = 0; i < 5; i++) CHECK(admit(7, 70, i, 1, p, 5, 0) == 0);       /* 5 x 962 B > 4072 */
 CHECK(render(5, s, sizeof s) == UB_PROT_F_OVERFLOW && !s[0]);
 CHECK(admit(7, 70, 4, 0, "", 5, 0) == 0 && render(5, s, sizeof s) == 0);         /* fits again */
}
int main(void) {
 UB_CASE(0, test_codec);
 UB_CASE(0, test_admit);
 UB_CASE(0, test_incarnation);
 UB_CASE(0, test_gone);
 UB_CASE(0, test_incomplete);
 UB_CASE(0, test_media);
 UB_CASE(0, test_overflow);
 if (ub_case_finish()) failures++;
 printf("prot_mirror_test %s (%d failures): codec, admit, incarnation, gone, incomplete, media, overflow\n", failures ? "FAILED" : "passed", failures);
 return failures != 0;
}
