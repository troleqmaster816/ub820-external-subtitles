/* Decoder observations for the serialized BDV audio controller. */
#ifndef UB_BDV_AUDIO_APTS_H
#define UB_BDV_AUDIO_APTS_H
#include "hosts/bdv/audio_ctl.h"

/* Zero refuses admission. Check the same nonzero serial at the dispatch fence. */
uint32_t ub_bdv_apts_gate(void);

/* A coherent idle snapshot. Zero return means retry on a later pass.
 * primary is zero without a usable witness. primary_epoch is the serial
 * of the last clean primary arm. UINT32_MAX means lost or saturated timing. */
struct ub_apts_status {
 uint32_t generation, primary, primary_epoch, disabled, overlaps, max_wait_us;
};
int ub_bdv_apts_status(struct ub_apts_status *out);

static inline void ub_bdv_apts_view(struct ub_ac_view *v) {
 struct ub_apts_status s;
 v->gate = v->primary_epoch = 0;
 if (ub_bdv_apts_status(&s) && s.primary) {
  v->gate = s.generation;
  v->primary_epoch = s.primary_epoch;
 }
}

/* Copy the serving life (including gate) under aud_mtx. Sample without
 * aud_mtx or MMEX, only from the controller pass, never from a hook. */
struct ub_ac_sample ub_bdv_apts_read(struct ub_ac_life life, int64_t at, int trick);

/* Back under aud_mtx with the current view and serving life. ub_ac_sample
 * rejects superseded scope, time, getter or announcement. A lost witness
 * in the same scope is a hole, even if the decoder reused its handle. */
static inline void ub_bdv_apts_publish(struct ub_ac *c, struct ub_ac_sample sample) {
 if (!sample.life.gate || sample.life.gate != ub_bdv_apts_gate()) sample.valid = 0;
 ub_ac_sample(c, &sample);
}
#endif
