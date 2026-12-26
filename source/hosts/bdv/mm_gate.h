/* All Helper MM requests in apl_bdv pass through this gate. The precision source requests
 * media time. The audio controller selects streams through st_select in audio_hooks.c
 * for picks, Off and restores.
 *
 * Stock 1.82 and 1.85 (code equal, data +0xf0 in 1.85): the MM API has one request slot (0x8abc6c). A requester
 * that finds it taken waits 60 s in mm_thr_set_queue 0x75cd4; on ETIMEDOUT that function prints the slot and the
 * queued event through pointers that can be NULL (0x76008, 0x7602e) and apl_bdv crashes. Many stock commands post
 * without the key mutex MMEX (0x8aef70) and API_InsertDisc keeps the slot for a whole disc load, so no gate can
 * keep a waiter out of that path. The guard patch (mm_guard_patches.json: 0x75ff8 `22 e0`, a branch to the
 * function's common exit) removes both prints; the gate then keeps Helper from adding a waiter behind a busy
 * worker or an unfinished stream change.
 *
 * Use, on one of Helper's own threads only:
 *     if (ub_bdv_mm_enter(kind) == 0) { exactly one MM request; ub_bdv_mm_leave(); }
 * The caller never takes any other lock between the two calls, never calls enter twice on one thread, and never
 * calls enter inside a hook or a native callback.
 *
 * Lock order (invariants):
 *   - MMEX is the outermost lock Helper ever holds. Helper takes it only by trylock, so Helper never waits for it.
 *   - Helper takes MMEX never while it holds anything else: no audio mutex, no stock loader or reader mutex, no
 *     precision transport lock, no stock lock.
 *   - While MMEX is held Helper takes only the AVL mutex (0xb3b638), by trylock, for the SELECT snapshot and
 *     released before the request; and stock takes its MM mutex (0x8abc1c) inside the request, the order stock
 *     itself uses (MMEX, then the MM mutex: 0x877a4).
 *   - Stock orders that exist: MMEX then the API_Close hook's barrier (0x87700 holds MMEX around API_Close
 *     0x66e9c); the AVL mutex then the audio mutex (the reserve getter on the AVL dispatcher). Helper blocks on
 *     neither MMEX nor the AVL mutex, so no cycle can close through Helper.
 *   - The worker never needs MMEX to finish a request (stock holds MMEX across its own synchronous requests). */
#ifndef UB_HOSTS_BDV_MM_GATE_H
#define UB_HOSTS_BDV_MM_GATE_H
#include <pthread.h>
#include <stdint.h>

enum ub_bdv_mm_kind { UB_BDV_MM_MEDIA_TIME = 1, UB_BDV_MM_SELECT = 2 };

/* The AVL change state as one snapshot under the AVL mutex (ub_bdv_avl_state). Only IDLE admits a select. */
enum ub_bdv_avl {
 UB_BDV_AVL_UNKNOWN = 0,   /* the AVL mutex is busy (the dispatcher is inside a pass, or stuck) or unbound */
 UB_BDV_AVL_IDLE,          /* no change requested, deferred, running or ending; no PCE change or StartPlay pending */
 UB_BDV_AVL_REQUESTED,     /* 0xb3a45c & 0x8000: AVL_ChangeStreamId stored a request the dispatcher has not taken */
 UB_BDV_AVL_DEFERRED,      /* 0xb3a590 bit 25: the change waits (deferred by 0x113638) */
 UB_BDV_AVL_RUNNING,       /* 0xb3a590 bit 28: the change runs (0x115ebc) */
 UB_BDV_AVL_ENDING,        /* 0xb3a590 bits 26, 27 or 29: another change sequence or its end */
 UB_BDV_AVL_PCE_PENDING    /* 0x8ba158 or 0x8ba148 set with the AVL bits clear */
};

/* 0: MMEX is held by the caller and one MM request may be issued now; -1: skip, nothing is held. */
int ub_bdv_mm_enter(enum ub_bdv_mm_kind kind);
/* Releases MMEX after a successful enter, on every path. */
void ub_bdv_mm_leave(void);
/* 1 while the MM session is open (id 1..0x7fffffff) and its state admits a request, else 0. */
int ub_bdv_mm_ready(void);
/* The open MM session's id while ub_bdv_mm_ready(), else 0 (no lock taken; never a request). */
uint32_t ub_bdv_mm_open_id(void);
/* The snapshot: trylock of the AVL mutex, four loads, unlock, then the judgement on the copies. Called only where a
 * decision needs IDLE: a select (inside ub_bdv_mm_enter(SELECT)), a possible refusal after a relaxed
 * idle reading or a requested rebind. Never with the audio mutex held (stock's order is AVL mutex -> audio mutex). */
enum ub_bdv_avl ub_bdv_avl_state(void);
/* The same judgement on relaxed loads, no lock: a pre-check only. */
enum ub_bdv_avl ub_bdv_avl_relaxed(void);
/* 0xb3a590 bit 28 (the change loop 0x115ebc runs), relaxed. */
int ub_bdv_avl_running(void);
/* The audio controller's WEDGED latch: while set, every request is skipped (a select into a wedged change loop would
 * wait behind it; the precision source keeps its estimate). */
void ub_bdv_mm_set_wedged(int on);

/* Stock objects, bound by the loader (precision_source_hooks.json, per firmware); a NULL one refuses. */
extern volatile uint32_t *ub_precision_mm_id;          /* the MM session id API_GetMediaTime validates */
extern volatile uint32_t *ub_precision_mm_state;       /* the MM state */
extern pthread_mutex_t *ub_bdv_mmex_mutex;             /* MMEX: trylock and unlock only */
extern pthread_mutex_t *ub_bdv_avl_mutex;              /* the AVL mutex: trylock and unlock only */
extern volatile const uint32_t *ub_bdv_mm_slot;        /* the MM API request slot: 0 when free */
extern volatile const uint32_t *ub_bdv_avl_req;        /* 0xb3a590: the AVL request and sequence bits */
extern volatile const uint32_t *ub_bdv_avl_apireq;     /* 0xb3a45c: the AVL API request word */
extern volatile const uint32_t *ub_bdv_pce_change;     /* 0x8ba158: a PCE stream change in progress */
extern volatile const uint32_t *ub_bdv_pce_startplay;  /* 0x8ba148: a PCE StartPlay in progress */
extern volatile const uint16_t *ub_bdv_mm_guard_site;  /* 0x75ff8: `22 e0` (0xe022) once the guard patch is in */

/* The guard's halfword at 0x75ff8 (little-endian `22 e0`) and stock's (`63 6d`, ldr r3,[r4,#0x54]). */
#define UB_BDV_MM_GUARD 0xe022u
#define UB_BDV_MM_GUARD_STOCK 0x6d63u
#endif
