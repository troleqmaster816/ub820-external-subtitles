/* The BDV audio owner. Only its controller thread touches the reducer,
 * the waiting intent and log cursors. Hooks publish scalar evidence under
 * aud_mtx and invalidate the open dispatch word before changing inputs. */
#ifndef UB_BDV_AUDIO_HOST_H
#define UB_BDV_AUDIO_HOST_H
#include "hosts/bdv/audio_apts.h"

struct ub_bdv_audio;
struct ub_aud_plan;
enum ub_ah_state { AH_NEW, AH_RUNNING, AH_STARTING, AH_STOPPING, AH_STOPPED };
struct ub_aud_facts {
 uint32_t announced, getter, serving, part, gen, stream, start, allocation;
 uint32_t copied, fed, discontinuity, version;
 uint32_t refused;                /* 1: Helper ended stock's endless change, until the next start call (atomic: set on the AVL thread) */
};
/* The last START of ours, under aud_mtx, ms, for the log. unit: our data are in stock's buffer up to there, in PlayItem item. From
 * cuts on the controller's part. */
struct ub_aud_feed { uint32_t start, first, unit, item, cuts, cut, gap, in, pts, limit, film, fed; uint8_t told, heard, dry, one; };
/* What the log says of the time since its last line, the controller's own: the least that lay in memory ahead of the film while ours
 * sounded (ms), the most reserves and decoders at once, and since when. It outlives the START it is about. */
struct ub_aud_tally { uint32_t start, binding, least, since; uint8_t rings, lanes, told; };
struct ub_ah_idle_line {
 uint32_t fields[8];
 uint8_t seen;
};
_Static_assert(__atomic_always_lock_free(sizeof(uint64_t), 0), "the AUDIO hook reads its words lock-free");
struct ub_aud_host {
 struct ub_ac core;
 struct ub_aud_facts facts;
 struct ub_ac_grant grant;
 uint32_t permit, native_attempt;
 int64_t claimed_at;
 struct ub_ai_topic waiting;
 uint8_t path[UB_AI_PATH_MAX];
 struct ub_aud_plan *candidate;
 uint32_t ticket, disc_mm, reporting, media;
 uint64_t boot;
 struct ub_ai_topic reported;
 uint8_t action, running, selection, reason, dirty;
 /* J_CHOICE waits; the viewer's AUDIO left our reserve this load; engage's return target for this disc (TOPIC) */
 uint8_t choosing, departed, carried;
 uint8_t stays;                  /* the last pick ended and the track before it goes on, under its revision, until it is silenced */
 uint8_t unnamed;                /* a pick that began before engage heard of it plays under a newer one: it cannot go on in its place */
 uint8_t scan;                   /* percent of the index a pick or a jump waits for, as reported: anew once a second */
 uint8_t again;                  /* the outputs call for the bound plan's other form (its again) */
 uint32_t back, getter, serving, copied, fed, discontinuity, binding_gen[2];
 uint32_t last_rev, log_budget, observed, dispatch_attempt;
 uint32_t last_op, external;     /* external: the confirmed external revision a departure leaves */
 uint32_t mute, mute_rev, ack, kept; /* the muted binding and its revision; the pending revision acknowledged; a reason kept */
 int64_t mute_us, mute_at;       /* normal-play time muted */
 int64_t rerun_x;                /* the film's place of this file's last automatic restart (0 none): one that stalls again within 60 s of film leaves for the disc */
 uint64_t key, mark;               /* the AUDIO hook's snapshot (ub_ac_key) and its press mark (session << 32 | target) */
 uint8_t film;                     /* the report's film: what is pending waits only for PLAY */
 uint32_t held, held_what, held_logged; /* 0x8b18c's held program changes: count, last pce << 16 | stream; logged */
 struct ub_ah_idle_line observe_line, none_line;
 struct ub_aud_feed feed;
 struct ub_aud_tally tally;
 uint32_t use;                   /* the worker's: reserves << 8 | decoders (atomic) */
 uint32_t old_clock;               /* the film clock's record at the last start or cut: the feed limit follows newer ones */
 uint64_t busy_at, copy_at;      /* ms: the first busy answer in stock's change loop (AVL thread only); the last copy into AVBuf */
 uint32_t read_ms;               /* the longest single read of the stick since the log's last line (atomic) */
 uint32_t busy_ms, copy_rc, raises, film45, film_tag; /* that loop's limit; that copy's answer; feed limit raises since the start; the film's place in its PlayItem */
 int64_t next_sample, next_log;
 /* The files the plan slots still read raw, as engage acknowledged them (UB_AUD_PROTECTED, platform/bus/aud_protect.h;
  * the holds from ub_aud_holds): bit i of prot_known = engage holds slot i's hold prot_seq[i] (set only on DONE,
  * cleared at every link change); one record in flight, prot_ticket, for slot prot_slot at hold prot_sent; after a
  * refusal no record before prot_retry (us; -1: from the next pass on), the refusal logged once (prot_refused) */
 uint32_t prot_seq[16], prot_sent, prot_ticket;
 uint16_t prot_known;
 uint8_t prot_slot, prot_refused;
 int64_t prot_retry;
};

#define UB_AH_SILENT_US 8000000   /* how long a change stays silent while its raw file is scanned, before the disc plays meanwhile */
/* Return to the observed disc stream or the target saved with the current binding.
 * If stock resumes an unbound reserve, use the stream engage remembered for this disc and
 * edition. Fall back to stream 1 when no valid target is available. */
static inline uint32_t ub_ah_back(const struct ub_aud_host *h) {
 const struct ub_ac *c = &h->core;
 uint32_t r = c->life.stream - c->load.discs - 1u;
 if (c->life.stream <= c->load.discs || r >= 2) return h->back;
 if (c->life.binding) return c->bound[r].binding == c->life.binding ? c->bound[r].back : 0;
 return h->carried && h->carried <= c->load.discs ? h->carried : 1;
}
static inline void ub_ah_changed(struct ub_aud_host *h) {
 __atomic_store_n(&h->permit, 0, __ATOMIC_SEQ_CST);
 h->facts.version++;
}
/* Any thread, under aud_mtx: the load the key word named is gone. */
static inline void ub_ah_unkey(struct ub_aud_host *h) {
 __atomic_store_n(&h->key, 0, __ATOMIC_RELEASE);
 __atomic_store_n(&h->mark, 0, __ATOMIC_RELEASE);
}
static inline int ub_ah_running(const struct ub_aud_host *h) {
 return __atomic_load_n(&h->running,__ATOMIC_ACQUIRE) == AH_RUNNING;
}

/* Owner only. The topic has already passed peer, body and local scope checks.
 * The host owns the one waiting path before the bus advances again. */
int ub_ah_queue(struct ub_aud_host *h, const struct ub_ai_topic *t);
struct ub_ai_status ub_ah_status(struct ub_aud_host *h);
int ub_ah_dispatch(struct ub_bdv_audio *a, const struct ub_ac_effect *e);
/* Only the controller, after the worker verified this exact candidate.
 * The caller still owns its reference. The binding takes another. */
int ub_ah_bind(struct ub_bdv_audio *a, const struct ub_ac_effect *e, struct ub_aud_plan *plan, uint32_t ticket);
int ub_ah_claim(struct ub_bdv_audio *a, uint32_t stream, uint32_t mm, int64_t at);
void ub_ah_pass(struct ub_bdv_audio *a, int64_t at, int trick);
/* Each pass supplies the 45 kHz title clock, record count, validity and play state.
 * The weak default does nothing. Diagnostic builds can override it to log the sample. */
/* at: the pass's monotonic microseconds */
void ub_bdv_title_tap(int64_t at, uint32_t clock45, uint32_t seq, int valid, int play) __attribute__((visibility("hidden")));
void ub_ah_mute(struct ub_bdv_audio *a, int all);
void ub_ah_unmute(struct ub_bdv_audio *a, int cause);
void ub_ah_drop(struct ub_bdv_audio *a, uint32_t pick);
#endif
