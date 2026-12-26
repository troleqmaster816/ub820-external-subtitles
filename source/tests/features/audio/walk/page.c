/* The External Audio page as a real bus client in the role of apl_dispsrv: one command of the viewer a line comes from walk.c. */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <poll.h>
#include <fcntl.h>
#include <unistd.h>
#include "platform/bus/bus.h"
#include "platform/bus/sys.h"
#include "platform/bus/audio.h"
#include "platform/supervisor/engage_bus.h"
static double sec(void) {
 struct timespec t;
 clock_gettime(CLOCK_MONOTONIC, &t);
 return t.tv_sec + t.tv_nsec / 1e9;
}
static double T0;
#define SAY(...)                                                                                                                                     \
 do {                                                                                                                                                \
  printf("%8.3f ", sec() - T0);                                                                                                                      \
  printf(__VA_ARGS__);                                                                                                                               \
  putchar('\n');                                                                                                                                     \
  fflush(stdout);                                                                                                                                    \
 } while (0)
static struct ub_ai_topic t;
static uint8_t tp[3][UB_AI_PATH_MAX];
static int have;
static void page(void) {
 static char was[200];
 char b[200];
 static const char *R[] = {"",
                           "busy",
                           "format",
                           "Cannot read the file.",
                           "External audio stopped.",
                           "refused",
                           "track limit",
                           "setting",
                           "departed",
                           "External audio ended",
                           "no recall",
                           "The player can't keep up with this file."};
 if (t.state.pending == UB_AI_PICK)
  snprintf(b, sizeof b, "%s%s%s",
           t.choosing                                   ? "(list of tracks)"
           : t.state.reason == UB_AI_STALLED            ? "Restarting external audio..."
           : t.keep || t.state.actual == UB_AI_EXTERNAL ? "Applying..."
                                                        : "Preparing...",
           t.scan ? " (percent)" : "", t.keep ? " [plays on]" : "");
 else
  snprintf(b, sizeof b, "%s %s%s%s",
           t.state.actual == UB_AI_EXTERNAL ? "plays: external."
           : t.state.actual == UB_AI_DISC   ? "plays: disc."
                                            : "-",
           R[t.state.reason], t.scan ? " (percent)" : "", t.state.pending == UB_AI_OFF ? " off..." : "");
 if (strcmp(b, was)) {
  strcpy(was, b);
  SAY("PAGE %s", b);
 }
}
extern double walk_t0;
extern int page_fd[2];
int ui_main(void) {
 T0 = walk_t0;
 ub_bus_stock_dir = "stock";
 signed fd = page_fd[0];
 char q[4096];
 unsigned n = 0;
 const char *root = getenv("WALK_ROOT");
 static struct ub_bus_client bus;
 struct ub_bus_client_cfg cfg = {
     .role = UB_BUS_ROLE_DISPSRV, .server_role = UB_BUS_ROLE_ENGAGE, .service = UB_BUS_SVC_ENGAGE, .topics = UB_ENGAGE_SUB_AUDIO};
 if (ub_bus_client_open(&bus, &cfg)) return 3;
 for (;;) {
  struct ub_bus_client_event ev;
  ub_bus_client_tick(&bus);
  while (ub_bus_client_next(&bus, &ev)) {
   if (ev.kind == UB_BUS_CEV_LINK) {
    if (ev.u.link.state != UB_BUS_LINK_READY) { have = 0; }
    SAY("UI link %u", ev.u.link.state);
   } else if (ev.kind == UB_BUS_CEV_MUTATION && ev.u.mut.state != UB_BUS_M_DONE)
    SAY("UI answer state=%u result=%d", ev.u.mut.state, (int)ev.u.mut.result);
   else if (ev.kind == UB_BUS_CEV_EVENT && ev.u.event.topic == UB_AUD_TOPIC &&
            ub_ai_body(&t, UB_AUD_TOPIC, NULL, ev.u.event.body, ev.u.event.body_len)) {
    if (t.length) {
     memcpy(tp[0], t.path, t.length);
     t.path = tp[0];
    }
    if (t.failed.length) {
     memcpy(tp[1], t.failed.path, t.failed.length);
     t.failed.path = tp[1];
    }
    have = 1;
    page();
   }
  }
  ssize_t g = read(fd, q + n, sizeof q - 1 - n);
  if (g > 0) n += g;
  q[n] = 0;
  char *e;
  while (have && t.h.load && (e = strchr(q, '\n'))) {
   *e = 0;
   char s[1000];
   strcpy(s, q);
   n -= e + 1 - q;
   memmove(q, e + 1, n + 1);
   struct ub_ai_topic m = {.h = t.h};
   char *k = strstr(s, ":pcm");
   if (k) *k = 0;
   m.pcm = k != 0;
   static uint8_t path[UB_AI_PATH_MAX];
   if (!strcmp(s, "off")) m.action = UB_AI_OFF;
   else if (!strcmp(s, "cancel")) m.action = UB_AI_CANCEL;
   else if (!strcmp(s, "red")) m.action = UB_AI_RECALL;
   else if (!strncmp(s, "choose:", 7)) {
    int i = atoi(s + 7) - 1;
    if (i >= t.tracks.n) {
     SAY("UI no track %d of %d", i + 1, t.tracks.n);
     continue;
    }
    m.action = UB_AI_CHOOSE;
    m.token = ub_ai_token(t.tracks.row[i]);
   } else if (!strncmp(s, "edit:", 5)) {
    m.action = UB_AI_EDIT;
    m.edit = t.edit;
    ub_bus_put32(m.edit.v, (uint32_t)atoi(s + 5));
    m.pcm = t.pcm;
   } else if (!strncmp(s, "level:", 6)) {
    m.action = UB_AI_EDIT;
    m.edit = t.edit;
    m.edit.v[4] = (uint8_t)atoi(s + 6);
    m.pcm = t.pcm;
   } else {
    char f[1400];
    unsigned long long z = 0;
    snprintf(f, sizeof f, "%s/%s.size", root, s);
    FILE *x = fopen(f, "r");
    if (x) {
     if (fscanf(x, "%llu", &z) != 1) z = 0;
     fclose(x);
    }
    m.action = UB_AI_PICK;
    m.length = strlen(s);
    memcpy(path, s, m.length);
    m.path = path;
    m.size = z;
   }
   static uint8_t body[UB_BUS_MUTATE_BODY_MAX];
   uint32_t ticket;
   int len = ub_ai_body(&m, UB_AUD_SET, body, NULL, sizeof body);
   int rc = len ? ub_bus_mutate(&bus, UB_AUD_SET, body, len, 0, 3000, &ticket) : -9;
   if (rc) SAY("UI %s not sent rc=%d len=%d", s, rc, len);
   else SAY("UI %s sent for rev %u", s, m.h.rev);
  }
  struct ub_bus_watch w;
  struct pollfd p[2] = {{fd, POLLIN, 0}};
  unsigned k = ub_bus_client_watch(&bus, &w, 1);
  if (k) p[1] = (struct pollfd){w.fd, w.events, 0};
  poll(p, 1 + k, 20);
  if (k && p[1].revents) ub_bus_client_dispatch(&bus, w.fd, p[1].revents);
 }
}
