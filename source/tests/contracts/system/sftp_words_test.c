/* The SFTP facts on the SYSTEM topic (system_wire.h: sftp_ip, sftp_port, sftp_flags in the facts' former reserved
 * bytes; record sizes unchanged) and the words both menus show from them (platform/ui/helper_choices.h): the
 * codec's round trip and refusals, the address with and without its port, "No network", the password from the
 * New password action's note, the one problem line in its stated order. Cases: codec, words. */
#define UB_CASE_TEST "sftp_words_test"
#include <stdio.h>
#include <string.h>
#include "platform/ui/helper_choices.h"

static int failures;
#define CHECK(c) do { if (!(c)) { failures++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#include "tests/ub_test_case.h"

static uint8_t body[UB_SYS_TOPIC_MAX];
static uint32_t render(struct ub_sys_snapshot *s, const char *pass) {
 s->hdr.epoch = 7;
 s->opt[0].id = UB_SYS_O_SFTP; s->opt[0].avail = 1; s->opt[0].value = 1; s->opt[0].requested = 1; s->opt[0].saved = UB_SYS_SAVED_NONE;
 s->act[0].id = UB_SYS_A_SFTP_NEW_PASS; s->act[0].saved = UB_SYS_SAVED_NONE;
 s->act_note[0].len = (uint8_t)strlen(pass); memcpy(s->act_note[0].text, pass, s->act_note[0].len);
 s->facts.disc_region = 0; s->facts.player_region = 0; s->facts.cpu_effective = 0xff;
 return ub_sys_topic_put(body, sizeof body, s, 1, 1);
}
static void test_codec(void) {
 static struct ub_sys_snapshot s, d;
 uint32_t n;
 memset(&s, 0, sizeof s);
 s.facts.sftp_ip[0] = 192; s.facts.sftp_ip[1] = 168; s.facts.sftp_ip[2] = 1; s.facts.sftp_ip[3] = 42;
 s.facts.sftp_port = 2223; s.facts.sftp_flags = UB_SYS_SFTP_F_PORT_ALT | UB_SYS_SFTP_F_READ_ONLY;
 n = render(&s, "K7M3P9Q2");
 CHECK(n && !ub_sys_topic_get(body, n, &d));
 CHECK(d.facts.sftp_ip[0] == 192 && d.facts.sftp_ip[3] == 42 && d.facts.sftp_port == 2223 && d.facts.sftp_flags == (UB_SYS_SFTP_F_PORT_ALT | UB_SYS_SFTP_F_READ_ONLY));
 CHECK(sizeof(struct ub_sys_facts) == UB_SYS_FACTS_BYTES && UB_SYS_FACTS_BYTES == 16u && UB_SYS_OPTION_REC == 32u && UB_SYS_ACTION_REC == 24u);
 {
  /* the facts sit after the header and the records: +12 port, +14 flags, +15 reserved */
  uint32_t f = UB_SYS_TOPIC_HDR + UB_SYS_OPTION_REC + UB_SYS_ACTION_REC;
  CHECK(body[f + 8] == 192 && body[f + 12] == (2223 & 0xff) && body[f + 13] == (2223 >> 8));
  body[f + 14] |= 0x80u; CHECK(ub_sys_topic_get(body, n, &d) < 0);                 /* a flag outside the mask */
  body[f + 14] &= 0x7fu; body[f + 15] = 1; CHECK(ub_sys_topic_get(body, n, &d) < 0);   /* the reserved byte */
  body[f + 15] = 0; CHECK(!ub_sys_topic_get(body, n, &d));
 }
}
static void test_words(void) {
 static struct helper_model m; static struct ub_sys_snapshot s;
 char a[48], p[UB_SYS_NOTE_MAX + 1], pr[96];
 uint32_t n;
 helper_model_init(&m); helper_model_link(&m, 1);
 memset(&s, 0, sizeof s);
 s.facts.sftp_ip[0] = 192; s.facts.sftp_ip[1] = 168; s.facts.sftp_ip[2] = 1; s.facts.sftp_ip[3] = 42; s.facts.sftp_port = 22;
 n = render(&s, "K7M3P9Q2"); CHECK(!helper_model_system(&m, body, n));
 CHECK(!strcmp(hm_sftp_address(&m, a, sizeof a), "sftp://192.168.1.42"));            /* port 22 not shown */
 CHECK(!strcmp(hm_sftp_password(&m, p, sizeof p), "K7M3P9Q2"));
 CHECK(!strcmp(hm_sftp_problem(&m, pr, sizeof pr), ""));
 CHECK(!strcmp(HM_SFTP_LOGIN, "ub820"));
 s.facts.sftp_port = 2223; s.facts.sftp_flags = UB_SYS_SFTP_F_PORT_ALT | UB_SYS_SFTP_F_READ_ONLY | UB_SYS_SFTP_F_PASS_RAM;
 n = render(&s, "K7M3P9Q2"); CHECK(!helper_model_system(&m, body, n));
 CHECK(!strcmp(hm_sftp_address(&m, a, sizeof a), "sftp://192.168.1.42:2223"));
 CHECK(!strcmp(hm_sftp_problem(&m, pr, sizeof pr), "Port 22 was busy, so SFTP uses port 2223"));   /* the first flag in order */
 s.facts.sftp_flags = UB_SYS_SFTP_F_READ_ONLY | UB_SYS_SFTP_F_PASS_RAM;
 n = render(&s, "K7M3P9Q2"); CHECK(!helper_model_system(&m, body, n));
 CHECK(!strcmp(hm_sftp_problem(&m, pr, sizeof pr), "Read-only for now: uploads and changes are off"));
 memset(s.facts.sftp_ip, 0, 4); s.facts.sftp_flags = UB_SYS_SFTP_F_NO_NETWORK | UB_SYS_SFTP_F_READ_ONLY;
 n = render(&s, ""); CHECK(!helper_model_system(&m, body, n));
 CHECK(!strcmp(hm_sftp_address(&m, a, sizeof a), "No network"));
 CHECK(!strcmp(hm_sftp_password(&m, p, sizeof p), "Made when SFTP is on"));           /* before the first switch-on */
 CHECK(!strcmp(hm_sftp_problem(&m, pr, sizeof pr), "No network: connect the player to your home network"));
 s.facts.sftp_flags = UB_SYS_SFTP_F_FAILED | UB_SYS_SFTP_F_NO_NETWORK;
 n = render(&s, ""); CHECK(!helper_model_system(&m, body, n));
 CHECK(!strcmp(hm_sftp_problem(&m, pr, sizeof pr), "SFTP could not start: the Helper log says why"));
}
int main(void) {
 UB_CASE(0, test_codec);
 UB_CASE(0, test_words);
 if (ub_case_finish()) failures++;
 printf("sftp_words_test %s (%d failures): codec (facts, sizes pinned), words (address, password, problem order)\n", failures ? "FAILED" : "passed", failures);
 return failures != 0;
}
