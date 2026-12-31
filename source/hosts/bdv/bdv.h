/* apl_bdv's one payload (with Helper): what its units share. The precision source owns the MM session
 * gate on stock API_Close (0x66e9c); external audio (audio_hooks.c) owns the reserve hooks and joins that
 * one gate: one hook, two users. The MM gate (mm_gate.h) owns the MM session's readiness and id
 * (ub_bdv_mm_ready, ub_bdv_mm_open_id) and every MM request Helper issues. */
#ifndef UB_HOSTS_BDV_BDV_H
#define UB_HOSTS_BDV_BDV_H
#include <stdint.h>
#include "hosts/bdv/mm_gate.h"

/* External audio's part of API_Close: before the original (readers stop waiting, nothing is copied while
 * stock closes) and after it with its result (a real Close makes that session's loads DEAD). */
void ub_bdv_audio_close_enter(void);
void ub_bdv_audio_close_leave(uint32_t mm_id, uint32_t rc);

/* One startup at the composition root. The controller handles each MM
 * lifecycle until terminal stop. Explicitly disabled audio starts no
 * controller, even a passive one. */
struct ub_bdv_audio;
struct ub_bdv_audio *ub_bdv_audio(void);
int ub_bdv_audio_start(void);
/* The runtime selection ub_bdv_audio_start applies (the verified PCE bindings: 1.82 and 1.85); 0 keeps every hook as stock. */
int ub_bdv_audio_selected(void);
/* The payload thread's bootstrap (idempotent, its own MM guard), and whether it is in flight or up (1 or 2) or not (0). */
void ub_bdv_audio_bootstrap(void);
int ub_bdv_source_started(void);
void ub_bdv_audio_stop(void);
int ub_bdv_audio_init(void);
void ub_ah_announce(uint32_t stream);

/* The title clock from the playback record (the precision source's clock callback 0x62b48, one record a second): 0, the
 * record's low word (45 kHz title time) and the count of records seen; -1 while none was seen. Relaxed, no lock: a pair
 * may be one record stale. */
int ub_bdv_title_clock(uint32_t *lo, uint32_t *tick);
/* The PCE state word (0x89e594, 1.85 0x89e684; 6 plays, 7 paused, 8 disc still), bound by the precision source. */
extern volatile uint32_t *ub_precision_pce_state;
#endif
