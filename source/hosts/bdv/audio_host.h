/* The BDV audio owner. Only its controller thread touches the reducer,
 * the waiting intent and log cursors. Hooks publish scalar evidence under
 * aud_mtx and invalidate the open dispatch word before changing inputs. */
#ifndef UB_BDV_AUDIO_HOST_H
#define UB_BDV_AUDIO_HOST_H
#include "hosts/bdv/audio_apts.h"
#include "features/audio/clip/mpls.h"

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
_Static_assert(__atomic_always_lock_free(sizeof(uint64_t), 0), "the audio hooks exchange load and selection words lock-free");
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
 uint8_t search;                 /* the pending ticket or candidate reports an index wait this pass */
 uint8_t choosing;               /* J_CHOICE waits */
 uint8_t stays;                  /* the last pick ended and the track before it goes on, under its revision, until it is silenced */
 uint8_t unnamed;                /* a pick that began before engage heard of it plays under a newer one: it cannot go on in its place */
 uint8_t scan;                   /* percent of the index a pick or a jump waits for, as reported: anew once a second */
 uint8_t again;                  /* the outputs call for the bound plan's other form (its again) */
 uint32_t back, getter, serving, copied, fed, discontinuity, binding_gen[2];
 uint32_t last_rev, log_budget, observed, dispatch_attempt;
 uint32_t last_op, external;     /* external: the confirmed external revision a departure leaves */
 uint32_t mute, ack, kept; /* the muted binding; the pending revision acknowledged; a reason kept */
 int64_t mute_us, mute_at;       /* normal-play time muted */
 int64_t rerun_x;                /* the film's place of this file's last automatic restart (0 none): one that stalls again within 60 s of film leaves for the disc */
 /* Atomic projection of one composition. Only the API-locked decision writes the output bits.
  * call is the controller's single permission while it holds MMEX. mark belongs to the viewer's load. */
 uint64_t projection, call;
 uint8_t tracks[2][1+UB_CLIP_PI_MAX]; /* epoch parity selects the bank. Length zero means uniform. */
 uint32_t mark, quick;
 uint8_t film;
 uint8_t program;    /* synchronous 0x93c6c -> 0xbab58 only, under PCE's API lock */
 struct ub_ah_idle_line observe_line, none_line;
 uint32_t log_epoch, log_pce;   /* last playback state sampled within one playlist */
 struct ub_aud_feed feed;
 struct ub_aud_tally tally;
 uint32_t use;                   /* the worker's: reserves << 8 | decoders (atomic) */
 uint32_t old_clock;             /* the film clock's record at the last load, start or cut: only a newer one says where the film is */
 int64_t film_x, film_ran;       /* the film's last place, and the us it has played since */
 uint32_t moved;                 /* the worker discards its old head start when this changes */
 uint8_t film_known;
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

/* Output in bits 0..1, authored audio count in 2..6, SubPath count in 7..14,
 * five-digit playlist in 15..31, load epoch in the high word. */
static inline uint64_t ub_ah_projection(uint32_t epoch, uint32_t pl, uint32_t count, uint32_t subs) {
 return (uint64_t)epoch<<32 | pl<<15 | subs<<7 | count<<2;
}
static inline uint32_t ub_ah_discs(uint64_t s) { return (s >> 2) & 31; }
static inline uint32_t ub_ah_playlist(uint64_t s) { return (uint32_t)s >> 15; }
static inline uint32_t ub_ah_parts(const struct ub_aud_host *h, uint64_t s) {
 return __atomic_load_n(h->tracks[(s>>32)&1],__ATOMIC_ACQUIRE);
}
static inline uint32_t ub_ah_authored(const struct ub_aud_host *h, uint64_t s, uint32_t k) {
 uint32_t len = ub_ah_parts(h,s);
 if (!len) return ub_ah_discs(s);
 return k < len ? __atomic_load_n(h->tracks[(s>>32)&1]+1+k,__ATOMIC_ACQUIRE) : 0;
}
/* The controller reads outside stock's playlist pin. Revalidate the snapshot
 * after reading the part and PSR1, even when the answer would be silence. */
static inline int ub_ah_return_to(const struct ub_aud_host *h, uint64_t s, uint32_t epoch, uint32_t saved,
                                  volatile const uint32_t *pl, volatile const uint32_t *item, volatile const uint8_t *psr1) {
 if (!ub_ah_discs(s) || epoch != s>>32) return -1;
 if (ub_ah_parts(h,s)) {
  uint32_t k = *item;
  if (*pl != ub_ah_playlist(s) || k >= ub_ah_parts(h,s)) return -1;
  uint32_t n = ub_ah_authored(h,s,k), current = *psr1;
  if (*pl != ub_ah_playlist(s) || *item != k) return -1;
  if (!saved || saved > n) saved = current <= n ? current : 0;
 }
 return epoch == __atomic_load_n(&h->projection,__ATOMIC_ACQUIRE)>>32 ? (int)saved : -1;
}
static inline uint32_t ub_ah_back(const struct ub_aud_host *h) {
 const struct ub_ac *c = &h->core;
 if (c->life.stream <= c->load.discs) return h->back;
 uint32_t r = c->life.stream - c->load.discs - 1u;
 return r < 2 && c->life.binding && c->bound[r].binding == c->life.binding ? c->bound[r].back : 0;
}
static inline void ub_ah_changed(struct ub_aud_host *h) {
 __atomic_store_n(&h->permit, 0, __ATOMIC_SEQ_CST);
 h->facts.version++;
}
static inline void ub_ah_retire_output(struct ub_aud_host *h) {
 __atomic_store_n(&h->projection, 0, __ATOMIC_RELEASE);
 __atomic_store_n(&h->quick, 0, __ATOMIC_RELEASE);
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
