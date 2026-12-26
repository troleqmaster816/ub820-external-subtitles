/* The MM gate (mm_gate.h), with Helper in apl_bdv. Stock facts, 1.82 and 1.85 (code equal;
 * the data addresses are 1.82's, 1.85's are +0xf0):
 *   - MMEX 0x8aef70: a zero-initialised normal mutex, never passed to pthread_mutex_init; stock only locks and
 *     unlocks it. Every key command, API_Open and API_Close (through 0x87700) and MMEX's own event thread 0x88828
 *     hold it around their MM calls.
 *   - The MM API slot 0x8abc6c: mm_thr_set_queue 0x75cd4 waits while it is non-zero; get_req_res 0x76878 clears it.
 *   - 0xb3a590 bits 25-29 and 0xb3a45c & 0x8000 are the AVL stream-change state (AVL_ChangeStreamId 0xf8150,
 *     its request handler 0x1190e0, the dispatcher's change section 0x11a02c-0x11a122); every writer runs under
 *     the AVL mutex 0xb3b638, except the state init 0x110fd4 at AVL_Open, which writes zeros before any change
 *     can be pending.
 *   - 0x8ba158 is set by the PCE's ChangeStreamIdSS 0xc471c for a change whose notify is still to come (a
 *     dropped change leaves it set until the reset 0xc135c); 0x8ba148 marks a StartPlay in progress. Both are
 *     written under the PCE's 0x8ba130.
 * The gate's own state lives in its context below; the bindings are the loader's (precision_source_hooks.json). */
#include "hosts/bdv/mm_gate.h"
#include "platform/log/log.h"

volatile uint32_t *ub_precision_mm_id;
volatile uint32_t *ub_precision_mm_state;
pthread_mutex_t *ub_bdv_mmex_mutex;
pthread_mutex_t *ub_bdv_avl_mutex;
volatile const uint32_t *ub_bdv_mm_slot;
volatile const uint32_t *ub_bdv_avl_req;
volatile const uint32_t *ub_bdv_avl_apireq;
volatile const uint32_t *ub_bdv_pce_change;
volatile const uint32_t *ub_bdv_pce_startplay;
volatile const uint16_t *ub_bdv_mm_guard_site;

/* 0xb3a590: bit 25 deferred, 26 in-mux, 27 other sequence, 28 running, 29 ending; 0xb3a45c: the request bit. */
#define AVL_CHANGE_BITS 0x3e000000u
#define AVL_DEFERRED (1u << 25)
#define AVL_RUNNING (1u << 28)
#define AVL_API_REQUEST 0x8000u

/* The gate's one context (any of Helper's threads; every field atomic). */
static struct {
 uint32_t wedged;       /* the audio controller's WEDGED latch */
 uint32_t guard_said;   /* the missing guard was logged (once per process) */
} gate;

#ifdef UB_HOST_TEST
/* Test builds only: enter twice on one thread is a caller's defect (MMEX is not recursive). */
#include <stdlib.h>
static __thread int gate_depth;
#endif

static uint32_t word(volatile const uint32_t *p){return __atomic_load_n(p,__ATOMIC_RELAXED);}
static uint32_t gate_read(volatile uint32_t *p){return __atomic_load_n(p,__ATOMIC_ACQUIRE);}
/* API_Open assigns (counter & 0x7fffffff) after a counter increment from 0, so an open MM has 1..0x7fffffff.
 * 0: never opened. 0xffffffff: API_Close. */
static int id_open(uint32_t id){return id&&id<=0x7fffffffu;}
int ub_bdv_mm_ready(void){
 uint32_t state;
 if(!ub_precision_mm_id||!ub_precision_mm_state)return 0;
 state=gate_read(ub_precision_mm_state);
 /* Stock callback dispatcher 0x72b98 admits 2..11; the queued getter's handler at 0x6cb66 additionally
  * rejects 9 and 11. No request is posted in those known inadmissible states. */
 return state>=2&&state<=11&&state!=9&&state!=11&&id_open(gate_read(ub_precision_mm_id));
}
uint32_t ub_bdv_mm_open_id(void){
 uint32_t id;
 if(!ub_bdv_mm_ready())return 0;
 id=gate_read(ub_precision_mm_id);
 return id_open(id)?id:0;
}
static enum ub_bdv_avl avl_judge(uint32_t r,uint32_t q,uint32_t c,uint32_t s){
 if(q&AVL_API_REQUEST)return UB_BDV_AVL_REQUESTED;
 if(r&AVL_DEFERRED)return UB_BDV_AVL_DEFERRED;
 if(r&AVL_RUNNING)return UB_BDV_AVL_RUNNING;
 if(r&AVL_CHANGE_BITS)return UB_BDV_AVL_ENDING;
 return c||s?UB_BDV_AVL_PCE_PENDING:UB_BDV_AVL_IDLE;
}
/* The AVL dispatcher (SCHED_FIFO 22) waits on this mutex while Helper holds it, and a normal mutex gives no
 * priority inheritance: between the trylock and the unlock there are only the four loads into locals. No call,
 * log, lock, allocation or shared store; the judgement runs after the unlock. Never on the AVL thread. */
enum ub_bdv_avl ub_bdv_avl_state(void){
 uint32_t r,q,c,s;
 if(!ub_bdv_avl_mutex||!ub_bdv_avl_req||!ub_bdv_avl_apireq||!ub_bdv_pce_change||!ub_bdv_pce_startplay)return UB_BDV_AVL_UNKNOWN;
 if(pthread_mutex_trylock(ub_bdv_avl_mutex))return UB_BDV_AVL_UNKNOWN;
 r=word(ub_bdv_avl_req);q=word(ub_bdv_avl_apireq);c=word(ub_bdv_pce_change);s=word(ub_bdv_pce_startplay);
 pthread_mutex_unlock(ub_bdv_avl_mutex);
 return avl_judge(r,q,c,s);
}
/* The same words relaxed, no lock: a pre-check only (a non-IDLE reading needs no snapshot; an IDLE one is confirmed by
 * ub_bdv_avl_state before it decides anything). UNKNOWN when unbound. */
enum ub_bdv_avl ub_bdv_avl_relaxed(void){
 if(!ub_bdv_avl_req||!ub_bdv_avl_apireq||!ub_bdv_pce_change||!ub_bdv_pce_startplay)return UB_BDV_AVL_UNKNOWN;
 return avl_judge(word(ub_bdv_avl_req),word(ub_bdv_avl_apireq),word(ub_bdv_pce_change),word(ub_bdv_pce_startplay));
}
/* 0xb3a590 bit 28, relaxed: the change loop 0x115ebc runs with the AVL mutex held, so only a relaxed read sees it;
 * stable while the loop spins. 0 when unbound. */
int ub_bdv_avl_running(void){return ub_bdv_avl_req&&(word(ub_bdv_avl_req)&AVL_RUNNING)!=0;}
void ub_bdv_mm_set_wedged(int on){__atomic_store_n(&gate.wedged,on?1u:0u,__ATOMIC_RELEASE);}
static int gate_bound(void){
 return ub_bdv_mmex_mutex&&ub_bdv_mm_slot&&ub_bdv_avl_req&&ub_bdv_avl_apireq&&ub_bdv_pce_change&&
        ub_bdv_pce_startplay&&ub_bdv_mm_guard_site;
}
/* The order of the checks is the gate's contract: readiness, MMEX by trylock, then with MMEX held the slot, the
 * latch, the guard and the kind's change state, readiness again. Every refusal after the trylock unlocks first. */
int ub_bdv_mm_enter(enum ub_bdv_mm_kind kind){
 uint16_t guard;
 if((kind!=UB_BDV_MM_MEDIA_TIME&&kind!=UB_BDV_MM_SELECT)||!gate_bound()||!ub_bdv_mm_ready())return -1;
#ifdef UB_HOST_TEST
 if(gate_depth)abort();
#endif
 /* never pthread_mutex_lock: Helper must not wait behind a key command or Close */
 if(pthread_mutex_trylock(ub_bdv_mmex_mutex))return -1;
 /* MMEX held: no key command, Open or Close runs; the slot and the change words can still move under
  * requesters and threads that do not take MMEX, so each is a sample, not a reservation */
 guard=__atomic_load_n(ub_bdv_mm_guard_site,__ATOMIC_RELAXED);
 if(word(ub_bdv_mm_slot)||__atomic_load_n(&gate.wedged,__ATOMIC_ACQUIRE))goto skip;
 /* without the guard a request of ours can reach the 0x76008/0x7602e faults: no Helper request at all */
 if(guard!=UB_BDV_MM_GUARD){
  pthread_mutex_unlock(ub_bdv_mmex_mutex);
  if(!__atomic_exchange_n(&gate.guard_said,1u,__ATOMIC_ACQ_REL))
   ub_log_line("bdv","MM guard not in place (0x75ff8 holds %02x %02x): no MM request from Helper",(unsigned)(guard&0xffu),(unsigned)(guard>>8));
  return -1;
 }
 if(kind==UB_BDV_MM_MEDIA_TIME){
  /* relaxed loads, no AVL mutex: a request behind an unfinished change or StartPlay waits in stock's
   * 30-s poll 0xc1470 */
  if((word(ub_bdv_avl_req)&AVL_CHANGE_BITS)|(word(ub_bdv_avl_apireq)&AVL_API_REQUEST)|
     word(ub_bdv_pce_change)|word(ub_bdv_pce_startplay))goto skip;
 }else if(ub_bdv_avl_state()!=UB_BDV_AVL_IDLE)goto skip;
 /* the id can only change through Close, which needs MMEX: belt and braces */
 if(!ub_bdv_mm_ready())goto skip;
#ifdef UB_HOST_TEST
 gate_depth=1;
#endif
 return 0;
skip:
 pthread_mutex_unlock(ub_bdv_mmex_mutex);
 return -1;
}
void ub_bdv_mm_leave(void){
#ifdef UB_HOST_TEST
 gate_depth=0;
#endif
 pthread_mutex_unlock(ub_bdv_mmex_mutex);
}
