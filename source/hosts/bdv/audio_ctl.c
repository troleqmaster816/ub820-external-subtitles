/* Audio controller transitions. Nothing here opens a lane or calls a player API. */
#include "hosts/bdv/audio_ctl.h"
#include "features/audio/clip/geometry.h"
#include <string.h>

#define SECOND INT64_C(1000000)
#define GRACE_US 3500000
#define FRESH_US 250000
static int valid_time(int64_t t) { return t >= 0 && t <= INT64_MAX - 1800*SECOND; }

static void revoke(struct ub_ac *c) {
 if (c->serial == UINT32_MAX) c->exhausted = 1;
 else c->serial++;
}

static int same_life(const struct ub_ac_life *a, const struct ub_ac_life *b) {
 return a->epoch == b->epoch && a->mm == b->mm && a->stream == b->stream &&
        a->binding == b->binding && a->start == b->start && a->serving == b->serving &&
        a->allocation == b->allocation && a->gate == b->gate && a->observation == b->observation;
}

static struct ub_ac_plan *binding(struct ub_ac *c, uint32_t id) {
 for (unsigned i = 0; id && i < 2; i++) if (c->bound[i].binding == id) return &c->bound[i];
 return NULL;
}


void ub_ac_finish(struct ub_ac *c, enum ub_ac_outcome verdict) {
 struct ub_ac_attempt *a = &c->a;
 if (!a->id) return;
 revoke(c);
 c->terminal = (struct ub_ac_receipt){.outcome=verdict,.action=a->action,.attempt=a->id,
                                     .epoch=c->load.epoch,.stream=a->stream,.binding=a->binding};
 *a = (struct ub_ac_attempt){0};
}

int ub_ac_take(struct ub_ac *c, struct ub_ac_receipt *out) {
 struct ub_ac_receipt *r = c->stalled.outcome ? &c->stalled : &c->terminal;
 if (!r->outcome) return 0;
 *out = *r;
 *r = (struct ub_ac_receipt){0};
 return 1;
}

void ub_ac_link(struct ub_ac *c, enum ub_ac_link link) {
 revoke(c);
 if (c->link == AC_GONE) return;
 c->link = link;
 if (link == AC_GONE && !c->a.claim) ub_ac_finish(c,AC_SUPERSEDED);
}

int ub_ac_load(struct ub_ac *c, const struct ub_ac_load *l) {
 if (l && (!l->epoch || l->epoch <= c->load.epoch || !l->mm || l->mm == UINT32_MAX ||
           !l->discs || l->discs > 30 || !l->engage_birth || !l->h.boot || !l->h.load ||
           !l->h.birth || !l->h.pid)) return 0;
 ub_ac_finish(c,AC_SUPERSEDED);
 revoke(c);
 *c = (struct ub_ac){.load=l ? *l : c->load,.serial=c->serial,.attempts=c->attempts,
                     .stalled=c->stalled,.terminal=c->terminal,.live=l!=NULL,.exhausted=c->exhausted};
 return 1;
}

static int outgoing(const struct ub_ac *c) {
 const struct ub_ac_view *v = &c->view;
 return c->live && v->announced && v->announced == v->last && v->start &&
        v->last == c->life.stream && v->start == c->life.start &&
        (!c->life.binding || (c->life.allocation && c->life.gate && c->life.gate == v->gate));
}

/* A missing interval destroys its evidence but cannot restart or shorten
 * the exclusion for an actual decoder restart. Keep the last title record id across gaps so
 * recovery cannot sample the same record as a new baseline. */
static void reset_progress(struct ub_ac *c, int64_t at, int restart) {
 struct ub_ac_progress *p = &c->progress;
 revoke(c);
 *p = (struct ub_ac_progress){.in_trick=p->in_trick,.arm=restart ? at+GRACE_US : p->arm,.record=restart ? 0 : p->record,
                             .resume_pending=!restart && p->resume_pending,
                             .moves=p->moves,.copies=p->copies};
}

void ub_ac_restart(struct ub_ac *c, uint32_t allocation, uint32_t gate) {
 reset_progress(c,c->view.now,1);
 if (!c->life.binding) return;
 if (++c->life.observation == 0) c->exhausted = 1;
 c->life.gate = gate;
 c->life.allocation = allocation;
 c->fed = 0;
}

void ub_ac_failure(struct ub_ac *c, uint32_t epoch, uint32_t id, enum ub_ac_cause cause) {
 struct ub_ac_plan *p = binding(c,id);
 if (!p || epoch != c->load.epoch || !cause) return;
 revoke(c);
 p->eligible = 0;
 if (!p->cause) p->cause = cause;
 if (!c->a.claim && c->a.binding == id) ub_ac_finish(c,AC_FAILED_START);
}

static void stall(struct ub_ac *c) {
 struct ub_ac_plan *p = binding(c,c->life.binding);
 revoke(c);
 c->progress.signal = 0;
 c->silent = p->binding;
 c->stalled = (struct ub_ac_receipt){.binding=p->binding,.epoch=c->life.epoch,.outcome=AC_STALLED,.cause=p->cause};
}

int ub_ac_normal_rate(uint32_t ticks, int64_t elapsed_us) {
 if (!ticks || ticks > 90000 || elapsed_us < 1000 || elapsed_us > 2*SECOND) return 0;
 int64_t scaled = INT64_C(4000)*ticks;
 return 135*elapsed_us <= scaled && scaled <= 216*elapsed_us;
}

void ub_ac_sample(struct ub_ac *c, const struct ub_ac_sample *s) {
 struct ub_ac_progress *p = &c->progress;
 if (!s->life.binding || !same_life(&s->life,&c->life) || !binding(c,s->life.binding) ||
     !valid_time(s->at) || s->at != c->view.now || !outgoing(c)) return;
 if (s->copied) p->copies++;
 if (s->restart || !s->valid || !c->view.clock_valid || !s->play || !c->view.play || s->trick || !s->record) {
  reset_progress(c,s->at,s->restart);
  /* A hole cannot establish or cancel a pause. Start grace on return
   * to normal decoding, even when the observed play bit stayed high. */
  if (s->valid && !s->play) {
   p->in_trick = 0;
   p->resume_pending = 1;
  } else if (s->valid && s->trick) p->in_trick = 1;
  return;
 }
 if (p->resume_pending || (p->last && s->at-p->last > FRESH_US)) reset_progress(c,s->at,p->resume_pending);
 p->last = s->at;
 uint32_t pts = s->pts & 0xfffffff0u;
 if (!p->baseline) {
  if (s->record == p->record) return;
  p->baseline = 1;
  p->pts = pts;
  p->clock_at = s->at;
  p->record = s->record;
  p->title = s->title;
  return;
 }
 uint32_t delta = pts-p->pts;
 int64_t dw = s->at-p->clock_at;
 if (dw > 2*SECOND || delta > 90000) {
  reset_progress(c,s->at,0);
  return;
 }
 p->pts = pts;
 if (delta) {
  p->flat_us = 0;
  p->flat_ticks = 0;
  p->moved = p->signal = 1;
  p->arm = 0;   /* this start has sounded: the grace is over, and the end of trick play gives no new one */
  if (p->moves == UINT32_MAX) { c->exhausted = 1; revoke(c); return; }
  p->moves++;
  p->advanced_at = s->at;
 }
 if (s->record == p->record) return;
 uint32_t dt = s->title-p->title;
 /* Only consecutive normal pairs can end trick play. A stale title
  * record or a hole in the decoder samples supplies no speed evidence. */
 if (!ub_ac_normal_rate(dt,dw)) {
  reset_progress(c,s->at,0);
  if (!dt) return;
  p->in_trick = p->baseline = 1;
  p->last = p->clock_at = s->at;
  p->record = s->record;
  p->title = s->title;
  p->pts = pts;
  return;
 }
 if (p->in_trick && ++p->normal_streak == 2) {
  p->in_trick = p->normal_streak = 0;
  if (p->arm) p->arm = s->at+GRACE_US;
 }
 /* Grace excludes only flat intervals. Positive motion can authorize
  * a pending departure as soon as the title confirms normal playback. */
 int charge = !p->in_trick && p->clock_at >= p->arm && !p->moved;
 p->confirmed = !p->in_trick;
 p->record = s->record;
 p->title = s->title;
 p->clock_at = s->at;
 if (charge) { p->flat_ticks += dt; p->flat_us += dw; }
 p->moved = 0;
 if (!c->silent && (p->flat_ticks >= 135000 || p->flat_us >= 8*SECOND)) stall(c);   /* once for each start */
}
void ub_ac_observe(struct ub_ac *c, const struct ub_ac_view *v) {
 /* With no authoritative load the clocks are still observable, but
  * neither an intent nor a serving lifecycle can be admitted. */
 if (!c->live) {
  if (valid_time(v->now) && v->now >= c->view.now) c->view = *v;
  return;
 }
 if (v->epoch != c->load.epoch || v->mm != c->load.mm) return;
 revoke(c);
 if (v->now < c->view.now || !valid_time(v->now)) {
  c->exhausted = 1;
  ub_ac_finish(c,AC_REFUSED);
  return;
 }
 /* Serving START and decoder reopen have their own positive edges. */
 if (v->seek || !v->play) c->progress.in_trick = 0;
 if (v->seek || (v->play && !c->view.play)) reset_progress(c,v->now,1);
 else if (!v->play || !v->clock_valid || v->gate != c->view.gate || v->announced != c->view.announced ||
          v->last != c->view.last || v->start != c->view.start ||
          (c->progress.last && v->now-c->progress.last > FRESH_US))
  reset_progress(c,v->now,0);
 if (v->seek) {
  c->fed = 0;
  if (c->life.binding && ++c->life.observation == 0) c->exhausted = 1;
 }
 c->view = *v;
 /* A hole leaves the last serving serial intact. Serials never wrap
  * while enabled, so even a reopen followed by a secondary call is
  * newer than the old life. A secondary-only change already revoked
  * the evidence above and needs neither fresh grace nor another feed. */
 if (c->life.binding && c->life.gate && v->gate > c->life.gate &&
     v->primary_epoch && v->primary_epoch <= v->gate) {
  if (v->primary_epoch > c->life.gate) ub_ac_restart(c,c->life.allocation,v->gate);
  else c->life.gate = v->gate;
 }
}
/* Return intent follows the binding. The grant belongs to one precise
 * observation of it, including START, allocation and decoder generation. */
static void depart(struct ub_ac *c) {
 c->a.from = c->life;
 c->a.baseline = c->progress.moves;
}
/* A pending pick follows the unbound stream stock started. Pressing AUDIO to switch between disc
 * tracks while Preparing leaves the pick pending because ub_ac_key marks no departure. */
static int follows(const struct ub_ac *c, uint32_t id) { return c->a.action == AC_PICK && !id; }
void ub_ac_getter(struct ub_ac *c, uint32_t epoch, uint32_t stream, uint32_t id, uint32_t start) {
 if (!c->live || c->load.epoch != epoch || !start || !stream) return;
 revoke(c);
 struct ub_ac_attempt *a = &c->a;
 c->view.last = stream;
 c->view.start = start;
 c->getter_binding = id;
 /* any stream stock started with nothing of ours bound is a life: a disc stream, or a reserve stock restored */
 if (!id) {
  c->life = (struct ub_ac_life){.epoch=epoch,.mm=c->load.mm,.stream=stream,.start=start};
  c->fed = c->silent = 0;
 }
 if (a->id && !a->claim && a->from.stream != stream && stream != a->stream) {
  if (follows(c,id)) depart(c);
  else ub_ac_finish(c,AC_SUPERSEDED);
 }
}

void ub_ac_start(struct ub_ac *c, const struct ub_ac_life *l, uint32_t part, int serving) {
 struct ub_ac_plan *p = binding(c,l->binding);
 if (!c->live || !serving || !p || l->epoch != c->load.epoch || l->mm != c->load.mm ||
     l->stream != c->load.discs+1+(unsigned)(p-c->bound) || l->binding != c->getter_binding ||
     !l->start || l->start != c->view.start || l->stream != c->view.last || !l->allocation ||
     !l->gate || l->gate != c->view.gate || !l->observation || l->serving <= c->last_serving) return;
 revoke(c);
 c->silent = 0;   /* of another track, or of this one after a jump */
 c->last_serving = l->serving;
 c->life = *l;
 reset_progress(c,c->view.now,1);
 c->fed = 0;
 (void)part;
}

int ub_ac_offer(struct ub_ac *c, enum ub_ac_action action, uint32_t back, uint32_t rev) {
 if (!c->live || c->exhausted || c->attempts == UINT32_MAX || c->a.id ||
     c->terminal.outcome || !back || back > c->load.discs || !outgoing(c)) return 0;
 revoke(c);
 c->a = (struct ub_ac_attempt){.id=++c->attempts,.action=action,.revision=rev,
                              .stage=action == AC_PICK ? AC_POSITION : AC_SELECT,
                              .stream=action == AC_PICK ? 0 : back};
 depart(c);
 return 1;
}

/* A pick whose file is still being scanned leaves our reserve first: one select to the disc track, then the same
 * attempt goes on from there, as a first pick does. */
int ub_ac_bridge(struct ub_ac *c, uint32_t back) {
 struct ub_ac_attempt *a = &c->a;
 if (!a->id || a->action != AC_PICK || a->stage != AC_POSITION || a->claim || !back || back > c->load.discs ||
     c->life.stream <= c->load.discs || !outgoing(c)) return 0;
 revoke(c);
 a->stage = AC_SELECT;
 a->stream = back;
 a->bridge = 1;
 depart(c);
 return 1;
}
/* The disc plays, on the track asked for or on one stock went to by itself: the pick is as after a first pick. */
int ub_ac_land(struct ub_ac *c) {
 struct ub_ac_attempt *a = &c->a;
 if (!a->bridge || c->life.binding || !c->life.stream || c->life.stream > c->load.discs) return 0;
 revoke(c);
 a->bridge = a->claim = 0;
 a->stage = AC_POSITION;
 a->stream = 0;
 depart(c);
 return 1;
}

static int progress_ok(const struct ub_ac *c, int64_t now) {
 const struct ub_ac_progress *p = &c->progress;
 if (!p->confirmed || !c->view.play || !c->view.clock_valid || now < p->clock_at || now-p->clock_at > 2*SECOND) return 0;
 return c->silent ||   /* nothing to wait for: it may be left at confirmed normal speed */
        (p->signal && p->moves > c->a.baseline && now >= p->advanced_at && now-p->advanced_at <= FRESH_US);
}

static int authorized(const struct ub_ac *c, int64_t now) {
 const struct ub_ac_attempt *a = &c->a;
 if (!outgoing(c) || c->exhausted || c->view.wedged ||
     (a->action == AC_PICK && c->link != AC_CONNECTED) || !same_life(&a->from,&c->life) || a->claim) return 0;
 /* a return needs no engage; nothing is selected while stock is paused (a select it defers there makes Play a full
  * restart that opens the reserve before its getter START: 0xf5898, 0x1142fc); from our bound reserve only while it
  * moves */
 return c->life.binding ? progress_ok(c,now) : c->view.play;
}

struct ub_ac_effect ub_ac_poll(struct ub_ac *c) {
 revoke(c);
 struct ub_ac_attempt *a = &c->a;
 struct ub_ac_effect e = {.serial=c->serial};
 if (!c->live || c->exhausted || c->terminal.outcome || c->stalled.outcome || a->claim) return e;
 struct ub_ac_plan *p = binding(c,c->life.binding);
 if (!a->id && p && !p->return_sent &&   /* also without engage: a return needs none */
     (p->cause || (p->end && c->view.play && c->view.clock_valid && c->view.x >= p->end)))
  ub_ac_offer(c,p->cause ? AC_RESTORE : AC_END,p->back,c->revision);
 if (!a->id) return e;
 if (a->action != AC_PICK && !c->view.refused && outgoing(c) && !c->life.binding && c->life.stream <= c->load.discs) {
  a->stream = c->life.stream;
  ub_ac_finish(c,AC_OK);
  return e;
 }
 if (c->view.wedged) {
  ub_ac_finish(c,AC_WEDGED);
  return e;
 }
 if (ub_ac_land(c)) return e;   /* stock went to a disc track before the select was sent: none is needed */
 if (!same_life(&a->from,&c->life)) {
  if (a->from.epoch == c->life.epoch && a->from.mm == c->life.mm &&
      a->from.stream == c->life.stream && a->from.binding == c->life.binding) depart(c);
  else ub_ac_finish(c,AC_SUPERSEDED);
  return e;
 }
 e.serial = c->serial;
 e.attempt = a->id;
 if (a->stage == AC_POSITION && c->view.idle && c->view.play && outgoing(c) && c->link == AC_CONNECTED) {
  for (unsigned i=0; i<2; i++) {
   uint32_t stream = c->load.discs+1+i;
   if (!(c->view.guarded & (1u<<i)) && stream != c->life.stream) {
    e.op = AC_BIND;
    e.stream = stream;
    e.binding = a->id;
    break;
   }
  }
 } else if (a->stage == AC_SELECT && authorized(c,c->view.now)) {
  e.op = AC_SELECT;
  e.stream = a->stream;
  e.binding = a->binding;
  e.grant = (struct ub_ac_grant){.from=a->from,.serial=c->serial,.attempt=a->id,.revision=a->revision,
                .destination=a->stream,.binding=a->binding,.eligible=a->binding,
                .until=c->view.now+FRESH_US+1,.moved_at=c->progress.advanced_at,.clock_at=c->progress.clock_at};
 }
 return e;
}

int ub_ac_permitted(struct ub_ac *c, const struct ub_ac_grant *g, const struct ub_ac_life *actual,
                    int64_t now) {
 const struct ub_ac_attempt *a = &c->a;
 if (!valid_time(now) || now < c->view.now || now >= g->until || !g->serial ||
     g->serial != c->serial || !g->attempt || g->attempt != a->id || g->revision != a->revision ||
     g->destination != a->stream || g->binding != a->binding || g->eligible != a->binding ||
     !actual->mm || !same_life(actual,&g->from) || !same_life(&g->from,&c->life) ||
     a->stage != AC_SELECT || !authorized(c,now)) return 0;
 const struct ub_ac_plan *p = binding(c,a->binding);
 if (a->binding && (!p || !p->eligible)) return 0;
 if (g->from.binding && (g->moved_at != c->progress.advanced_at || g->clock_at != c->progress.clock_at)) return 0;
 return 1;
}

int ub_ac_claim(struct ub_ac *c, const struct ub_ac_grant *g, const struct ub_ac_life *actual,
                int64_t now, int gate_open) {
 if (!gate_open || !ub_ac_permitted(c,g,actual,now)) return 0;
 c->view.now = now;
 revoke(c);
 c->a.claim = 1;
 struct ub_ac_plan *p = binding(c,c->a.from.binding);
 if (p && c->a.action != AC_PICK) p->return_sent = 1;
 return 1;
}

/* Both reserves are hidden from stock's AUDIO walk: a reserve target answers STEP while stock's
 * count is exactly the live load's discs + 2 (otherwise the word is stale and stock decides). */
enum ub_ac_key ub_ac_key(uint64_t word, uint32_t mm, uint32_t event, uint32_t press,
                         uint32_t target, uint32_t current, uint32_t count) {
 uint32_t n = (uint32_t)(word >> 8) & 0xffu, bound = count == n+2 && current >= 1 && current <= count;
 if (!(word & 1) || event != 0x10 || press != 1 || !mm || mm != (uint32_t)(word >> 32)) return AC_FORWARD;
 if (bound && target > n && target <= count && target != current) return AC_STEP;
 return bound && current > n && target >= 1 && target <= n ? AC_MARK : AC_FORWARD;
}
