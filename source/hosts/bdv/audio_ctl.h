/* Audio controller. One serialized owner in the BDV host. All times
 * are monotonic microseconds except x (title ticks at 90 kHz) and clock45 (title ticks at 45 kHz).
 * Pull after each observation. The host drains receipts before the next offer. */
#ifndef UB_BDV_AUDIO_CTL_H
#define UB_BDV_AUDIO_CTL_H
#include "features/audio/model/iface.h"
#include "features/audio/format/qual.h"

enum ub_ac_op { AC_NONE, AC_POSITION, AC_BIND, AC_SELECT };
enum ub_ac_action { AC_PICK = 1, AC_OFF, AC_END, AC_RESTORE };
enum ub_ac_cause { AC_HEALTHY, AC_SOURCE, AC_DAMAGE, AC_STALL };
enum ub_ac_outcome { AC_OK=1, AC_SUPERSEDED, AC_REFUSED, AC_STALLED, AC_FAILED_START, AC_WEDGED, AC_CANCELLED=8 };   /* the log prints these */
enum ub_ac_link { AC_CONNECTED, AC_DETACHED, AC_GONE };
/* MARK: forward, and the press leaves a reserve for a disc track. */
enum ub_ac_key { AC_FORWARD, AC_STEP = 0x91000003u, AC_MARK = 1 };
/* Stream numbers are one based, zero is unknown. A binding id is never
 * reused within the host. Every getter invalidates a grant, even on retry. */
struct ub_ac_life {
 uint32_t epoch, mm, stream, binding, start, serving, allocation, gate, observation;
};
struct ub_ac_view {
 int64_t now, x;
 uint32_t epoch, mm;
 uint32_t announced, last, start, gate, clock_seq, clock45;
 uint32_t primary_epoch; /* gate serial at the last witnessed primary open */
 uint8_t play, clock_valid, seek, wedged, idle, guarded, reading, in_flight, serving;
 uint8_t refused;        /* stock dropped its last audio change: neither the old nor the new track plays */
 /* idle is a confirmed snapshot for a requested rebind or refusal decision.
  * guarded is the host's mask of open, starting, targeted and held reserves. */
};
struct ub_ac_sample {
 struct ub_ac_life life;
 int64_t at;
 uint32_t pts, record, title;
 uint8_t valid, play, trick, restart, copied, empty; /* copied and empty are telemetry only; empty: the decoder has no data */
};
struct ub_ac_progress {
 int64_t arm, last, clock_at, advanced_at;
 uint32_t pts, record, title, flat_ticks, moves, copies;
 int64_t flat_us;
 uint8_t in_trick, normal_streak;
 uint8_t baseline, moved, confirmed, signal, resume_pending; /* valid pause or trick play */
};
struct ub_ac_grant {
 struct ub_ac_life from;
 uint32_t serial, attempt, revision, destination, binding, eligible;
 int64_t until, moved_at, clock_at;
};
struct ub_ac_effect {
 enum ub_ac_op op;
 uint32_t serial, attempt, stream, binding;
 struct ub_ac_grant grant;
};
struct ub_ac_receipt {
 enum ub_ac_outcome outcome;
 enum ub_ac_action action;
 enum ub_ac_cause cause;
 uint32_t attempt, epoch, stream, binding;
};
struct ub_ac_load {
 struct ub_ai_scope h;
 uint64_t engage_birth;
 uint32_t epoch, mm, discs;
};
struct ub_ac_plan {
 uint32_t binding, back, revision;
 int64_t end;
 enum ub_ac_cause cause;
 uint8_t eligible, return_sent;
};
struct ub_ac_attempt {
 uint32_t id, stream, binding, baseline, revision, ticket;
 enum ub_ac_action action;
 enum ub_ac_op stage;
 struct ub_ac_life from;
 uint8_t claim, bridge; /* bridge: a pick whose select only leaves our reserve for the disc; it goes on from there */
};
struct ub_ac {
 struct ub_ac_load load;
 struct ub_ac_view view;
 struct ub_ac_attempt a;
 struct ub_ac_plan bound[2];
 struct ub_ac_life life;
 struct ub_ac_progress progress;
 struct ub_ac_receipt terminal, stalled;
 uint32_t serial, attempts, revision, silent, getter_binding, last_serving;   /* silent: the current track's binding once its audio stalled */
 enum ub_ac_link link;
 uint8_t live, fed, exhausted;
};
int ub_ac_load(struct ub_ac *c, const struct ub_ac_load *load);
void ub_ac_link(struct ub_ac *c, enum ub_ac_link link);
void ub_ac_observe(struct ub_ac *c, const struct ub_ac_view *view);
int ub_ac_offer(struct ub_ac *c, enum ub_ac_action action, uint32_t back, uint32_t rev);
struct ub_ac_effect ub_ac_poll(struct ub_ac *c);
void ub_ac_finish(struct ub_ac *c, enum ub_ac_outcome verdict);
int ub_ac_bridge(struct ub_ac *c, uint32_t back);
int ub_ac_land(struct ub_ac *c);
int ub_ac_take(struct ub_ac *c, struct ub_ac_receipt *out);
void ub_ac_failure(struct ub_ac *c, uint32_t epoch, uint32_t id, enum ub_ac_cause cause);
void ub_ac_sample(struct ub_ac *c, const struct ub_ac_sample *sample);
int ub_ac_normal_rate(uint32_t ticks, int64_t elapsed_us);
void ub_ac_restart(struct ub_ac *c, uint32_t allocation, uint32_t gate);
void ub_ac_getter(struct ub_ac *c, uint32_t epoch, uint32_t stream, uint32_t binding, uint32_t start);
void ub_ac_start(struct ub_ac *c, const struct ub_ac_life *life, uint32_t part, int serving);
/* The AUDIO hook's whole decision, from the controller's key word (session << 32, discs << 8,
 * our track has stalled 2, live 1) and stock's current and count words. Pure. */
enum ub_ac_key ub_ac_key(uint64_t word, uint32_t mm, uint32_t event, uint32_t press,
                         uint32_t target, uint32_t current, uint32_t count);
/* Serialized decision at the final fence. The host must atomically consume
 * that same open serial at MMEX before executing the returned effect. */
int ub_ac_claim(struct ub_ac *c, const struct ub_ac_grant *grant, const struct ub_ac_life *actual,
                int64_t now, int gate_open);
int ub_ac_permitted(struct ub_ac *c, const struct ub_ac_grant *grant, const struct ub_ac_life *actual,
                    int64_t now);
#endif
