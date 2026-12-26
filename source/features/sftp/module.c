/* SFTP file access to the Helper stick ([sftp], with Helper's modules). Off by default; the viewer turns it
 * On in either Helper menu (SYSTEM option SFTP, class EFFECT); the choice is kept in the CONFIG domain like
 * every menu choice, and the next start starts it again.
 *
 * The server: the shared Dropbear binary as a second, SFTP-only instance (-U, tools/ssh/patch_dropbear.py:
 * its own credential directory, any user name logs in, no pty/shell/exec, the "sftp" subsystem runs
 * UB_BUS_SFTP_TOOL directly), one tools/sftp/ub-sftp-ufs per session. Port 22 when free, else 2223 (said in
 * the menus through the facts); any other configured port that is busy fails the start.
 *
 * The secrets, one owner (this module) for one engage run (Off and On again keep them): an 8-character password and the
 * host key's Ed25519 seed, read from the SFTP document (sub/ub820_sftp.cfg, store domain UB_STORE_D_SFTP,
 * features/sftp/sftp_doc.h) when the stick holds them, else made at the first switch-on and saved there.
 * A valid seed on the stick is never replaced (the merge is on the fresh read); New password changes
 * only the password. The key file is composed from the seed (platform/ssh/hostkey.h); neither the seed
 * nor the password is ever logged, only the key's fingerprint. The password is the New password
 * action's note, which the menus show (the ctl dump masks it).
 *
 * The facts (system_wire.h sftp_ip, sftp_port, sftp_flags) are stated here, where they are known: the
 * address, the port, and FAILED, NO_NETWORK, PORT_ALT, READ_ONLY (writes need the store's write gate,
 * this storage set in UB_SFTP_WRITE_SETS and a verified stick: ub-sftp-ufs obeys this one fact),
 * PASS_RAM (the document's last save did not land).
 *
 * Lifecycle, stepped by the module pass and the 1 s step; nothing waits:
 *   OFF -> PREPARE (the secrets; with a readable stick only once the store has stated its document, however
 *          long that takes; Off here returns to OFF) -> LAUNCH (dropbear forked; 1 s later it must still run)
 *          -> RUNNING;
 *   RUNNING -> STOPPING: the sessions asked to end by a child (end_sessions: SIGTERM, never SIGKILL), then the
 *          master: SIGTERM, 3 s, SIGKILL.
 * One state owner: struct sftp below (no loose statics). Engage's one thread. */
#define _GNU_SOURCE
#include "platform/supervisor/ub.h"
#include "platform/supervisor/system.h"
#include "platform/supervisor/engage_bus.h"
#include "platform/supervisor/ledger.h"
#include "platform/store/store.h"
#include "platform/store/write_gate.h"
#include "platform/store/storage_set.h"
#include "platform/store/ufs_abi.h"
#include "platform/bus/bus.h"
#include "platform/os/sys.h"
#include "platform/os/fs.h"
#include "generated/tools.h"
#include "platform/ssh/proc.h"
#include "platform/ssh/hostkey.h"
#include "features/sftp/sftp_doc.h"
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <netinet/in.h>
#include <unistd.h>

#define ID "sftp"
#ifndef UB_SFTP_DIR
#define UB_SFTP_DIR "/tmp/.ub820_sftp"
#endif
#define DIR UB_SFTP_DIR
#define HOSTKEY DIR "/hostkey"
#define PWHASH DIR "/pwhash"
#define PIDFILE DIR "/pid"
#ifndef UB_SFTP_TOOL
#define UB_SFTP_TOOL UB_BUS_SFTP_TOOL
#endif
#define TOOL UB_SFTP_TOOL
#ifndef SFTP_SESSION_END_MS
#define SFTP_SESSION_END_MS 5000ull   /* how long Off waits for the sessions to end themselves */
#endif
#ifndef UB_SFTP_DROPBEAR_BIN
#define UB_SFTP_DROPBEAR_BIN "/tmp/.ub820_dropbear"   /* the one Dropbear binary, also [ssh]'s */
#endif
#define DROPBEAR_BIN UB_SFTP_DROPBEAR_BIN
#define STICK_DOC UB_UFS_STICK_PREFIX "sub/ub820_sftp.cfg"
#define STICK_DOC_BAD UB_UFS_STICK_PREFIX "sub/ub820_sftp.cfg.bad"
#define PORT_DEFAULT 22
#define PORT_FALLBACK 2223
#define OPT UB_SYS_O_SFTP
#define ACT UB_SYS_A_SFTP_NEW_PASS

enum { S_OFF, S_PREPARE, S_LAUNCH, S_RUNNING, S_STOPPING };
static const char *const state_names[] = {"off", "preparing", "starting", "running", "stopping"};
static struct sftp {
 int active, port;                       /* the options (active: the menu choice, CONFIG) */
 int state;
 int want, want_new;                     /* the newest admitted value, not acted on yet */
 uint32_t want_chg, cur_chg;             /* its change; the change the lifecycle is applying */
 pid_t pid, sweeper;
 int stop_phase;                         /* STOPPING: -1 sweep, 0 SIGTERM sent, 1 SIGKILL sent */
 unsigned long long deadline;
 uint16_t port_now;                      /* the port it listens on (0 off) */
 uint8_t failed, port_alt, pass_ram;
 unsigned char ip[4];
 /* the secrets of this engage run */
 struct ub_sftp_secrets sec;
 uint8_t pass_staged;                    /* a New password waits for the next freeze */
 uint32_t pass_act;                      /* the New password run whose save is pending */
 /* the store domain */
 struct ub_store_domain dom;
 struct ub_ledger ledger;
 struct ub_ledger_unit unit;
 struct ub_sftp_secrets frozen;
 uint8_t frz_staged;
 uint32_t mark, frz_act;
 uint32_t viewed_gen;                    /* the attachment whose document the store showed */
 uint8_t domain_ok;
} S = {.port = PORT_DEFAULT};
static const char *const sftp_names[]={UB_SYS_VALUES_SFTP(UB_SYS_VALUE_NAME) 0};
static const struct ub_option options[] = {
 {"active",0,1,&S.active,sftp_names,UB_SYS_O_SFTP},
 {"port", 22, 65535, &S.port, 0, 0},
 {0, 0, 0, 0, 0, 0}
};
struct ub_module ub_module_sftp;

static int is_our_dropbear(pid_t pid) { return ub_ssh_runs(pid, DROPBEAR_BIN); }
static int close_inherited(void) { return ub_close_inherited(); }
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-variable"
#include "platform/ssh/session_guard.h"   /* tree_read, tree_depth: the processes below the master */
#pragma GCC diagnostic pop

/* ---- facts ------------------------------------------------------------------------------------- */
static int sftp_set_listed(void) {
 static const uint32_t sets[] = { UB_SFTP_WRITE_SETS(UB_STORE_GATE_ID) 0 };
 uint32_t set = ub_storage_set_running();
 for (const uint32_t *p = sets; set && *p; p++) if (*p == set) return 1;   /* the trailing 0 ends the list */
 return 0;
}
static void facts(void) {
 struct ub_store_state_hdr st;
 uint8_t f = 0;
 uint16_t port = S.state == S_RUNNING ? S.port_now : (uint16_t)S.port;
 ub_engage_status(&st);
 if (ub_ssh_local_ipv4(S.ip)) { memset(S.ip, 0, sizeof S.ip); f |= UB_SYS_SFTP_F_NO_NETWORK; }
 if (S.failed) f |= UB_SYS_SFTP_F_FAILED;
 if (S.port_alt && S.state == S_RUNNING) f |= UB_SYS_SFTP_F_PORT_ALT;
 if (!(ub_engage_write_enabled() && !st.write_hold && sftp_set_listed() && st.media_state == UB_STORE_M_VERIFIED)) f |= UB_SYS_SFTP_F_READ_ONLY;
 if (S.pass_ram) f |= UB_SYS_SFTP_F_PASS_RAM;
 ub_sys_facts_sftp(S.ip, port, f);
}

/* ---- secrets ------------------------------------------------------------------------------------ */
static int urandom(void *b, size_t n) {
 int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
 ssize_t r = fd >= 0 ? read(fd, b, n) : -1;
 if (fd >= 0) close(fd);
 return r == (ssize_t)n ? 0 : -1;
}
static int make_pass(char out[UB_SFTP_PASS_LEN + 1]) {
 unsigned char r[UB_SFTP_PASS_LEN];
 if (urandom(r, sizeof r)) return -1;
 for (unsigned i = 0; i < UB_SFTP_PASS_LEN; i++) out[i] = UB_SFTP_ALPHABET[r[i] & 31u];   /* 256 = 8 x 32: uniform */
 out[UB_SFTP_PASS_LEN] = 0;
 ub_ssh_wipe(r, sizeof r);
 return 0;
}
/* A change of the document for the next flush (chg: the New password run, 0 for the module's own). */
static void stage(uint32_t chg) {
 if (!S.domain_ok) return;
 ub_ledger_stage(&S.ledger, 0, chg);
 ub_engage_changed(UB_STORE_D_SFTP, UB_STORE_NOW);
}
static void note_pass(void) { if (S.sec.have_pass) ub_sys_action_note(ACT, "%s", S.sec.pass); }
/* 1 when the store has stated what the stick holds for this module: no store, no readable stick (the store's
 * media state), or the document of the current attachment (present, absent or outside the grammar: dom_event).
 * No deadline: a slow attachment read (the boot listing can hold the stick for seconds) is waited for, because a
 * pair made before it would replace the one saved on the stick for this whole run. */
static int doc_stated(void) {
 struct ub_store_state_hdr st;
 if (!S.domain_ok) return 1;
 ub_engage_status(&st);
 return st.media_state < UB_STORE_M_READABLE || S.viewed_gen == st.media_gen;
}
/* 1 when the secrets are there; 0 still waiting for the stick's document; -1 no randomness. A pair saved on
 * the stick is adopted by dom_event; only what is still missing once the document is stated is made here. */
static int secrets_ready(void) {
 int made = 0;
 if (S.sec.have_pass && S.sec.have_seed) return 1;
 if (!doc_stated()) return 0;
 if (!S.sec.have_pass) { if (make_pass(S.sec.pass)) return -1; S.sec.have_pass = 1; made = 1; }
 if (!S.sec.have_seed) { if (urandom(S.sec.seed, sizeof S.sec.seed)) return -1; S.sec.have_seed = 1; made = 1; }
 if (made) { ub_log(ID, UB_ALWAYS, "made the SFTP password and host key (kept on the USB stick when saving works)"); stage(0); }
 note_pass();
 return 1;
}
/* The password's $6$ hash for Dropbear (PWHASH, read at every login). 0 done. */
static int write_pwhash(void) {
 static const char saltc[] = "./0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz";
 char hash[128], salt[17];
 unsigned char r[16];
 int rc;
 if (urandom(r, sizeof r)) return -1;
 for (unsigned i = 0; i < 16; i++) salt[i] = saltc[r[i] & 63];
 salt[16] = 0;
 ub_sha512_crypt(S.sec.pass, salt, hash);
 rc = ub_ssh_write_blob(PWHASH, (const unsigned char *)hash, strlen(hash), 0600);
 ub_ssh_wipe(hash, sizeof hash);
 return rc;
}
/* The RAM files Dropbear reads: the key from the seed, the password's hash. 0 done, else why not. */
static const char *write_secrets(void) {
 unsigned char key[UB_HOSTKEY_BYTES], pub[32];
 char fp[UB_HOSTKEY_FP];
 const char *why = 0;
 ub_hostkey_compose(S.sec.seed, key);
 if (ub_hostkey_check(key, sizeof key, pub)) why = "the host key does not check";
 else { unlink(HOSTKEY); if (ub_ssh_write_blob(HOSTKEY, key, sizeof key, 0600)) why = "cannot write the host key"; }
 ub_ssh_wipe(key, sizeof key);
 if (why) return why;
 ub_hostkey_fingerprint(pub, fp);
 ub_log(ID, UB_ALWAYS, "host key %s", fp);
 return write_pwhash() ? "cannot write the password hash" : 0;
}

/* ---- the store domain (DOCUMENT) ---------------------------------------------------------------- */
static uint32_t dom_freeze(void *user) {
 (void)user;
 S.frozen = S.sec; S.frz_staged = S.pass_staged; S.frz_act = S.pass_act; S.pass_staged = 0;
 return S.mark = ub_ledger_freeze(&S.ledger, 0, 0);
}
/* Reads only frozen and base. 1: the stick holds exactly this; 2: a document outside the grammar, kept
 * aside as .bad first; 0: write. */
static int dom_compose(void *user, uint32_t mark, const uint8_t *base, uint32_t n, int source,
                       uint8_t *out, uint32_t cap, uint32_t *used) {
 struct ub_sftp_secrets stick, m;
 int valid;
 size_t k;
 (void)user;
 if (!mark || mark != S.mark || cap < UB_SFTP_DOC_MAX || !S.frozen.have_seed || !S.frozen.have_pass) return -1;
 valid = source == UB_STORE_SRC_ABSENT ? 1 : !ub_sftp_doc_parse(base, n, &stick);
 if (source == UB_STORE_SRC_ABSENT) memset(&stick, 0, sizeof stick);
 ub_sftp_doc_merge(&stick, valid, &S.frozen, S.frz_staged, &m);
 if (memcmp(m.seed, S.frozen.seed, sizeof m.seed))
  ub_log(ID, UB_ALWAYS, "the USB stick holds another SFTP host key: it stays, and is used from the next start");
 if (strcmp(m.pass, S.frozen.pass))
  ub_log(ID, UB_ALWAYS, "the USB stick holds another SFTP password: it stays, and is used from the next start");
 k = ub_sftp_doc_compose(&m, out);
 *used = (uint32_t)k;
 ub_ssh_wipe(&stick, sizeof stick); ub_ssh_wipe(&m, sizeof m);
 if (source == UB_STORE_SRC_TARGET && valid && n == k && !memcmp(base, out, k)) return 1;
 if (source != UB_STORE_SRC_ABSENT && n && !valid) return 2;
 return 0;
}
static void dom_event(void *user, const struct ub_store_event *ev) {
 (void)user;
 if (ev->kind == UB_STORE_EV_DOMAIN_SETTLED) {
  uint32_t mark = ev->u.settled.mark;
  int saved = ev->u.settled.saved;
  ub_ledger_settled(&S.ledger, mark, saved, ev->u.settled.reason, ev->u.settled.media_gen);
  if (mark && mark != S.mark) return;
  S.pass_ram = saved != UB_STORE_SAVED;
  {
   uint32_t act = mark ? S.frz_act : S.pass_act;   /* the New password run this settlement answers */
   if (act && act == S.pass_act) {
    ub_sys_action_end(ACT, act, UB_SYS_OC_OK, (uint8_t)saved, (uint8_t)ev->u.settled.reason, 0,
                      saved == UB_STORE_SAVED ? ev->u.settled.media_gen : 0);
    S.pass_act = 0;
   }
  }
  if (mark) { S.mark = S.frz_act = 0; ub_ssh_wipe(&S.frozen, sizeof S.frozen); }
  if (saved != UB_STORE_SAVED) {
   char o[96];
   ub_log(ID, UB_ALWAYS, "SFTP password and key: %s (they stay valid until the player restarts)", ub_ledger_outcome(saved, ev->u.settled.reason, o, sizeof o));
  }
  facts();
  return;
 }
 if (ev->kind != UB_STORE_EV_DOMAIN_VIEWED || !ev->u.view.media_gen) return;
 S.viewed_gen = ev->u.view.media_gen;
 {
  struct ub_sftp_secrets stick;
  if (ev->source != UB_STORE_SRC_ABSENT && ub_sftp_doc_parse(ev->u.view.bytes, ev->u.view.n, &stick)) {
   ub_log(ID, UB_ALWAYS, "sub/ub820_sftp.cfg cannot be read as an SFTP document; it is kept aside when new ones are saved");
   return;
  }
  if (ev->source == UB_STORE_SRC_ABSENT) memset(&stick, 0, sizeof stick);
  /* adopted only while this run has none of its own (one pair per engage run) */
  if (!S.sec.have_pass && stick.have_pass) { memcpy(S.sec.pass, stick.pass, sizeof S.sec.pass); S.sec.have_pass = 1; note_pass(); }
  if (!S.sec.have_seed && stick.have_seed) { memcpy(S.sec.seed, stick.seed, sizeof S.sec.seed); S.sec.have_seed = 1; }
  ub_ssh_wipe(&stick, sizeof stick);
 }
 ub_engage_kick(&ub_module_sftp);
}
static void domain_init(void) {
 ub_ledger_init(&S.ledger, &S.unit, 1);
 memset(&S.dom, 0, sizeof S.dom);
 S.dom.id = UB_STORE_D_SFTP; S.dom.kind = UB_STORE_K_DOCUMENT;
 S.dom.target = STICK_DOC; S.dom.before = STICK_DOC_BAD; S.dom.max_bytes = 4096u; S.dom.user = &S;
 S.dom.freeze = dom_freeze; S.dom.compose = dom_compose;
 S.domain_ok = !ub_engage_domain(&S.dom, dom_event);
 if (!S.domain_ok) ub_log(ID, UB_ALWAYS, "the SFTP password is not kept on the USB stick (no store)");
}

/* ---- the lifecycle ------------------------------------------------------------------------------ */
static int port_free(int port) {
 int s = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0), one = 1, ok;
 struct sockaddr_in a;
 if (s < 0) return 0;
 memset(&a, 0, sizeof a); a.sin_family = AF_INET; a.sin_port = htons((uint16_t)port); a.sin_addr.s_addr = htonl(INADDR_ANY);
 (void)setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
 ok = !bind(s, (struct sockaddr *)&a, sizeof a);
 close(s);
 return ok;
}
/* The probe launch() asks (a seam: the module test answers it). */
static int (*port_probe)(int port) = port_free;
/* The port to listen on: the configured one when free; 22 busy -> 2223 when that is free (*alt set); else -1. */
static int choose_port(int port, uint8_t *alt) {
 *alt = 0;
 if (port_probe(port)) return port;
 if (port == PORT_DEFAULT && port_probe(PORT_FALLBACK)) { *alt = 1; return PORT_FALLBACK; }
 return -1;
}
/* The effect of the change being applied ended (value: the server runs or not). */
static void settle(uint8_t effect, int value, uint16_t code) {
 ub_sys_effect(OPT, S.cur_chg, effect, value, code);
 if (effect == UB_SYS_E_OK && S.cur_chg) ub_config_stage(&options[0], value, UB_STORE_NOW, S.cur_chg);
 S.cur_chg = 0;
}
static void start_failed(const char *why) {
 ub_log(ID, UB_ALWAYS, "SFTP start failed: %s", why);
 ub_sys_option_note(OPT, "%s", why);
 S.failed = 1; S.state = S_OFF; S.port_now = 0;
 unlink(PWHASH);
 settle(UB_SYS_E_FAILED, 0, 1);
 facts();
}
static void begin_start(void) {
 S.state = S_PREPARE; S.failed = 0;
 ub_sys_effect(OPT, S.cur_chg, UB_SYS_E_APPLYING, 0, 0);
}
static void launch(void) {
 const char *why;
 const struct ub_option *ssh_port = ub_option_find("ssh", "port");
 char portstr[12];
 int port = S.port;
 if (port < 1024 && port != PORT_DEFAULT) { start_failed("[sftp] port must be 22 or 1024..65535"); return; }
 if (ssh_port && ub_module_enabled("ssh") && *ssh_port->value == port) { start_failed("[sftp] port is [ssh]'s port"); return; }
 if (mkdir(DIR, 0700) && errno != EEXIST) { start_failed("cannot make its RAM folder"); return; }
 if (chmod(DIR, 0700)) { start_failed("cannot make its RAM folder private"); return; }
 if ((why = write_secrets())) { start_failed(why); return; }
 if (ub_ssh_write_blob(TOOL, ub_tool_sftp, ub_tool_sftp_size, 0700) ||
     ub_ssh_write_blob(DROPBEAR_BIN, ub_tool_dropbear, ub_tool_dropbear_size, 0700)) { start_failed("cannot write its programs to /tmp"); return; }
 {
  int chosen = choose_port(port, &S.port_alt);
  if (chosen < 0) { start_failed(port == PORT_DEFAULT ? "ports 22 and 2223 are in use" : "its port is in use"); return; }
  if (S.port_alt) ub_log(ID, UB_ALWAYS, "port 22 is in use: SFTP listens on %d", PORT_FALLBACK);
  port = chosen;
 }
 snprintf(portstr, sizeof portstr, "%d", port);
 {
  char *a[] = {(char *)DROPBEAR_BIN, (char *)"-F", (char *)"-r", (char *)HOSTKEY, (char *)"-p", portstr, (char *)"-P", (char *)PIDFILE,
               (char *)"-j", (char *)"-k", (char *)"-I", (char *)"300", (char *)"-T", (char *)"5",
               (char *)"-c", (char *)TOOL, (char *)"-U", (char *)DIR, 0};
  pid_t pid = ub_ssh_spawn(a, 1);
  if (pid < 0) { start_failed("cannot start dropbear"); return; }
  S.pid = pid;
 }
 S.port_now = (uint16_t)port; S.state = S_LAUNCH; S.deadline = ub_now_ms() + 1000;
}
static void stopped(void) {
 S.state = S_OFF; S.port_now = 0; S.port_alt = 0;
 unlink(PIDFILE); unlink(PWHASH);
 ub_log(ID, UB_ALWAYS, "SFTP server: stopped");
 settle(UB_SYS_E_OK, 0, 0);
 facts();
}
/* The sessions end themselves (Off). Every ub-sftp-ufs below the master gets SIGTERM; it ends after the libufs call
 * it is in (it takes signals only while it waits for its client) and closes its handles. It is never SIGKILLed: a
 * process ended inside libufs leaves DFAT's shared state torn for every libufs user until a restart (libufs
 * 0x28345950, 1.82 = 1.85), the store's rule "children are never killed". One that has not ended by the deadline is
 * left to finish and logged. Then the master's other children (Dropbear's, no libufs) get SIGTERM. In the sweeper
 * child; returns how many sessions were left running. */
static unsigned end_sessions(int master) {
 static struct tree_proc t[GUARD_PROCS];
 unsigned n, left = 0, i;
 unsigned long long until = ub_now_ms() + SFTP_SESSION_END_MS;
 int asked = 0;
 for (;;) {
  left = 0;
  n = tree_read(t, GUARD_PROCS);
  for (i = 0; i < n; i++) {
   if (!tree_depth(t, n, t[i].pid, master) || !ub_ssh_runs(t[i].pid, TOOL)) continue;
   left++;
   if (!asked) kill(t[i].pid, SIGTERM);
  }
  asked = 1;
  if (!left || ub_now_ms() >= until) break;
  ub_sleep_ms(50);
 }
 for (i = 0; i < n; i++)
  if (tree_depth(t, n, t[i].pid, master)) {
   if (ub_ssh_runs(t[i].pid, TOOL)) ub_log(ID, UB_ALWAYS, "SFTP session PID%d has not ended in %u ms; left to finish (never killed inside libufs)", t[i].pid, (unsigned)SFTP_SESSION_END_MS);
   else kill(t[i].pid, SIGTERM);
  }
 return left;
}
static void begin_stop(void) {
 pid_t p = ub_ssh_server_poll(&S.pid, ID, PIDFILE) == UB_SSH_PENDING ? S.pid : 0;
 if (!p) { stopped(); return; }
 kill(p, SIGSTOP);   /* no new session while the open ones are swept */
 S.sweeper = fork();
 if (!S.sweeper) {
  if (close_inherited()) _exit(126);
  (void)end_sessions(p);
  _exit(0);
 }
 S.state = S_STOPPING;
 if (S.sweeper > 0) { S.stop_phase = -1; S.deadline = ub_now_ms() + SFTP_SESSION_END_MS + 1000; }
 else { S.sweeper = 0; kill(p, SIGTERM); kill(p, SIGCONT); S.stop_phase = 0; S.deadline = ub_now_ms() + 3000; }
}
static void lifecycle(void) {
 if ((S.state != S_STOPPING || S.stop_phase >= 0) && S.sweeper > 0) (void)ub_ssh_child_gone(&S.sweeper, 0);
 if (S.want_new && (S.state == S_OFF || S.state == S_RUNNING || S.state == S_PREPARE)) {
  S.want_new = 0;
  if (S.cur_chg) settle(UB_SYS_E_UNKNOWN, S.state == S_RUNNING, UB_SYS_EC_REPLACED);   /* never left open */
  S.cur_chg = S.want_chg;
  if (S.state == S_PREPARE) {   /* still waiting for the stick's document: nothing runs yet */
   if (S.want) ub_sys_effect(OPT, S.cur_chg, UB_SYS_E_APPLYING, 0, 0);
   else { S.state = S_OFF; settle(UB_SYS_E_OK, 0, 0); }
  }
  else if (S.want && S.state == S_OFF) begin_start();
  else if (!S.want && S.state == S_RUNNING) begin_stop();
  else settle(UB_SYS_E_OK, S.state == S_RUNNING, 0);   /* already so */
 }
 switch (S.state) {
 case S_PREPARE: {
  int r = secrets_ready();
  if (r < 0) start_failed("no randomness for the password and key");
  else if (r > 0) launch();
  break;
 }
 case S_LAUNCH:
  if (ub_ssh_server_poll(&S.pid, ID, PIDFILE) != UB_SSH_PENDING) { start_failed("dropbear exited at startup; see the log"); break; }
  if (ub_now_ms() < S.deadline) break;
  S.state = S_RUNNING;
  ub_log(ID, UB_ALWAYS, "SFTP server: port %u", (unsigned)S.port_now);
  settle(UB_SYS_E_OK, 1, 0);
  break;
 case S_RUNNING:
  if (ub_ssh_server_poll(&S.pid, ID, PIDFILE) != UB_SSH_PENDING) {
   S.failed = 1; S.state = S_OFF; S.port_now = 0; unlink(PWHASH);
   ub_sys_effect_value(OPT, 0); ub_sys_option_note(OPT, "the SFTP server ended; see the log");
  }
  break;
 case S_STOPPING:
  if (S.stop_phase < 0) {
   if (!ub_ssh_child_gone(&S.sweeper, 0) && ub_now_ms() < S.deadline) break;
   if (S.pid > 0) { kill(S.pid, SIGTERM); kill(S.pid, SIGCONT); }
   S.stop_phase = 0; S.deadline = ub_now_ms() + 3000; break;
  }
  if (ub_ssh_server_poll(&S.pid, ID, PIDFILE) != UB_SSH_PENDING) { stopped(); break; }
  if (ub_now_ms() < S.deadline) break;
  if (!S.stop_phase) { kill(S.pid, SIGKILL); S.stop_phase = 1; S.deadline = ub_now_ms() + 1000; }
  else S.deadline = ub_now_ms() + 1000;   /* a process in a kernel wait: stays tracked, reaped by a later pass */
  break;
 default: break;
 }
 facts();
}
static void step(struct ub_part *p, struct ub_target *t) { (void)p; (void)t; lifecycle(); }
static void pass(struct ub_module *m) { (void)m; lifecycle(); }

/* ---- the menus' requests ------------------------------------------------------------------------ */
static int check(const struct ub_option *o, int value, uint32_t *retry_ms) {
 (void)value;
 if (o != &options[0]) return 0;
 if (S.state == S_LAUNCH || S.state == S_STOPPING || S.want_new) { *retry_ms = 250; return -1; }   /* PREPARE: see lifecycle */
 return 0;
}
static void set(const struct ub_option *o, int value, uint32_t chg) {
 if (o != &options[0]) return;
 S.want = value; S.want_chg = chg; S.want_new = 1;
 ub_engage_kick(&ub_module_sftp);
}
/* New password: a new password at once (RAM hash and the note), its save through the document; the
 * run ends when that save settles (the menus then say whether it is kept on the stick). */
static int action(struct ub_module *m, uint16_t id, uint32_t act_chg, uint32_t *retry_ms) {
 (void)m;
 if (id != ACT) return UB_SYS_R_ACTION;
 if (!act_chg) {
  if (S.pass_act || S.state == S_PREPARE || !doc_stated()) { *retry_ms = 250; return -1; }   /* never a pair before the stick's */
  return 0;
 }
 if (make_pass(S.sec.pass)) { ub_sys_action_end(ACT, act_chg, UB_SYS_OC_FAILED, UB_SYS_SAVED_NONE, 0, 1, 0); return 0; }
 S.sec.have_pass = 1;
 if (!S.sec.have_seed && !urandom(S.sec.seed, sizeof S.sec.seed)) S.sec.have_seed = 1;
 note_pass();
 if ((S.state == S_RUNNING || S.state == S_LAUNCH) && write_pwhash()) ub_log(ID, UB_ALWAYS, "cannot write the new password hash");
 ub_log(ID, UB_ALWAYS, "new SFTP password");
 S.pass_staged = 1; S.pass_act = act_chg;
 if (S.domain_ok) stage(act_chg);
 else { ub_sys_action_end(ACT, act_chg, UB_SYS_OC_OK, UB_STORE_NOT_SAVED, UB_STORE_W_NO_TOOL, 0, 0); S.pass_act = 0; S.pass_ram = 1; }
 facts();
 return 0;
}
static void bus_dump(struct ub_module *m, struct ub_bus_json *j) {
 (void)m;
 ub_bus_json_str(j, "state", state_names[S.state]);
 ub_bus_json_i32(j, "dropbear_pid", (int32_t)S.pid);
 ub_bus_json_u32(j, "port", S.port_now);
 ub_bus_json_bool(j, "secrets", S.sec.have_pass && S.sec.have_seed);
 ub_bus_json_bool(j, "pass_ram", S.pass_ram);
 ub_bus_json_u32(j, "viewed_gen", S.viewed_gen);
}
static void start(struct ub_module *m) {
 (void)m;
 domain_init();
 ub_sys_avail(OPT, 1);
 ub_sys_effect_value(OPT, 0);
 if (S.active) { S.want = 1; S.want_chg = 0; S.want_new = 1; ub_log(ID, UB_ALWAYS, "SFTP on at start (the menu choice)"); }
 facts();
 ub_engage_kick(&ub_module_sftp);
}
static const uint16_t actions[] = {ACT};
static const struct ub_module_bus bus = {0, 0, 0, bus_dump, actions, 1, action, 0, 0, pass};
static struct ub_part parts[] = {
 {"server", 0, 0, 0, 0, 0, step, {0}, 0, 0, 0},
};
struct ub_module ub_module_sftp = {
 ID, "SFTP file access to the Helper stick (Dropbear -U + ub-sftp-ufs); off until switched on in the menu",
 1, options, start, parts, sizeof parts / sizeof *parts, 0, 0, &bus, check, set
};
