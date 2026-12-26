/* features/sftp/module.c (engage's [sftp]) against the engage fakes: the secrets and the SFTP document domain,
 * the facts, the port choice, the New password action. The Dropbear process itself is not started here (the
 * -U instance is exercised separately).
 * Cases: secrets (made once per run, Off/On keeps them), view (the stick's document adopted, a later different one
 * kept out), compose (merge on the fresh read, unchanged -> 1, unparsable -> 2), settle (PASS_RAM, the New
 * password run's end), facts (READ_ONLY from the gates, NO_NETWORK), port (22 busy -> 2223; another port: none),
 * newpass (only the password changes, staged, note), check (busy while starting), boot_slow_view (no pair before the
 * store states the stick's document, however slow), off_while_preparing, stop_sessions (never SIGKILL). */
#define UB_CASE_TEST "sftp_module_test"
#define _GNU_SOURCE
#define UB_SFTP_DIR "/tmp/ub820-run/sftpm"
#define UB_SFTP_TOOL "/tmp/ub820-run/sftpm/tool"   /* a copy of sleep stands for ub-sftp-ufs */
#define SFTP_SESSION_END_MS 400ull
#include <signal.h>
#include <sys/wait.h>
#include <poll.h>
#include <sys/syscall.h>
#include "platform/supervisor/ub.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include "tests/platform/supervisor/engage_fakes.h"
static int failures;
#define CHECK(c) do { if (!(c)) { failures++; printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#include "tests/ub_test_case.h"
uint32_t ub_storage_set_running(void);
static uint32_t fake_set = 1;
uint32_t ub_storage_set_running(void) { return fake_set; }
int ub_module_enabled(const char *id) { (void)id; return 0; }
#include "features/sftp/module.c"
struct ub_module *const ub_modules[] = {&ub_module_sftp, 0};

static void reset(void) {
 fx_reset();
 memset(&S, 0, sizeof S); S.port = PORT_DEFAULT; port_probe = port_free;
 fx.status.media_state = UB_STORE_M_NONE;
 domain_init();
}
static void viewed(uint32_t gen, const char *doc) {
 struct ub_store_event ev; memset(&ev, 0, sizeof ev);
 ev.kind = UB_STORE_EV_DOMAIN_VIEWED; ev.domain = UB_STORE_D_SFTP; ev.verified = 1;
 ev.source = doc ? UB_STORE_SRC_TARGET : UB_STORE_SRC_ABSENT;
 ev.u.view.media_gen = gen; ev.u.view.bytes = (const uint8_t *)doc; ev.u.view.n = doc ? (uint32_t)strlen(doc) : 0;
 fx_domain_event(UB_STORE_D_SFTP, &ev);
}
static void settled(uint32_t mark, uint8_t saved, uint8_t reason) {
 struct ub_store_event ev; memset(&ev, 0, sizeof ev);
 ev.kind = UB_STORE_EV_DOMAIN_SETTLED; ev.domain = UB_STORE_D_SFTP; ev.u.settled.mark = mark; ev.u.settled.saved = saved;
 ev.u.settled.reason = reason; ev.u.settled.media_gen = saved == UB_STORE_SAVED ? 3 : 0;
 fx_domain_event(UB_STORE_D_SFTP, &ev);
}
static const char DOC[] = "password=STCKPASS\nhostkey=1111111111111111111111111111111111111111111111111111111111111111\n";

static void test_secrets(void) {
 char pass[9]; uint8_t seed[32];
 reset();
 CHECK(secrets_ready() == 1);                                    /* no stick: made at once */
 CHECK(S.sec.have_pass && S.sec.have_seed && ub_sftp_pass_ok(S.sec.pass, 8));
 CHECK(fx.changed_dom[UB_STORE_D_SFTP] == 1);                    /* staged for the stick */
 CHECK(!strcmp(fx.act_note[UB_SYS_A_SFTP_NEW_PASS], S.sec.pass)); /* the menus' password */
 memcpy(pass, S.sec.pass, 9); memcpy(seed, S.sec.seed, 32);
 S.state = S_OFF;                                                 /* Off, then On again in this run */
 CHECK(secrets_ready() == 1 && !strcmp(S.sec.pass, pass) && !memcmp(S.sec.seed, seed, 32));
 CHECK(fx.changed_dom[UB_STORE_D_SFTP] == 1);                    /* nothing made again, nothing staged again */
 /* a readable stick whose document was not shown yet: waited for */
 reset(); fx.status.media_state = UB_STORE_M_VERIFIED; fx.status.media_gen = 3;
 CHECK(secrets_ready() == 0 && !S.sec.have_pass);
 viewed(3, DOC);
 CHECK(secrets_ready() == 1 && !strcmp(S.sec.pass, "STCKPASS") && S.sec.seed[0] == 0x11);
 CHECK(fx.changed_dom[UB_STORE_D_SFTP] == 0);                    /* the stick's pair: nothing to write */
}
/* SFTP on at start while the store's attachment read of sub/ub820_sftp.cfg is slow (the boot listing holds the stick
 * for seconds): nothing is made, however long it takes, until the store has stated the document; New password waits
 * too. Then the stick's pair is the one used, and nothing is staged over it. */
static void test_boot_slow_view(void) {
 uint32_t retry = 0;
 fx_reset(); memset(&S, 0, sizeof S); S.port = PORT_DEFAULT; port_probe = port_free;   /* engage's start: */
 fx.status.media_state = UB_STORE_M_VERIFIED; fx.status.media_gen = 3;                /* the stick verified, */
 S.active = 1; start(&ub_module_sftp);                                                 /* On remembered */
 CHECK(S.domain_ok);
 for (int i = 0; i < 3; i++) { lifecycle(); CHECK(S.state == S_PREPARE && !S.pid); }
 CHECK(!S.sec.have_pass && !S.sec.have_seed && !fx.changed_dom[UB_STORE_D_SFTP]);
 CHECK(action(&ub_module_sftp, UB_SYS_A_SFTP_NEW_PASS, 0, &retry) == -1 && retry);   /* no pair before the document */
 viewed(3, DOC);
 CHECK(secrets_ready() == 1 && !strcmp(S.sec.pass, "STCKPASS") && S.sec.seed[0] == 0x11);
 CHECK(!fx.changed_dom[UB_STORE_D_SFTP]);
 S.state = S_OFF;                                                /* (the launch itself is not run here) */
 CHECK(action(&ub_module_sftp, UB_SYS_A_SFTP_NEW_PASS, 0, &retry) == 0);   /* the document stated: New password goes */
 /* the stick stated absent, or a document outside the grammar: made then (no pair exists to keep) */
 reset(); fx.status.media_state = UB_STORE_M_VERIFIED; fx.status.media_gen = 3;
 CHECK(secrets_ready() == 0); viewed(3, 0); CHECK(secrets_ready() == 1 && fx.changed_dom[UB_STORE_D_SFTP] == 1);
 reset(); fx.status.media_state = UB_STORE_M_VERIFIED; fx.status.media_gen = 3;
 CHECK(secrets_ready() == 0); viewed(3, "garbage\n"); CHECK(secrets_ready() == 1 && S.sec.have_pass && S.sec.have_seed);
 /* no store, or a stick the store states unreadable: nothing can be read, made at once */
 reset(); S.domain_ok = 0; fx.status.media_state = UB_STORE_M_VERIFIED; fx.status.media_gen = 3; CHECK(secrets_ready() == 1);
 reset(); fx.status.media_state = UB_STORE_M_UNREADABLE; CHECK(secrets_ready() == 1);
}
/* Off while a start still waits for the stick's document: nothing was launched; it is off at once. */
static void test_off_while_preparing(void) {
 uint32_t retry = 0;
 reset(); fx.status.media_state = UB_STORE_M_VERIFIED; fx.status.media_gen = 3;
 set(&options[0], 1, 7); lifecycle();
 CHECK(S.state == S_PREPARE && !S.pid);
 CHECK(check(&options[0], 0, &retry) == 0);
 set(&options[0], 0, 8); lifecycle();
 CHECK(S.state == S_OFF && !S.cur_chg && !S.sec.have_pass);
}
static void test_view(void) {
 reset();
 viewed(2, DOC);
 CHECK(S.viewed_gen == 2 && !strcmp(S.sec.pass, "STCKPASS"));
 viewed(4, "password=QTHERPAS\nhostkey=2222222222222222222222222222222222222222222222222222222222222222\n");
 CHECK(!strcmp(S.sec.pass, "STCKPASS") && S.sec.seed[0] == 0x11);   /* one pair per engage run */
 reset();
 viewed(2, "garbage\n");                                          /* unparsable: nothing adopted */
 CHECK(!S.sec.have_pass && !S.sec.have_seed && S.viewed_gen == 2);
}
static int compose_with(const char *base, int source, uint8_t *out, uint32_t *used) {
 uint32_t mark = dom_freeze(0);
 return dom_compose(0, mark, (const uint8_t *)base, base ? (uint32_t)strlen(base) : 0, source, out, 4096, used);
}
static void test_compose(void) {
 uint8_t out[4096]; uint32_t n; struct ub_sftp_secrets got;
 reset(); fx.status.media_state = UB_STORE_M_NONE; CHECK(secrets_ready() == 1);
 CHECK(compose_with(0, UB_STORE_SRC_ABSENT, out, &n) == 0 && !ub_sftp_doc_parse(out, n, &got) && !strcmp(got.pass, S.sec.pass));
 CHECK(compose_with(DOC, UB_STORE_SRC_TARGET, out, &n) == 1);   /* the stick holds a valid pair: it stays, nothing written */
 CHECK(!ub_sftp_doc_parse(out, n, &got) && got.seed[0] == 0x11 && !strcmp(got.pass, "STCKPASS"));
 CHECK(compose_with("garbage\n", UB_STORE_SRC_TARGET, out, &n) == 2);   /* kept aside as .bad first */
 CHECK(!ub_sftp_doc_parse(out, n, &got) && !strcmp(got.pass, S.sec.pass));
 S.pass_staged = 1;                                                /* New password: ours wins, the stick's seed stays */
 CHECK(compose_with(DOC, UB_STORE_SRC_TARGET, out, &n) == 0 && !ub_sftp_doc_parse(out, n, &got) && !strcmp(got.pass, S.sec.pass) && got.seed[0] == 0x11);
}
static void test_settle(void) {
 uint32_t mark;
 reset(); CHECK(secrets_ready() == 1);
 mark = dom_freeze(0); settled(mark, UB_STORE_NOT_SAVED, UB_STORE_W_GATE);
 CHECK(S.pass_ram && (fx.sftp_flags & UB_SYS_SFTP_F_PASS_RAM));
 S.pass_act = 9; S.pass_staged = 1; mark = dom_freeze(0); settled(mark, UB_STORE_SAVED, 0);
 CHECK(!S.pass_ram && !(fx.sftp_flags & UB_SYS_SFTP_F_PASS_RAM));
 CHECK(fx.act[UB_SYS_A_SFTP_NEW_PASS].act == 9 && fx.act[UB_SYS_A_SFTP_NEW_PASS].saved == UB_STORE_SAVED && !S.pass_act);
}
static void test_facts(void) {
 reset();
 fake_set = 1;
 fx.write_enabled = 1; fx.status.media_state = UB_STORE_M_VERIFIED; facts();
 CHECK(fx.sftp_port == 22);
 CHECK(UB_SFTP_WRITE_SET_COUNT == 1);
 CHECK(!(fx.sftp_flags & UB_SYS_SFTP_F_READ_ONLY));
 /* Keep the store gate open to check SFTP's own qualification independently. */
 fake_set = 0; facts(); CHECK(fx.sftp_flags & UB_SYS_SFTP_F_READ_ONLY);
 fake_set = 2; facts(); CHECK(fx.sftp_flags & UB_SYS_SFTP_F_READ_ONLY);
 fake_set = 1;
 fx.write_enabled = 0; facts(); CHECK(fx.sftp_flags & UB_SYS_SFTP_F_READ_ONLY);
 fx.write_enabled = 1;
 for (unsigned m = UB_STORE_M_NONE; m < UB_STORE_M_VERIFIED; m++) {
  fx.status.media_state = m; facts(); CHECK(fx.sftp_flags & UB_SYS_SFTP_F_READ_ONLY);
 }
 fx.status.media_state = UB_STORE_M_VERIFIED; facts(); CHECK(!(fx.sftp_flags & UB_SYS_SFTP_F_READ_ONLY));
 if (fx.sftp_flags & UB_SYS_SFTP_F_NO_NETWORK) CHECK(!fx.sftp_ip[0] && !fx.sftp_ip[3]);   /* the host's routing decides which */
 S.failed = 1; facts(); CHECK(fx.sftp_flags & UB_SYS_SFTP_F_FAILED);
}
static int busy22(int port) { return port != 22; }
static int none(int port) { (void)port; return 0; }
static int all(int port) { (void)port; return 1; }
static int busy2300(int port) { return port != 2300; }
static void test_port(void) {
 uint8_t alt;
 port_probe = all; CHECK(choose_port(22, &alt) == 22 && !alt);
 port_probe = busy22; CHECK(choose_port(22, &alt) == 2223 && alt);
 port_probe = none; CHECK(choose_port(22, &alt) == -1);
 port_probe = busy2300; CHECK(choose_port(2300, &alt) == -1 && !alt);   /* another port never hops (2223 free) */
 port_probe = port_free;
}
static void test_newpass(void) {
 char before[9]; uint8_t seed[32]; uint32_t retry = 0;
 reset(); CHECK(secrets_ready() == 1);
 memcpy(before, S.sec.pass, 9); memcpy(seed, S.sec.seed, 32);
 CHECK(action(&ub_module_sftp, UB_SYS_A_SFTP_NEW_PASS, 0, &retry) == 0);
 CHECK(action(&ub_module_sftp, UB_SYS_A_SFTP_NEW_PASS, 5, 0) == 0);
 CHECK(strcmp(S.sec.pass, before) && !memcmp(S.sec.seed, seed, 32));   /* only the password changes */
 CHECK(S.pass_staged && S.pass_act == 5 && !strcmp(fx.act_note[UB_SYS_A_SFTP_NEW_PASS], S.sec.pass));
 CHECK(action(&ub_module_sftp, UB_SYS_A_SFTP_NEW_PASS, 0, &retry) == -1 && retry);   /* one save at a time */
 /* SFTP off, the stick's document not stated yet: New password waits (else a seed of its own would be made) */
 reset(); fx.status.media_state = UB_STORE_M_VERIFIED; fx.status.media_gen = 3; retry = 0;
 CHECK(S.state == S_OFF && action(&ub_module_sftp, UB_SYS_A_SFTP_NEW_PASS, 0, &retry) == -1 && retry);
 viewed(3, DOC);
 CHECK(action(&ub_module_sftp, UB_SYS_A_SFTP_NEW_PASS, 0, &retry) == 0);
 CHECK(action(&ub_module_sftp, UB_SYS_A_SFTP_NEW_PASS, 6, 0) == 0 && S.sec.seed[0] == 0x11);   /* the stick's key kept */
}
static void test_check(void) {
 uint32_t retry = 0;
 reset();
 CHECK(check(&options[0], 1, &retry) == 0);
 set(&options[0], 1, 7);
 CHECK(S.want_new && S.want == 1 && S.want_chg == 7);
 S.want_new = 0; S.state = S_LAUNCH;
 CHECK(check(&options[0], 0, &retry) == -1 && retry == 250);
 S.state = S_PREPARE; CHECK(check(&options[0], 0, &retry) == 0);   /* a start waiting for the document can be undone */
}
/* Off with sessions open: a session server (UB_SFTP_TOOL) is asked to end with SIGTERM and is never SIGKILLed,
 * also when it does not end (one inside a libufs call: libufs 0x28345950 is not safe to kill); the master's other
 * children (Dropbear's own) end; the master ends. */
static int alive(pid_t p) {
 char path[40], st[256]; int fd; ssize_t n; char *rp;
 snprintf(path, sizeof path, "/proc/%d/stat", (int)p);
 if ((fd = open(path, O_RDONLY)) < 0) return 0;
 n = read(fd, st, sizeof st - 1); close(fd);
 if (n <= 0) return 0;
 st[n] = 0; rp = strrchr(st, ')');
 return rp && rp[1] && rp[2] != 'Z';
}
/* 1 when p ends within ms: its pidfd turns readable at its exit. A SIGTERM takes effect when its target next runs, so
 * the state right after the sender's kill (or exit) says nothing yet. */
static int ended_within(pid_t p, int ms) {
 int fd = (int)syscall(SYS_pidfd_open, p, 0), r; struct pollfd pf;
 if (fd < 0) return errno == ESRCH;
 pf.fd = fd; pf.events = POLLIN; pf.revents = 0;
 do r = poll(&pf, 1, ms); while (r < 0 && errno == EINTR);
 close(fd);
 return r == 1;
}
static void test_stop_sessions(void) {
 int fds[2], ex[2]; pid_t master, got[3] = {0, 0, 0}; char c;
 reset();
 if (system("cp /bin/sleep " UB_SFTP_TOOL)) {}
 if (pipe(fds) || pipe2(ex, O_CLOEXEC)) return;
 master = fork();
 if (!master) {
  pid_t k[3]; close(fds[0]); close(ex[0]);
  for (int i = 0; i < 3; i++) {
   k[i] = fork();
   if (!k[i]) {
    if (i == 1) signal(SIGTERM, SIG_IGN);           /* the session that does not end (inside libufs) */
    if (i < 2) execl(UB_SFTP_TOOL, "tool", "30", (char *)0);
    execl("/bin/sleep", "sleep", "30", (char *)0);   /* one of Dropbear's own children */
    _exit(127);
   }
  }
  close(ex[1]);                                      /* each child's copy closes at its exec */
  if (write(fds[1], k, sizeof k) != (ssize_t)sizeof k) _exit(1);
  for (;;) pause();
 }
 close(fds[1]); close(ex[1]);
 CHECK(read(fds[0], got, sizeof got) == (ssize_t)sizeof got); close(fds[0]);
 while (read(ex[0], &c, 1) < 0 && errno == EINTR) {}  /* EOF: every child has exec'd */
 close(ex[0]);
 S.pid = master; S.state = S_RUNNING;
 begin_stop();
 CHECK(S.state == S_STOPPING && S.sweeper > 0);
 if (S.sweeper > 0) { int st; waitpid(S.sweeper, &st, 0); S.sweeper = 0; }
 CHECK(ended_within(got[0], 5000));                  /* the session that takes SIGTERM ended */
 CHECK(alive(got[1]));                               /* never SIGKILLed: left to finish */
 CHECK(ended_within(got[2], 5000));                  /* Dropbear's own child ended */
 kill(got[1], SIGKILL); kill(master, SIGCONT); kill(master, SIGKILL); waitpid(master, 0, 0);
 S.pid = 0; S.state = S_OFF;
}
int main(void) {
 if (system("rm -rf " UB_SFTP_DIR " && mkdir -p " UB_SFTP_DIR)) {}
 UB_CASE(0, test_secrets);
 UB_CASE(0, test_boot_slow_view);
 UB_CASE(0, test_off_while_preparing);
 UB_CASE(0, test_view);
 UB_CASE(0, test_compose);
 UB_CASE(0, test_settle);
 UB_CASE(0, test_facts);
 UB_CASE(0, test_port);
 UB_CASE(0, test_newpass);
 UB_CASE(0, test_check);
 UB_CASE(0, test_stop_sessions);
 if (ub_case_finish()) failures++;
 printf("sftp_module_test %s (%d failures): secrets (S4), view, compose (S2, S3), settle, facts, port, newpass, check, boot_slow_view, off_while_preparing, stop_sessions\n", failures ? "FAILED" : "passed", failures);
 return failures != 0;
}
