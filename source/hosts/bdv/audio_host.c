/* Only the controller thread updates the audio state machine. Hook facts have a shorter lifetime, protected
 * by aud_mtx. No stock call, wait or logging while that mutex is held. */
#include "hosts/bdv/audio.h"
#include "hosts/bdv/bdv.h"
#include "platform/log/log.h"
#include <stdio.h>
#include <string.h>

#include "hosts/bdv/audio_io.h"

int ub_ah_queue(struct ub_aud_host *h, const struct ub_ai_topic *t) {
 struct ub_ac *c = &h->core;
 if (!c->live || c->link != AC_CONNECTED || !ub_ai_same_load(&t->h,&c->load.h) ||
     t->h.rev <= h->last_rev || !t->action) return 0;
 if (ub_ai_is_pick(t->action)) {
  struct ub_ufs_media volume;
  ub_ufs_media_get(t->volume,&volume);
  if (!t->size || !t->h.media || !ub_ufs_media_pinned(&volume) ||
      !ub_ufs_exact_path(t->path,t->length)) return 0;
  memcpy(h->path,t->path,t->length);
 } else if (t->action != UB_AI_OFF) return 0;
 h->waiting = *t;
 h->waiting.path = h->path;
 h->last_rev = t->h.rev;
 h->scan = 0;
 h->reason = t->action == UB_AI_EDIT && c->silent ? UB_AI_STALLED : UB_AI_OK;   /* it starts the silent file again, whoever asked for it */
 if (!h->reason) h->rerun_x = 0;
 h->ack = h->kept = h->choosing = 0;
 if (t->action == UB_AI_OFF) h->mute = 0;   /* Off returns from the muted binding itself */
 h->action = ub_ai_is_pick(t->action) ? AC_PICK : AC_OFF;
 if (!c->a.claim) ub_ac_finish(c,AC_SUPERSEDED);
 return 1;
}

/* A change while ours plays: the serving reserve answers its own format's FILL in place (the reader's
 * no-data path) until the new binding's first serving START. A silent plan's decoder lane closes, so the old
 * child exits on EOF and leaves its place with engage. all: the pick on the way goes silent as well. */
void ub_ah_mute(struct ub_bdv_audio *a, int all) {
 struct ub_aud_host *h = &a->host;
 struct ub_ac *c = &h->core;
 unsigned r = c->life.stream-c->load.discs-1u;
 h->stays = h->unnamed = 0;
 if (!h->selection) return;
 pthread_mutex_lock(&a->mtx);
 for (unsigned i = 0; i < 2; i++) if ((all || i == r) && a->bind[i].plan && h->binding_gen[i] == a->bgen[i]) a->bind[i].plan->muted = 1;
 for (unsigned i = 0; i < UB_AUD_READERS; i++) if (a->rd[i].open) ub_aud_wake(a->rd[i].wake_fd);   /* none waits for a silenced track */
 /* a newer change before the previous one's first file AU mutes the binding that change started;
  * the revision heard and the deadline stay the first change's */
 if (h->mute != c->life.binding && c->life.binding && r < 2 && c->bound[r].binding == c->life.binding &&
     a->bind[r].plan && h->binding_gen[r] == a->bgen[r]) {
  if (!h->mute) h->mute_us = h->mute_at = 0;
  h->mute = c->life.binding;
 }
 pthread_mutex_unlock(&a->mtx);
 ub_aud_wake(a->w.wake_fd);
}
/* The track before the pick can go on when the pick is refused, also while it searches its own index after a jump. */
static int heard(struct ub_bdv_audio *a) {
 const struct ub_aud_host *h = &a->host;
 const struct ub_ac *c = &h->core;
 unsigned r = c->life.stream-c->load.discs-1u;
 if (!c->life.binding || c->silent || h->mute || r >= 2 || c->bound[r].binding != c->life.binding || c->bound[r].cause ||
     (c->bound[r].end && c->view.x >= c->bound[r].end)) return 0;
 pthread_mutex_lock(&a->mtx);
 const struct ub_aud_plan *p = h->binding_gen[r] == a->bgen[r] ? a->bind[r].plan : NULL;
 int plays = p && !p->failed && !p->muted;
 pthread_mutex_unlock(&a->mtx);
 return plays;
}
/* The pick on the way ended without a sound (pick: its revision, 0: it cannot have begun). The track it was to replace goes on under the
 * newest revision when it was never silent and engage can name it, with the reason beside it - or the pick itself, when it plays
 * already. Else that track ends too, for the disc. */
void ub_ah_drop(struct ub_bdv_audio *a, uint32_t pick) {
 struct ub_aud_host *h = &a->host;
 struct ub_ac *c = &h->core;
 if (heard(a) && !h->unnamed) {
  uint32_t *rev = &c->bound[c->life.stream-c->load.discs-1u].revision;
  h->stays |= !pick || *rev != pick;   /* a track kept already may carry the pick's revision */
  *rev = c->revision = h->last_rev;
  h->dirty = 1;
  h->ack = 0;
  return;
 }
 ub_ah_mute(a,1);
 if (!h->ack) ub_ah_unmute(a,1);   /* a late CANCEL waits for engage to restore the previous file */
}
/* A change mute can close the decoder of the outgoing file. Nothing
 * about that file, even reaching its end, should select the disc then. */
static int over(struct ub_bdv_audio *a) {
 const struct ub_aud_host *h = &a->host;
 const struct ub_ac *c = &h->core;
 unsigned r = c->life.stream-c->load.discs-1u;
 if (!c->life.binding || r >= 2 || c->bound[r].binding != c->life.binding || h->mute == c->life.binding) return 0;
 pthread_mutex_lock(&a->mtx);
 const struct ub_aud_plan *p = h->binding_gen[r] == a->bgen[r] ? a->bind[r].plan : NULL;
 int ended = p && (p->failed || c->silent == c->life.binding || (c->bound[r].end && c->view.x >= c->bound[r].end));
 pthread_mutex_unlock(&a->mtx);
 return ended;
}
static unsigned waits(struct ub_bdv_audio *a, unsigned pct) {
 struct ub_aud_host *h = &a->host;
 h->search = pct != 0;
 /* A detour to the disc must be possible before it can own the waiting pick. */
 if (h->core.view.play && h->core.view.clock_valid && over(a) &&
     a->stock->return_to(h->core.load.epoch,ub_ah_back(h)) > 0)
  ub_ac_bridge(&h->core,ub_ah_back(h));
 return h->mute ? 0 : pct;
}
/* Without a successor the mute ends in its binding's failure: the reason is already set and the
 * restore keeps it. */
void ub_ah_unmute(struct ub_bdv_audio *a, int cause) {
 struct ub_aud_host *h = &a->host;
 if (h->mute && cause) { ub_ac_failure(&h->core,h->core.load.epoch,h->mute,AC_SOURCE); h->kept = 1; }
 h->mute = 0;
}

static void release_candidate(struct ub_bdv_audio *a) {
 struct ub_aud_host *h = &a->host;
 if (h->candidate) {
  pthread_mutex_lock(&a->mtx);
  ub_aud_plan_put_locked(a,h->candidate);
  pthread_mutex_unlock(&a->mtx);
  h->candidate = NULL;
 }
}

/* The pending pick's next step. Returns how far the index it waits for is (percent), while something is heard.
 * Release a superseded request even before a long MA scan finishes.
 * The worker owns the in-flight window and reclaims it on its next pass. */
static unsigned prepare(struct ub_bdv_audio *a) {
 struct ub_aud_host *h = &a->host;
 struct ub_ac *c = &h->core;
 unsigned scan = 0;
 h->search = 0;
 if (h->ticket) {
  int why = 0;
  uint8_t digest[32];
  int rc = ub_aud_plan_take(a,h->ticket,c->a.ticket==h->ticket ? &h->candidate : NULL,&why,digest);
  if (!rc) {
   if (c->a.ticket != h->ticket) return 0;
   return waits(a,why);
  }
  if (c->a.ticket != h->ticket) release_candidate(a);
  else if (rc < 0 || !h->candidate || memcmp(digest,h->waiting.digest,32)) {
   h->reason = why == UB_AUD_ADM_TRACK_LIMIT ? UB_AI_TRACK_LIMIT :
               why == UB_AUD_ADM_STICK || why == UB_AUD_ADM_CHANGED ||
               why == UB_AUD_ADM_MISSING ? UB_AI_LOST : UB_AI_FORMAT;
   ub_ac_finish(c,AC_REFUSED);
  } else {
   unsigned expect=h->waiting.action==UB_AI_RECALL ? h->waiting.route : 0, as;
   h->waiting.route=h->candidate->decoded && !h->candidate->coded?1:2;
   h->waiting.objects=h->candidate->objects;
   h->waiting.channels=h->candidate->channels;
   if (ub_ai_adjust(&h->waiting.edit,h->waiting.route==2)) h->reason=UB_AI_SETTING;
   /* A RECALL binds only exactly as remembered (its route is data). PCM that Helper chose for the original is the
    * remembered original. */
   as=h->waiting.objects&UB_AI_AUTO_PCM ? 2 : h->waiting.route;
   if (expect && (expect!=as || h->reason)) { h->reason=UB_AI_SETTING; ub_ac_finish(c,AC_REFUSED); }
  }
  h->ticket = 0;
 }
 if (c->a.stage==AC_POSITION && h->candidate) {
  pthread_mutex_lock(&a->mtx);
  int ready=ub_aud_position(h->candidate,h);
  ub_aud_wake(a->w.wake_fd);   /* its reserve follows the film */
  const struct ub_aud_plan *p=h->candidate;
  unsigned why=p->failed ? UB_AI_LOST : p->res.outrun>=UB_RES_TRIES ? UB_AI_SLOW : p->res.broken ? UB_AI_LOST : UB_AI_ENDED;
  unsigned pct=p->res.waits;
  pthread_mutex_unlock(&a->mtx);
  if (ready<0) {
   h->reason=why;
   ub_ac_finish(c,AC_REFUSED);
  } else if (!ready) {
   c->view.idle=0;
   scan=waits(a,pct);
  }
 }
 if (c->a.stage != AC_POSITION && !c->a.bridge) release_candidate(a);
 uint32_t back = ub_ah_back(h);
 if (!h->action || !back || c->a.id || c->terminal.outcome ||
     (h->action == AC_PICK && c->link != AC_CONNECTED)) return scan;
 if (h->action == AC_PICK && !c->life.binding && a->stock->return_to(c->load.epoch,back) <= 0) return scan;
 if (!ub_ac_offer(c,h->action,back,h->last_rev)) return scan;
 c->revision = h->last_rev;
 h->action = 0;
 if (!(h->rerun_x && h->reason == UB_AI_STALLED)) h->reason = UB_AI_OK;
 if (c->a.action != AC_PICK) return scan;
 struct ub_ai_topic *t = &h->waiting;
 struct ub_aud_want want = {.media_gen=t->h.media,.size=t->size,.path_len=t->length,.sha_known=1};
 want.pcm=t->pcm; want.pick=t->pick; want.token=t->token; want.edit=t->edit;
 want.boot=t->h.boot; want.owner=c->load.engage_birth;
 want.rev=t->h.rev; want.load=t->h.load;
 want.position=c->view.clock_valid ? c->view.x : 0;
 ub_ufs_media_get(t->volume,&want.media);
 memcpy(want.path,t->path,t->length);
 memcpy(want.sha,t->digest,32);
 h->ticket = c->a.ticket = ub_aud_plan_post(a,&want);
 if (!h->ticket) ub_ac_finish(c,AC_REFUSED);
 return scan;
}

struct ub_ai_status ub_ah_status(struct ub_aud_host *h) {
 struct ub_ac *c = &h->core;
 struct ub_ai_status state = {.reason=h->reason};
 unsigned action = h->action ? h->action : c->a.action ? c->a.action : h->mute && h->ack != h->last_rev ? AC_PICK : 0;
 unsigned r = c->life.stream-c->load.discs-1u;
 /* A claimed file owns its decoder before the getter changes. A bridge goes to the disc. */
 int claimed = c->a.claim && c->a.action == AC_PICK && !c->a.bridge;
 if (action) state.pending = action == AC_PICK ? UB_AI_PICK : UB_AI_OFF;
 if (claimed) state.active = c->a.revision;
 else if (r < 2 && c->life.binding && c->bound[r].binding == c->life.binding)
  state.active = c->bound[r].revision;
 if (c->view.wedged || c->view.refused) state.reason = UB_AI_BUSY;
 if (c->a.action == AC_END && h->reason == UB_AI_ENDED) return state;
 if (claimed || c->view.refused || (h->mute && state.active)) return state;
 if (c->a.claim && c->a.action != AC_PICK && !c->life.binding) return state;
 if (!c->live || !c->life.stream || c->life.stream != c->view.announced ||
     c->life.stream != c->view.last || c->life.start != c->view.start) return state;
 if (!c->life.binding && c->life.stream <= c->load.discs) state.actual = UB_AI_DISC;
 else if (state.active && !c->bound[r].cause && c->fed && c->view.serving) state.actual = UB_AI_EXTERNAL;
 return state;
}

/* Called by the serialized owner inside its existing MMEX fence. The
 * reducer cannot change on another stack. Hooks can only revoke the
 * serial. The successful CAS is the last check before the native call. */
int ub_ah_claim(struct ub_bdv_audio *a, uint32_t stream, uint32_t mm, int64_t at) {
 struct ub_aud_host *h = &a->host;
 struct ub_ac_grant *g = &h->grant;
 uint32_t expected = g->serial;
 if (!h->selection || !ub_ah_running(h) || stream != g->destination || !mm || mm != g->from.mm ||
     !ub_ac_permitted(&h->core,g,&h->core.life,at) ||
     a->stock->pce_state() != 6 || (g->from.binding && g->from.gate != ub_bdv_apts_gate())) return 0;
 h->claimed_at = at;
 return __atomic_compare_exchange_n(&h->permit,&expected,0,0,__ATOMIC_SEQ_CST,__ATOMIC_SEQ_CST);
}

int ub_ah_dispatch(struct ub_bdv_audio *a, const struct ub_ac_effect *e) {
 struct ub_aud_host *h = &a->host;
 struct ub_ac *c = &h->core;
 if (!e->op) return 0;
 h->last_op = e->op;
 if (!h->selection) return 0;
 if (e->op == AC_BIND) {
  if (!ub_ah_bind(a,e,h->candidate,c->a.ticket)) return 0;
  release_candidate(a);
  return 1;
 }
 if (e->op != AC_SELECT) return 0;
 const struct ub_ac_grant *g = &e->grant;
 if (!e->stream || e->stream != g->destination || e->serial != g->serial || e->attempt != g->attempt ||
     e->binding != g->binding || !ub_ah_running(h) ||
     !ub_ac_permitted(c,g,&c->life,c->view.now)) return 0;
 uint32_t r = e->stream-c->load.discs-1u;
 if (e->binding && (r >= 2 || !h->binding_gen[r] || h->dispatch_attempt != e->attempt)) return 0;
 if (!e->binding || !g->from.binding) {
  int target = a->stock->return_to(c->load.epoch,ub_ah_back(h));
  if (target < 0) return 0;
  if (!target) {
   if (c->a.action == AC_OFF && c->life.binding && !h->mute) ub_ah_mute(a,0);
   if (c->a.action == AC_END && !h->reason) h->reason = UB_AI_ENDED;
   if (c->a.action == AC_RESTORE && !h->kept && !h->reason && !h->action) h->reason = UB_AI_LOST;
   return 0;
  }
  if (!e->binding && (uint32_t)target != e->stream) {
   if (h->dispatch_attempt) ub_aud_attempt_drop(a,h->native_attempt);
   h->dispatch_attempt = 0;
   ub_ac_retarget(c,(uint32_t)target);
   return 0;
  }
 }
 if (h->dispatch_attempt != e->attempt) {
  uint32_t id = ub_aud_attempt_begin(a,UB_AUD_NONE,0,e->stream-1,UB_AUD_NONE);
  if (!id) return 0;
  h->native_attempt = id;
  h->dispatch_attempt = e->attempt;
 }
 pthread_mutex_lock(&a->mtx);
 int ok = a->cur_epoch == g->from.epoch && !a->closing && !a->wedge.latched &&
          h->observed == h->facts.version && a->att.id == h->native_attempt &&
          a->start_seq == g->from.start && h->facts.announced == g->from.stream &&
          (!e->binding || (a->bgen[r] == h->binding_gen[r] && a->bind[r].plan && !a->bind[r].plan->failed));
 if (ok && e->binding) {
  int ready=ub_aud_position(a->bind[r].plan,h);
  if (!ready) { ub_aud_wake(a->w.wake_fd); pthread_mutex_unlock(&a->mtx); return 0; }
  ok=ready>0;
 }
 /* A disc start can invalidate this observation between poll and dispatch. The
  * next pass will have a new source. A failed plan or a replacement is terminal. */
 int follow = !ok && e->binding && !g->from.binding && !a->closing && !a->wedge.latched &&
              a->cur_epoch == g->from.epoch && a->att.id == h->native_attempt &&
              a->bgen[r] == h->binding_gen[r] && a->bind[r].plan && !a->bind[r].plan->failed &&
              h->observed != h->facts.version;
 if (ok) {
  h->grant = *g;
  __atomic_store_n(&h->permit,g->serial,__ATOMIC_SEQ_CST);
 }
 pthread_mutex_unlock(&a->mtx);
 if (follow) return 0;
 int result = ok ? ub_aud_select(a,h->native_attempt) : UB_AUD_SEL_ENDED;
 __atomic_store_n(&h->permit,0,__ATOMIC_SEQ_CST);
 if (result == UB_AUD_SEL_SPEED) { ub_ac_winding(c); return 0; }
 if (result == UB_AUD_SEL_BUSY) return 0;
 if (result != UB_AUD_SEL_DONE) {
  ub_aud_attempt_drop(a,h->native_attempt);
  h->dispatch_attempt = 0;
  if (e->binding) ub_ac_finish(c,AC_REFUSED);
  return 0;
 }
 /* the explicit record that a Helper select reached stock: once per select, never for stock's or the viewer's own;
  * play is stock's play state Helper read for it (pce_state()==6) */
 ub_log_line("bdv","audio select stream=%u attempt=%u from=%u binding=%u play=%u",e->stream,e->attempt,g->from.stream,
             g->from.binding,c->view.play);
 int done = ub_ac_claim(c,g,&c->life,h->claimed_at,1);
 if (done && e->binding) ub_ah_mute(a,0);   /* the change itself: ours is silent until the new file's first sound */
 return done;
}

static uint32_t binding_id(struct ub_bdv_audio *a, uint32_t stream) {
 struct ub_aud_host *h = &a->host;
 uint32_t r = stream-h->core.load.discs-1u;
 return r < 2 && a->bind[r].plan && h->binding_gen[r] == a->bgen[r] ? h->core.bound[r].binding : 0;
}

/* A pass reads the clock before it takes aud_mtx, so its record can be older than the mark a getter set meanwhile. */
static int newer(uint32_t record, uint32_t mark) {
 return record && (!mark || (int32_t)(record-mark) > 0);
}

/* The viewer's AUDIO also ends a pick that engage has announced (ack) and still checks. */
static void departed(struct ub_aud_host *h) {
 h->reason = UB_AI_DEPARTED;
 h->dirty = 1;
 if (h->ack > h->last_rev) h->last_rev = h->ack;
 h->ack = h->choosing = 0;
 if (h->action == AC_PICK) h->action = 0;
 if (!h->core.a.claim && h->core.a.action == AC_PICK) ub_ac_finish(&h->core,AC_SUPERSEDED);
}

/* aud_mtx held. Consume only actual getter and serving START edges.
 * A boundary prefetch or an allocation alone cannot create a lifecycle. */
static void observe(struct ub_bdv_audio *a, struct ub_ac_view *v) {
 struct ub_aud_host *h = &a->host;
 struct ub_aud_facts *f = &h->facts;
 struct ub_ac *c = &h->core;
 v->announced = f->announced;
 v->last = a->last_start_index+1u;
 v->start = a->start_seq;
 v->wedged = a->wedge.latched;
 v->refused = (uint8_t)__atomic_load_n(&f->refused,__ATOMIC_ACQUIRE);
 /* A cancel alone is a measurement hole. A later serving START is the
  * positive restart edge, including the first one after a seek. */
 if (h->discontinuity != f->discontinuity) v->clock_valid = 0;
 h->discontinuity = f->discontinuity;
 /* Only a known place can show a jump. The clock's value can change under the same record number, so compare the value.
  * A step up to a second longer than the time played is no jump. */
 if (v->play) h->film_ran += v->now-c->view.now;
 if (!v->clock_valid || !newer(v->clock_seq,h->old_clock)) h->film_known = 0;
 else if (!h->film_known || v->x != h->film_x) {
  int64_t by = v->x-h->film_x;
  if (!h->film_known || by < 0 || (by-90000)*100 > h->film_ran*9) h->moved++;
  h->film_known = 1; h->film_x = v->x; h->film_ran = 0;
 }
 h->again = 0;
 for (unsigned r=0; r<2; r++) {
  if (a->open_count[r] || a->starting_slot == r || a->pending_target == r) v->guarded |= 1u << r;
  struct ub_aud_plan *p=a->bind[r].plan;
  if (p && c->bound[r].binding && h->binding_gen[r]==a->bgen[r]) {
   if (c->bound[r].binding==c->life.binding) h->again=p->again;
   if (!p->failed && v->clock_valid && p->res.at!=UB_RES_NONE && ub_aud_ran_out(p,v->x)) p->failed=1;   /* heard up to its damage */
   c->bound[r].end=h->mute == c->bound[r].binding ? 0 : ub_aud_end(p);
   /* A file taken back between its select and its START begins silent. The change's silence and its deadline are this binding's then. */
   if (h->mute && p->muted && c->bound[r].binding==c->life.binding) h->mute=c->life.binding;
   /* silenced for good unless a change is on its way from it: a change that ended leaves no track silent for ever */
   if ((p->failed || p->muted) && h->mute != c->bound[r].binding) {
    if (p->muted && c->bound[r].binding == c->life.binding) h->kept = 1;   /* the change that ended has said why, or needs no reason */
    if (!c->bound[r].cause) ub_ac_failure(c,v->epoch,c->bound[r].binding,AC_SOURCE);
   }
  }
 }
 for (unsigned i=0; i<UB_AUD_READERS; i++) {
  const struct ub_aud_reader *rd = a->rd+i;
  if (!rd->open) continue;
  v->reading = 1;
  v->in_flight |= rd->h6 != UB_AUD_H6_IDLE;
  if (rd->serve && rd->load == a->cur && rd->gen == a->bgen[rd->r] &&
      rd->r+c->load.discs+1u == v->last && rd->plan) v->serving = 1;
 }
 ub_ac_observe(c,v);
 uint32_t binding = binding_id(a,v->last);
 if (h->getter != f->getter) {
  h->getter = f->getter;
  ub_ac_getter(c,v->epoch,v->last,binding,v->start);
  /* A viewer can leave after PB took the reserve but before its first
   * file unit. Record that departure even if the pick has settled. */
  if (!h->external && v->last <= c->load.discs &&
      __atomic_load_n(&h->mark,__ATOMIC_ACQUIRE) == c->load.epoch) {
   __atomic_store_n(&h->mark,0,__ATOMIC_RELEASE);
   departed(h);
  }
 }
 if (v->last && v->last == v->announced && v->last <= c->load.discs) h->back = v->last;
 if (binding && f->stream == v->last && f->start == v->start && f->allocation == a->alloc_gen &&
     f->gen == a->bgen[v->last-c->load.discs-1] && v->gate && f->serving != h->serving) {
  struct ub_ac_life life = {v->epoch,v->mm,v->last,binding,v->start,f->serving,a->alloc_gen,v->gate,1};
  ub_ac_start(c,&life,f->part,v->serving);
  if (c->life.serving == f->serving) {
   h->serving = f->serving;
   h->fed = h->copied = h->raises = 0; h->film_known = 0;
   if (newer(v->clock_seq,h->old_clock)) h->old_clock = v->clock_seq;
  }
 }
 if (c->life.binding && v->gate && c->life.allocation != a->alloc_gen)
  ub_ac_restart(c,a->alloc_gen,v->gate);
 if (binding && binding == c->life.binding && h->serving == f->serving &&
     f->allocation == a->alloc_gen && f->start == v->start && f->fed && f->fed != h->fed) {
  c->fed = 1;
  h->fed = f->fed;
  if (h->mute != c->life.binding) h->mute = 0;   /* the new binding's first file AU */
  if (h->reason == UB_AI_STALLED && !c->silent) h->reason = h->kept = 0;
 }
 /* A track that neither plays nor is on its way gives its memory and its decoder back, however its change ended. */
 for (unsigned r=0; r<2; r++) {
  struct ub_aud_plan *p = a->bind[r].plan;
  uint32_t stream = c->load.discs+1u+r;
  if (!p || p->muted || h->binding_gen[r] != a->bgen[r] || stream == c->life.stream || stream == v->last ||
      stream == v->announced || (c->a.id && stream == c->a.stream)) continue;
  p->muted = 1;
  ub_aud_wake(a->w.wake_fd);
 }
 h->observed = f->version;
}

/* Compare the eight fields selected by ub_ah_pass. A new title clock
 * record (f3 in the log) alone does not warrant another line. */
static int idle_changed(struct ub_ah_idle_line *line, const uint32_t fields[8]) {
 if (line->seen && !memcmp(line->fields,fields,sizeof line->fields)) return 0;
 memcpy(line->fields,fields,sizeof line->fields);
 line->seen = 1;
 return 1;
}

__attribute__((weak)) void ub_bdv_title_tap(int64_t at, uint32_t clock45, uint32_t seq, int valid, int play) {
 (void)at; (void)clock45; (void)seq; (void)valid; (void)play;
}
/* 45 kHz to ms without a division, which payload code has none of: 2^32 / 45, rounded up. */
static int ms45(uint32_t d) { return (int)(((int64_t)(int32_t)d*95443718) >> 32); }
/* The end of each of those lines: what the time since the line before took. Counting begins anew. */
static void tally_line(struct ub_bdv_audio *a, const char *what, uint32_t binding, const char *more) {
 struct ub_aud_host *h = &a->host;
 struct ub_aud_tally *y = &h->tally;
 struct ub_aud_cost c;
 uint32_t t = (uint32_t)a->stock->now_ms();
 ub_aud_io_cost(a,&c);
 ub_log_line("bdv","audio %s binding=%u%s least=%d read=%u cpu=%d ready=%d disk=%d of=%u rings=%u decoders=%u",what,binding,more,(int)y->least,
             __atomic_exchange_n(&h->read_ms,0,__ATOMIC_RELAXED),c.cpu,c.ready,c.disk,t-y->since,y->rings,y->lanes);
 y->least = UB_AUD_NONE; y->since = t; y->rings = y->lanes = 0;
}
/* A START of ours whose line was written is over: another one, or no track of ours. */
static void tally_turn(struct ub_bdv_audio *a, uint32_t start, uint32_t binding) {
 struct ub_aud_tally *y = &a->host.tally;
 uint32_t use = __atomic_load_n(&a->host.use,__ATOMIC_RELAXED);
 if (y->start != start || y->binding != binding) {
  if (y->told) tally_line(a,"end",y->binding,"");
  *y = (struct ub_aud_tally){.start=start,.binding=binding,.least=UB_AUD_NONE,.since=(uint32_t)a->stock->now_ms()};
  if (binding) {                           /* counted from here on: what the preparation took is not the cost of playing */
   struct ub_aud_cost before;
   ub_aud_io_cost(a,&before);
   __atomic_store_n(&a->host.read_ms,0,__ATOMIC_RELAXED);
  }
 }
 if (y->rings < use>>8) y->rings = (uint8_t)(use>>8);
 if (y->lanes < (use&255u)) y->lanes = (uint8_t)use;
}
/* aud_mtx held. ms of the playing track's sound in memory from the film's place on; UB_AUD_NONE: its end is there, so more cannot be. */
static uint32_t ahead(const struct ub_bdv_audio *a) {
 const struct ub_ac *c = &a->host.core;
 unsigned r = c->life.stream-c->load.discs-1u;
 const struct ub_aud_plan *p = r < 2 ? a->bind[r].plan : NULL;
 if (!p || !c->view.clock_valid || (p->res.from != UB_RES_NONE && p->res.to >= p->res.count)) return UB_AUD_NONE;
 int64_t left = p->res.from == UB_RES_NONE ? 0 : (int64_t)p->res.to*p->ticks+UB_AUD_SHIFT(p)-c->view.x;
 return left <= 0 ? 0 : (uint32_t)ub_clip_div((uint64_t)left,90,NULL);
}
/* The log of one START of ours, from a sample in PlayItem k: a line 10 s after it or at its first gap, and one when a gap ends.
 * A gap: the decoder is empty in two samples running after sound at normal speed, 1 s or more after a start or a cut. */
static void feed_log(struct ub_bdv_audio *a, const struct ub_ac_sample *s, int normal, uint32_t k, uint32_t in) {
 struct ub_aud_host *h = &a->host;
 struct ub_aud_feed *f = &h->feed, o;
 const uint8_t *entry = ub_aud_bind_pts_entry1;
 pthread_mutex_lock(&a->mtx);
 uint32_t t = (uint32_t)a->stock->now_ms(), cuts = h->facts.getter+h->facts.discontinuity+h->core.life.observation;
 if (cuts != f->cuts) { f->cuts = cuts; f->cut = t; f->heard = 0; }
 if (!normal || h->core.silent) f->heard = 0;
 else if (!s->empty && s->pts != f->pts && t-f->cut >= 1000) f->heard = 1;
 uint32_t left = f->heard ? ahead(a) : UB_AUD_NONE;
 int end = f->dry > 1 && (h->core.silent || (f->heard && !s->empty));   /* not when the viewer ends it */
 if (!f->dry) {                                                         /* a gap's line tells its first sample */
  f->gap = t; f->in = in; f->pts = s->pts; f->film = h->film45; f->fed = f->unit;
  f->limit = entry ? *(volatile const uint32_t *)(entry+0x1c) : 0;
  f->one = entry && *(volatile const uint8_t *)(entry+0x18) == (k & 7u) && f->item == k;   /* all four in one PlayItem, or no line */
 }
 int start = !f->told && (f->dry || h->core.silent || t-f->start >= 10000), say = f->one && (start || end);
 f->dry = !f->heard || !s->empty ? 0 : f->dry ? 2 : 1;
 if (say) f->told = 1;
 o = *f;
 pthread_mutex_unlock(&a->mtx);
 if (left < h->tally.least) h->tally.least = left;
 if (!say) return;
 uint32_t fed = (uint32_t)ub_clip_div((uint64_t)o.fed*UB_CLIP_UNIT45_DEN,UB_CLIP_UNIT45_NUM,0)+(o.in < UB_CLIP_LEAD ? UB_CLIP_LEAD-o.in : 0);
 char more[96];
 snprintf(more,sizeof more," ms=%u pts=%d limit=%d film=%d fed=%d",start ? o.first : t-o.gap,ms45(o.pts-o.in),ms45(o.limit-o.in),ms45(o.film-o.in),ms45(fed));
 tally_line(a,start ? "start" : "gap",s->life.binding,more);
 h->tally.told = 1;
}
/* Stock 1.82 and 1.85, apl_bdv: a stop during play, from the remote or the disc's program, is 11 and then 5 (0x93798, 0xb554c).
 * 0xb64f0 names the error events. 20 never outlasts its command: 0xb554c makes an error state of it before it returns. */
static const char *film_state(unsigned n) {
 static const char *const names[] = {[5]=" stopped", " playing", " paused", " disc still", [11]=" stopping",
                                     [21]=" error", " VFS error", " CPS error", " AWM error"};
 return n<sizeof names/sizeof *names && names[n] ? names[n] : "";
}
void ub_ah_pass(struct ub_bdv_audio *a, int64_t at, int trick) {
 struct ub_aud_host *h = &a->host;
 struct ub_ac *c = &h->core;
 struct ub_ac_view v = {.now=at,.mm=ub_bdv_mm_open_id()};
 if (at < 0 || at > INT64_MAX-1800000000) return;
 ub_bdv_apts_view(&v);
 uint32_t epoch = __atomic_load_n(&a->cur_epoch,__ATOMIC_ACQUIRE);
 unsigned pce = a->stock->pce_state();   /* 6 plays, at any speed; 7 paused; 8 a disc still */
 v.play = pce == 6;
 v.clock_valid = !a->stock->title_clock(&v.clock45,&v.clock_seq) && v.clock_seq;
 v.x = (int64_t)v.clock45*2;
 ub_bdv_title_tap(at,v.clock45,v.clock_seq,v.clock_valid,v.play);
 if (c->live && c->a.stage == AC_POSITION && h->candidate)
  v.idle = a->stock->avl_state() == UB_BDV_AVL_IDLE;
 int report = at >= h->next_log;
 if (report) {
  struct ub_apts_status status;
  h->next_log = at+1000000;
  h->log_budget = 8;
  if (ub_bdv_apts_status(&status) && idle_changed(&h->observe_line,(uint32_t[8]){
      v.mm,v.play,status.generation,status.primary,status.primary_epoch,status.disabled,status.overlaps,status.max_wait_us}))
   ub_log_line("bdv","audio observe mm=%u live=%u play=%u f3=%u gate=%u primary=%x epoch=%u disabled=%u overlaps=%u wait_us=%u",
               v.mm,c->live,v.play,v.clock_seq,status.generation,status.primary,status.primary_epoch,
               status.disabled,status.overlaps,status.max_wait_us);
 }
 pthread_mutex_lock(&a->mtx);
 v.epoch = a->cur_epoch;
 if (a->cur==UB_AUD_NONE || epoch!=v.epoch) epoch=0;
 int live = c->live && v.mm && v.epoch == c->load.epoch && v.mm == c->load.mm && !a->closing;
 if (c->live && (v.epoch != c->load.epoch || (v.mm && v.mm != c->load.mm))) {
  ub_ac_load(c,NULL);
  h->film_known = 0;
  h->action = h->back = h->mute = h->ack = 0;
 }
 if (live) observe(a,&v);
 else {
  v.last = a->last_start_index+1;
  v.start = a->start_seq;
  v.announced = h->facts.announced;
  if (!c->live) ub_ac_observe(c,&v);
 }
 struct ub_ac_life life = c->life;
 if (live && life.binding && v.play && trick) ub_ac_winding(c);
 int sample = live && life.binding && life.binding == binding_id(a,v.announced) &&
              v.announced == v.last && life.stream == v.last && life.start == v.start &&
              life.allocation == a->alloc_gen && at >= h->next_sample;
 uint32_t since = h->feed.start;
 __atomic_store_n(&h->quick,live && h->selection && c->silent,__ATOMIC_RELEASE);
 pthread_mutex_unlock(&a->mtx);
 if (epoch && h->log_epoch==epoch && h->log_pce!=pce)
  ub_log_line("bdv","film state %u%s -> %u%s",h->log_pce,film_state(h->log_pce),pce,film_state(pce));
 h->log_epoch=epoch; h->log_pce=pce;
 tally_turn(a,since,c->life.binding);
 if (sample) {
  struct ub_ac_sample s = ub_bdv_apts_read(life,at,trick);
  h->next_sample = at+50000;
  pthread_mutex_lock(&a->mtx);
  if (h->facts.version != h->observed || v.mm != ub_bdv_mm_open_id() || a->closing) {
   pthread_mutex_unlock(&a->mtx);
   return;
  }
  s.copied = h->copied != h->facts.copied;
  if (s.record != v.clock_seq || s.title != v.clock45 || s.play != v.play) s.valid = 0;
  h->copied = h->facts.copied;
  ub_bdv_apts_publish(c,s);
  /* the PlayItem that holds the film's clock, from the live load: the element being read may already be the next one */
  uint32_t getter = h->facts.getter, cancels = h->facts.discontinuity, from, k = 0;
  const struct ub_aud_load *ld = &a->load[a->cur];
  while (k < ld->n_pi && !(s.title >= ld->seg[k].f && s.title-ld->seg[k].f < ld->seg[k].out-ld->seg[k].in)) k++;
  /* normal play by stock's own flags; a clock newer than the start or the cut, once a block of this start is in stock's buffer */
  int item = s.valid && k < ld->n_pi, normal = s.play && !trick;
  int follow = item && normal && h->film_known && h->facts.copied;
  uint32_t in = item ? ld->seg[k].in : 0;
  if (item) { h->film_tag = k & 7u; h->film45 = in+(uint32_t)(s.title-ld->seg[k].f); }
  pthread_mutex_unlock(&a->mtx);
  if (follow && ub_aud_feed_follows(a,getter,cancels,(uint8_t)h->film_tag,h->film45,&from)) h->raises++;
  if (item) feed_log(a,&s,normal,k,in);
#ifdef UB_AUDIO_DEBUG
  if (report) ub_log_line("bdv","audio sample binding=%u gate=%u valid=%u pts=%u record=%u title=%u",
                          life.binding,life.gate,s.valid,s.pts,s.record,s.title);
#endif
 }
 /* also a refused select of a pick that is back at its position: stock went to the disc by itself */
 if (h->dispatch_attempt && (h->dispatch_attempt != c->a.id || c->a.stage == AC_POSITION)) {
  ub_aud_attempt_drop(a,h->native_attempt);
  h->dispatch_attempt = 0;
 }
 /* A first pick deferred at the cut has no source to leave. Suspend Busy
  * before judging its deadline, even when no grant can be issued this pass. */
 if (h->dispatch_attempt && c->a.binding && !c->a.claim && !c->life.binding &&
     !a->stock->return_to(c->load.epoch,ub_ah_back(h))) {
  pthread_mutex_lock(&a->mtx);
  if (a->att.id == h->native_attempt && a->att.id != a->att.settled && !a->att.returned) {
   a->att.refused = 0;
   a->att.begun_at = a->stock->now_ms();
  }
  pthread_mutex_unlock(&a->mtx);
 }
 struct ub_aud_receipt native;
 uint64_t wake;
 if (a->ready && ub_aud_judge(a,v.announced-1u,&native,&wake) &&
     native.kind == UB_AUD_RCPT_SETTLED && native.id == h->native_attempt &&
     h->dispatch_attempt && h->dispatch_attempt == c->a.id) {
  /* the judge's own outcome of a Helper select (UB_AUD_SETTLE_*: MOVED is stock's move to the announced stream) */
  ub_log_line("bdv","audio native attempt=%u outcome=%u reason=%u announced=%u",c->a.id,native.outcome,native.reason,v.announced);
  int ok = native.outcome == UB_AUD_SETTLE_OK;
  /* A pick that only left for the disc goes on, unless a newer revision is known or the viewer's AUDIO left. */
  if (!ok || c->a.revision != h->last_rev || h->ack || h->reason == UB_AI_DEPARTED || !ub_ac_land(c)) ub_ac_finish(c,ok ? AC_OK : AC_REFUSED);
  h->dispatch_attempt = 0;
 }
 unsigned scan = 0;
 if (live || !c->live) {
  scan = prepare(a);
  struct ub_ac_effect effect = ub_ac_poll(c);
  ub_ah_dispatch(a,&effect);
  if (report && effect.op == AC_NONE && idle_changed(&h->none_line,(uint32_t[8]){
      v.epoch,v.announced,v.last,v.start,life.binding,c->progress.in_trick,v.mm,c->live}))
   ub_log_line("bdv","audio decision=NONE load=%u announced=%u last=%u start=%u bound=%u trick=%u mm=%u live=%u",
               v.epoch,v.announced,v.last,v.start,life.binding,c->progress.in_trick,v.mm,c->live);
 }
 struct ub_ac_receipt receipt;
 while (ub_ac_take(c,&receipt)) {
  if (receipt.outcome == AC_SUPERSEDED && (!c->live || receipt.epoch != c->load.epoch)) continue;
  /* Helper's own return is no departure, unless the viewer's AUDIO went to that very track meanwhile (an Off is theirs anyway) */
  int home = receipt.action != AC_PICK && receipt.outcome == AC_OK;
  if (home) h->mute = 0;
  if (home && receipt.action == AC_OFF) __atomic_store_n(&h->mark,0,__ATOMIC_RELEASE);
  if (home && (receipt.action == AC_OFF || __atomic_load_n(&h->mark,__ATOMIC_ACQUIRE) != c->load.epoch)) h->external = 0;
  /* A queued newer choice supersedes the lost source it replaces. */
  if (receipt.action == AC_PICK && receipt.outcome != AC_OK && !h->action && !h->ack) ub_ah_drop(a,0);
  if (receipt.action == AC_RESTORE) { if (!h->action && !h->kept) h->reason = UB_AI_LOST; h->kept = 0; }
  else if (receipt.action == AC_END && receipt.outcome == AC_OK && !h->action && (!h->reason || h->stays)) h->reason = UB_AI_ENDED;
  else if (receipt.outcome == AC_REFUSED && !h->reason) h->reason = UB_AI_REFUSED;
  else if (receipt.outcome == AC_SUPERSEDED && !h->action && !h->ack && !h->reason) h->reason = UB_AI_REFUSED;
  if (receipt.outcome == AC_STALLED) {
   const uint8_t *limit = ub_aud_bind_pts_entry1;
   int64_t film = c->view.x-h->rerun_x;
   int changes = h->action || h->ack || c->a.id || receipt.cause || (h->mute && h->mute == c->life.binding);   /* that goes on; a lost file's return too, due since this pass */
   /* still muted by the change that began it: this start gave no sound, and engage takes nothing up before one */
   int again = !changes && !h->mute && c->link == AC_CONNECTED && (!h->rerun_x || film >= 60*90000 || film <= -60*90000);
   if (!changes) { h->reason = UB_AI_STALLED; h->kept = 1; }   /* through the return to the disc */
   if (again) h->rerun_x = c->view.x ? c->view.x : 1;
   else if (!changes) ub_ac_failure(c,receipt.epoch,receipt.binding,AC_STALL);
   ub_log_line("bdv","audio STALLED binding=%u flat=%u limit=%u/%u film=%u/%u copy=%x age=%llu raises=%u restart=%d",receipt.binding,c->progress.flat_ticks,
               limit ? limit[0x18] : 0,limit ? *(volatile const uint32_t *)(limit+0x1c) : 0,h->film_tag,h->film45,__atomic_load_n(&h->copy_rc,__ATOMIC_RELAXED),
               (unsigned long long)(a->stock->now_ms()-__atomic_load_n(&h->copy_at,__ATOMIC_RELAXED)),h->raises,again);
  }
  else if (h->log_budget) {
   h->log_budget--;
   ub_log_line("bdv","audio decision=%u action=%u attempt=%u cause=%u",receipt.outcome,receipt.action,receipt.attempt,receipt.cause);
  }
 }
 if (c->silent && h->rerun_x && c->view.x-h->rerun_x >= 180000 && !h->mute && !h->ack && !h->action && !c->a.id)
  ub_ac_failure(c,c->load.epoch,c->silent,AC_STALL);   /* engage has not taken the restart up within 2 s of film: the disc */
 if (h->mute && c->a.action == AC_OFF) h->mute_at = 0;
 else if (h->mute) {   /* 15 s of normal play before the new binding serves: STALLED first, then disc */
  if (h->mute_at && v.play && !trick && !v.seek && c->life.binding == h->mute && !h->search && !h->choosing) h->mute_us += at-h->mute_at;
  h->mute_at = at;
  if (h->mute_us >= 15000000) {
   h->reason = UB_AI_STALLED; h->action = 0;
   if (h->ack > h->last_rev) h->last_rev = h->ack;
   h->ack = 0; h->dirty = 1;
   if (!c->a.claim) ub_ac_finish(c,AC_REFUSED);
   c->a.bridge = 0;
   ub_ah_unmute(a,1);
  }
 }
 unsigned r = c->life.stream-c->load.discs-1u;
 if (!scan && !h->action && c->a.action != AC_PICK && !h->ack && c->life.binding && !h->mute && r < 2 && c->view.clock_valid) {   /* ours after a long jump: silent until its index is there */
  pthread_mutex_lock(&a->mtx);
  if (a->bind[r].plan) scan = a->bind[r].plan->res.waits;
  pthread_mutex_unlock(&a->mtx);
 }
 if (report || !scan) h->scan = (uint8_t)scan;
 struct ub_ai_status s = ub_ah_status(h);
 /* Nothing is left to read or prepare, but no select goes out in a pause, nor off normal speed from ours (authorized), and
  * a new binding is not read then. Without a title clock (a resume in a pause) only the film can make the place known. */
 pthread_mutex_lock(&a->mtx);
 int ready = (!(h->action && c->life.stream) && (c->a.stage != AC_POSITION || !h->film_known)) ||   /* not a change still to be taken up */
             (h->candidate && ub_aud_position(h->candidate,h) > 0);
 pthread_mutex_unlock(&a->mtx);
 h->film = !s.pending || h->ack || h->ticket || !ready ? 0 : pce == 7 ? 1 : c->life.binding && trick ? 2 : 0;
 /* A departure: the confirmed external revision gave way to a disc track by stock's own change.
  * Only the viewer's AUDIO press marks it (the hook); a disc program's own change does not. */
 if (s.actual == UB_AI_EXTERNAL) h->external = s.active;
 else if (s.actual == UB_AI_DISC && h->external && s.pending != UB_AI_OFF) {
  if (__atomic_exchange_n(&h->mark,0,__ATOMIC_ACQ_REL) == c->load.epoch) departed(h);
  h->external = h->mute = 0;
 }
}
