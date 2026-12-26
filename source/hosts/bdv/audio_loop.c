/* One resident audio controller. Only this loop drives its bus endpoint.
 * The precision worker can block in the native clock request and the io
 * worker can block on storage. Neither schedules decoder observation. */
#include "hosts/bdv/audio.h"
#include "hosts/bdv/audio_io.h"
#include "hosts/bdv/bdv.h"
#include "platform/bus/bus.h"
#include "platform/bus/aud_protect.h"
#include "platform/log/log.h"
#include "platform/os/payload_thread.h"
#include "platform/os/payload_time.h"
#include <errno.h>
#include <poll.h>
#include <string.h>
#include <unistd.h>


/* The load exists before the first SET. Only the local, committed
 * playlist can supply its identity. Engage echoes that scope in AUD. */
static void audio_load(struct ub_bdv_audio *a, struct ub_ai_scope scope, uint64_t server) {
 struct ub_aud_host *h = &a->host;
 struct ub_ac *c = &h->core;
 struct ub_ac_load l = {.h=scope,.engage_birth=server};
 pthread_mutex_lock(&a->mtx);
 if (!a->closing && a->cur < a->n_loads && a->disc_known && a->disc_done == a->disc_want &&
     a->load[a->cur].disc == a->disc && memcmp(a->edition,(uint8_t[16]){0},16) &&
     ub_ai_disc((struct ub_ai_bytes){(uint8_t *)a->disc_id,32},l.h.disc)) {
  l.epoch = a->cur_epoch;
  l.mm = a->load[a->cur].mm_id;
  l.discs = a->load[a->cur].n_d;
  l.h.load = a->load[a->cur].seq;
  memcpy(l.h.edition,a->edition,16);
  h->waiting.disc_rate=a->disc_rate;
 }
 pthread_mutex_unlock(&a->mtx);
 if (!l.epoch || l.mm != ub_bdv_mm_open_id() || l.epoch == c->load.epoch) return;
 l.h.rev = 0;
 if (!ub_ac_load(c,&l)) return;
 h->last_rev = h->action = h->back = h->reason = h->external = h->mute = h->ack = h->rerun_x = 0;
 h->getter = h->serving = h->choosing = h->departed = h->carried = h->stays = h->unnamed = 0;
 h->dirty = 1;
}

static void audio_event(struct ub_bdv_audio *a, const struct ub_ai_topic *t, uint64_t server) {
 struct ub_aud_host *h = &a->host;
 struct ub_ac *c = &h->core;
 if (!server || !t->h.boot) return;
 audio_load(a,t->h,server);
 if (!c->live || c->load.engage_birth != server || !ub_ai_same_load(&t->h,&c->load.h) ||
     t->h.rev < h->last_rev) return;
 if (t->h.media != c->load.h.media) {
  pthread_mutex_lock(&a->mtx);
  for (unsigned r=0; r<2; r++) {
   struct ub_aud_plan *p = a->bind[r].plan;
   if (p && p->media_gen != t->h.media) {
    p->failed = 1;
    ub_ah_changed(h);
   }
  }
  pthread_mutex_unlock(&a->mtx);
  if (h->action == AC_PICK) { h->action = 0; h->reason = UB_AI_LOST; ub_ah_unmute(a,1); }   /* its stick is gone */
  if (c->a.action == AC_PICK && !c->a.claim) { h->reason = UB_AI_LOST; ub_ac_finish(c,AC_SUPERSEDED); }
  c->load.h.media = t->h.media;
 }
 h->carried = t->back;
 /* engage states a choice: CHOOSE answers the listed pick it names */
 if (t->action==UB_AI_CHOOSE) {
  if (t->h.rev<=h->last_rev || t->pick!=h->last_rev) return;
  h->last_rev=t->h.rev;
  h->dirty=1;
  if (h->ticket && h->ticket==c->a.ticket && ub_aud_choose(a,h->ticket,t,c->view.clock_valid?c->view.x:0)) {
   c->revision=c->a.revision=t->h.rev;
   h->waiting.token=t->token; h->waiting.pcm=t->pcm; h->waiting.edit=t->edit; h->choosing=0;
  } else {
   h->reason=UB_AI_LOST;
   if (!c->a.claim) ub_ac_finish(c,AC_REFUSED);
  }
  return;
 }
 /* The sound engage means by keep is the one it last heard of. Another one here is a change it does not know yet, begun or
  * done: it plays until the newer pick is ready, but cannot go on in its place (unnamed). Only a kept track may carry a
  * newer revision (stays). */
 unsigned r = c->life.stream-c->load.discs-1u;
 if (t->keep && t->h.rev > h->last_rev && r < 2 &&
     (h->mute || (t->state.active && !h->stays && c->bound[r].revision != t->state.active))) h->unnamed = 1;
 if ((!t->action || t->action==UB_AI_CANCEL) && t->h.rev > h->last_rev) {
  /* A newer HEAD still pending supersedes an unclaimed older choice. */
  h->action = 0;
  h->choosing=0;
  if (!c->a.claim) ub_ac_finish(c,t->action==UB_AI_CANCEL?AC_CANCELLED:AC_SUPERSEDED);
  if (!t->state.pending) {
   h->last_rev = t->h.rev;
   h->reason = t->state.reason;
   if (h->ack <= t->h.rev) h->ack = 0;   /* the successor mark ends with the change engage ended */
   if (!t->keep) ub_ah_mute(a,1);   /* also when the pick's own message was lost with the link */
   ub_ah_drop(a,t->action==UB_AI_CANCEL ? t->h.rev-1 : 0);   /* engage ended the change with its reason; CANCEL is the revision after it */
  } else if (t->state.pending == UB_AI_PICK) {
   if (t->h.rev > h->ack) h->ack = t->h.rev;   /* the playing sound goes on until this pick is ready */
  }
 }
 /* the viewer's AUDIO left our reserve in this load before its RECALL came: the recall does not run */
 if (t->action == UB_AI_RECALL && h->departed && t->h.rev > h->last_rev) {
  h->last_rev = t->h.rev; h->reason = UB_AI_DEPARTED; h->dirty = 1;
  return;
 }
 ub_ah_queue(h,t);
}

/* Consume the borrowed event before the next bus pull. A resumed
 * session keeps its waiting edge. A new peer must establish a new load. */
static uint64_t audio_receive(struct ub_bdv_audio *a, const struct ub_bus_client_event *ev,
                              uint32_t pid, uint64_t birth, uint64_t server) {
 if (ev->kind == UB_BUS_CEV_LINK) {
  int up = ev->u.link.state == UB_BUS_LINK_READY;
  /* what engage acknowledged is known again only after every slot was stated on this link (a resumed engage still
   * holds it, a new one does not: both get every slot once) */
  a->host.prot_known = 0;
  if (!up || (server && !ev->u.link.resumed)) {
   int gone = up || ev->u.link.state == UB_BUS_LINK_REFUSED;
   if (gone) a->host.action = 0;
   ub_ac_link(&a->host.core,gone ? AC_GONE : AC_DETACHED);
  }
  a->host.dirty = 1;
  if (up) { server = ev->u.link.server.birth; ub_ac_link(&a->host.core,AC_CONNECTED); }
  ub_log_line("bdv","audio bus=%u selection=%u",ev->u.link.state,a->host.selection);
 } else if (ev->kind == UB_BUS_CEV_MUTATION && ev->u.mut.ticket == a->host.reporting) {
  unsigned state = ev->u.mut.state;
  if (state == UB_BUS_M_DONE || state == UB_BUS_M_REFUSED || state == UB_BUS_M_LOST ||
      state == UB_BUS_M_ABANDONED) {
   a->host.reporting = 0;
   /* E_CHANGED retires an old revision. The next AUD snapshot
    * supplies its successor after HEAD, so do not resend stale state. */
   if (state != UB_BUS_M_DONE && !(state == UB_BUS_M_REFUSED && ev->u.mut.result == UB_BUS_E_CHANGED))
    a->host.dirty = 1;
  }
 } else if (ev->kind == UB_BUS_CEV_MUTATION && a->host.prot_ticket && ev->u.mut.ticket == a->host.prot_ticket) {
  struct ub_aud_host *h = &a->host;
  unsigned state = ev->u.mut.state;
  if (state == UB_BUS_M_DONE || state == UB_BUS_M_REFUSED || state == UB_BUS_M_LOST || state == UB_BUS_M_ABANDONED) {
   h->prot_ticket = 0;
   if (state == UB_BUS_M_DONE) {   /* engage holds the record sent; only a DONE says so */
    h->prot_seq[h->prot_slot] = h->prot_sent;
    h->prot_known |= (uint16_t)(1u << h->prot_slot);
    h->prot_refused = 0;
   } else if (state == UB_BUS_M_REFUSED) {   /* not engage's (its boot, our incarnation): stated again after a pause */
    h->prot_retry = -1;                     /* the next report pass starts the pause on the loop's clock */
    if (!h->prot_refused) ub_log_line("bdv","audio protected refused slot=%u result=%d",h->prot_slot,(int)ev->u.mut.result);
    h->prot_refused = 1;
   }
  }
 } else if (ev->kind == UB_BUS_CEV_EVENT && ev->u.event.topic == UB_AUD_TOPIC) {
  struct ub_ai_topic t;
  if (pid && birth && ub_ai_body(&t,UB_AUD_TOPIC,NULL,ev->u.event.body,ev->u.event.body_len)) {
   a->host.boot = t.h.boot;
   a->host.media = t.h.media;
   if (t.h.pid == pid && t.h.birth == birth) audio_event(a,&t,server);
  }
 }
 return server;
}

/* A report is about the adopted revision only: its state, list and route never describe a pending one. */
static struct ub_ai_topic report_body(struct ub_aud_host *h, struct ub_ai_scope scope) {
 struct ub_ac *c = &h->core;
 struct ub_ai_topic report = {.h=c->live ? c->load.h : scope,.state=ub_ah_status(h)};
 report.h.rev = c->live ? h->last_rev : 0;
 report.disc_rate=h->waiting.disc_rate;
 report.choosing=h->choosing && report.state.pending==UB_AI_PICK;
 int plays = report.state.active && report.state.active==report.h.rev;
 report.keep = h->stays && c->live && c->life.binding && !report.state.pending;   /* also in a jump; engage has its list and route */
 if (report.h.rev && !report.keep && ub_ai_is_pick(h->waiting.action) &&
     (report.state.pending==UB_AI_PICK || plays))
  report.tracks=h->waiting.tracks;
 if (plays && !report.keep) { report.route=h->waiting.route; report.objects=h->waiting.objects; report.channels=h->waiting.channels; }
 report.scan = h->scan; report.film = h->film;
 /* only the revision playing with nothing on the way can be asked for again */
 report.again = (h->again || (c->silent && h->rerun_x)) && plays && !report.state.pending;   /* for other outputs, or silent */
 /* stranded: a reserve of ours current with nothing bound; back: our binding's return target, for engage to keep */
 report.stranded = c->live && c->life.stream > c->load.discs && !c->life.binding;
 report.back = c->live && c->life.stream > c->load.discs && c->life.binding ? (uint8_t)ub_ah_back(h) : 0;
 return report;
}
/* b says what a said: engage needs no second report. */
static int report_same(const struct ub_ai_topic *a, const struct ub_ai_topic *b) {
 return ub_ai_same_load(&a->h,&b->h) && a->h.rev == b->h.rev && !memcmp(&a->state,&b->state,sizeof a->state) &&
        a->stranded == b->stranded && a->back == b->back && a->choosing == b->choosing && a->again == b->again && a->scan == b->scan && a->film == b->film;
}
static void audio_report(struct ub_aud_host *h, struct ub_bus_client *bus, struct ub_ai_scope scope) {
 if (h->reporting || !scope.boot || h->core.link != AC_CONNECTED) return;
 struct ub_ai_topic report = report_body(h,scope);
 if (!h->dirty && report_same(&report,&h->reported)) return;
 uint8_t bytes[UB_BUS_MUTATE_BODY_MAX];
 int n = ub_ai_body(&report,UB_AUD_REPORT,bytes,NULL,sizeof bytes);
 if (n && !ub_bus_mutate(bus,UB_AUD_REPORT,bytes,n,0,3000,&h->reporting)) {
  h->reported = report;
  h->dirty = 0;
 }
}

/* The files the plan slots still read raw, to engage (UB_AUD_PROTECTED): the lowest slot whose hold differs from what
 * engage acknowledged, with the other differing slots as unacked (engage's set is whole only when a record says none),
 * one record in flight; on a known boot and a connected link only. A hold that changes while its path is copied is
 * stated from the next snapshot. */
#ifndef UB_AH_PROT_MUTATE
#define UB_AH_PROT_MUTATE ub_bus_mutate
#endif
static void prot_report(struct ub_bdv_audio *a, struct ub_bus_client *bus, struct ub_ai_scope scope, int64_t now) {
 struct ub_aud_host *h = &a->host;
 struct ub_aud_hold holds[UB_AUD_PLANS];
 struct ub_aud_prot r;
 uint8_t bytes[UB_AUD_PROT_MAX];
 unsigned slot = UB_AUD_PLANS;
 uint16_t unacked = 0, n;
 int len;
 if (h->prot_retry < 0) h->prot_retry = now + 1000000;
 if (h->prot_ticket || !scope.boot || h->core.link != AC_CONNECTED || now < h->prot_retry) return;
 ub_aud_holds(a,holds);
 for (unsigned i = 0; i < UB_AUD_PLANS; i++) {
  if ((h->prot_known >> i & 1u) && h->prot_seq[i] == holds[i].seq) continue;
  if (slot == UB_AUD_PLANS) slot = i; else unacked |= (uint16_t)(1u << i);
 }
 if (slot == UB_AUD_PLANS) return;
 memset(&r,0,sizeof r);
 r.boot = scope.boot; r.pid = scope.pid; r.birth = scope.birth;
 r.slot = (uint8_t)slot; r.held = holds[slot].held; r.unacked = unacked;
 if (r.held) {
  _Static_assert(UB_AUD_PATH_MAX == UB_AUD_PROT_PATH_MAX, "a hold's path fits its record");
  len = ub_aud_hold_path(a,slot,holds[slot].seq,r.path);
  if (len <= 0) return;   /* it changed meanwhile */
  r.path_len = (uint16_t)len; r.media_gen = holds[slot].media_gen;
 }
 n = ub_aud_prot_put(bytes,&r);
 if (n && !UB_AH_PROT_MUTATE(bus,UB_AUD_PROTECTED,bytes,n,0,3000,&h->prot_ticket)) { h->prot_slot = (uint8_t)slot; h->prot_sent = holds[slot].seq; }
}

static void update_disc(struct ub_bdv_audio *a) {
 struct ub_aud_host *h = &a->host;
 uint32_t mm = ub_bdv_mm_open_id();
 /* An inadmissible MM state can temporarily hide the same open id. */
 if (mm && mm != __atomic_load_n(&h->disc_mm,__ATOMIC_ACQUIRE)) {
  ub_aud_set_inject(a,0);
  __atomic_store_n(&h->disc_mm,mm,__ATOMIC_RELEASE);
  ub_aud_disc_post(a);
 }
 if (mm && h->boot && h->core.link == AC_CONNECTED) {
  char id[33];
  if (ub_aud_disc_known(a) && ub_aud_disc_id(a,id)) ub_aud_set_inject(a,1);
 }
}

static void audio_finish(struct ub_bdv_audio *a) {
 pthread_mutex_lock(&a->mtx);
 ub_ah_changed(&a->host);
 ub_ah_unkey(&a->host);   /* the hooks' word, the disc lock included, never outlives its one writer */
 if (!a->host.selection && a->ctl_fd >= 0) {
  close(a->ctl_fd);
  a->ctl_fd = -1;
 }
 __atomic_store_n(&a->host.running,AH_STOPPED,__ATOMIC_RELEASE);
 pthread_mutex_unlock(&a->mtx);
#ifdef UB_AH_EXIT
 UB_AH_EXIT();
#endif
}


static void *audio_loop(void *arg) {
 struct ub_bdv_audio *a = arg;
 struct ub_bus_client bus;
 struct ub_bus_client_cfg cfg = {.role=UB_BUS_ROLE_BDV,.server_role=UB_BUS_ROLE_ENGAGE,
                                 .service=UB_BUS_SVC_ENGAGE,.topics=UB_ENGAGE_SUB_AUDIO};
 uint32_t pid = (uint32_t)getpid();
 uint64_t birth = 0, server = 0;
 uint8_t expected = AH_STARTING;
 if (!__atomic_compare_exchange_n(&a->host.running,&expected,AH_RUNNING,0,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE) ||
     ub_bus_proc_birth(pid,&birth) || ub_bus_client_open(&bus,&cfg)) {
  audio_finish(a);
  return NULL;
 }
 while (ub_ah_running(&a->host)) {
  uint64_t count, us;
  while (read(a->ctl_fd,&count,sizeof count)<0 && errno == EINTR) {}
  ub_bus_client_tick(&bus);
  struct ub_bus_client_event ev;
  for (unsigned i=0; i<32 && ub_bus_client_next(&bus,&ev); i++) {
   server = audio_receive(a,&ev,pid,birth,server);
  }
  if (!ub_ah_running(&a->host) || ub_payload_now_us(&us)) break;
  struct ub_ai_scope scope = {.boot=a->host.boot,.pid=pid,.birth=birth,.media=a->host.media};
  if (a->host.selection) {
   update_disc(a);
   if (server && scope.boot && a->host.core.link == AC_CONNECTED) audio_load(a,scope,server);
  }
  ub_ah_pass(a,us,0);
  if (a->host.selection) { audio_report(&a->host,&bus,scope); prot_report(a,&bus,scope,(int64_t)us); }
#ifdef UB_AH_AFTER_PASS
  UB_AH_AFTER_PASS();
#endif
  struct ub_bus_watch w;
  struct pollfd fds[2] = {{a->ctl_fd,POLLIN,0}};
  unsigned watch = ub_bus_client_watch(&bus,&w,1);
  if (watch) fds[1] = (struct pollfd){w.fd,w.events,0};
  uint64_t due = ub_bus_client_deadline(&bus), now;
  if (ub_payload_now_ms(&now)) break;
  uint64_t wait = due <= now ? 0 : due-now;
  uint32_t cap = a->host.selection || a->host.core.live ? 50 : 1000;
  if (a->host.core.life.binding && a->host.next_sample > (int64_t)us) {
   uint64_t next = ub_clip_div(a->host.next_sample+999,1000,0);
   if (next <= now) cap = 1;
   else if (next-now < cap) cap = (uint32_t)(next-now);
  }
  int n = poll(fds,watch ? 2 : 1,(int)(wait < cap ? wait : cap));
  if (n < 0 && errno != EINTR) break;
  if (n > 0 && watch && fds[1].revents) ub_bus_client_dispatch(&bus,w.fd,fds[1].revents);
 }
 ub_bus_client_close(&bus);
 audio_finish(a);
 return NULL;
}

int ub_bdv_audio_selected(void) {
 /* The PCE binding of a build every audio hook and binding is verified for: 1.82 0x89e594, 1.85 0x89e684 (same
  * code, data +0xf0). A variant added later for another build selects nothing until it is verified too. */
 uintptr_t b = (uintptr_t)ub_precision_pce_state;
 return b == 0x89e594u || b == 0x89e684u;
}

/* Once from the resident precision thread's startup, outside hook stacks.
 * Publish the immutable mode before the first ready flag. */
int ub_bdv_audio_start(void) {
 struct ub_bdv_audio *a = ub_bdv_audio();
 pthread_t thread;
 uint8_t expected = AH_NEW;
 if (!__atomic_compare_exchange_n(&a->host.running,&expected,AH_STARTING,0,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE))
  return -1;
 a->host.selection = ub_bdv_audio_selected();
 if (ub_bdv_audio_init() || ub_payload_thread_start(&thread,audio_loop,a)) {
  audio_finish(a);
  ub_log_line("bdv","audio observer unavailable");
  return -1;
 }
 (void)pthread_detach(thread);
 return 0;
}

/* Terminal for this payload. MM Close only retires a playback, allowing
 * the resident observer to see subsequent loads. No join in a callback. */
void ub_bdv_audio_stop(void) {
 struct ub_bdv_audio *a = ub_bdv_audio();
 pthread_mutex_lock(&a->mtx);
 uint8_t state = __atomic_load_n(&a->host.running,__ATOMIC_ACQUIRE);
 if (state == AH_STARTING || state == AH_RUNNING) {
  state = __atomic_exchange_n(&a->host.running,AH_STOPPING,__ATOMIC_ACQ_REL);
  ub_ah_changed(&a->host);
  if (state == AH_RUNNING) ub_aud_wake(a->ctl_fd);
 }
 pthread_mutex_unlock(&a->mtx);
}
