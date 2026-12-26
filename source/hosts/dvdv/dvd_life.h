/* apl_meda_dvdv's life adapter (dvd_life.c) and what it asks of the payload's clock unit. The adapter's fences end
 * the subtitle session before stock tears the playback down; they also cancel the VPTS wait with AVCC_Vpts_Cancel(0)
 * and wait for the clock thread's AVCC_Close(0). PlayStop and Terminate log the result and continue
 * into the original function even if the handle is still open at the deadline. */
#ifndef UB_DVD_LIFE_H
#define UB_DVD_LIFE_H
#include <stdint.h>

/* The clock unit (the payload's clock thread; any thread may call these):
 *  ub_dvd_clock_quiesce  block new opens until a matching resume. Cancel the VPTS wait. The
 *                        call waits, bounded (UB_DVD_CLOCK_CLOSE_MS), for the thread's AVCC_Close(0). 0 closed
 *                        (or never open), -1 still open when the bound passed (the thread closes it later).
 *  ub_dvd_clock_resume   one quiesce ends (PlayStop's original returned); the clock opens again when none holds.
 * Quiesces nest: PlayStop and Terminate may overlap; Terminate never resumes. */
#define UB_DVD_CLOCK_CLOSE_MS 1200u   /* one AVCC_Vpts_Get timeout (1000 ms) plus margin: a cancel that came
                                       * before the wait began is lost (avccdd resets its condition on entry) */
int ub_dvd_clock_quiesce(void) __attribute__((visibility("hidden")));
void ub_dvd_clock_resume(void) __attribute__((visibility("hidden")));
#endif
