/* A native-media-time source in apl_bdv. The loader verifies the exact
 * executable and hook bytes and initializes every binding before publishing
 * the branch. No constructors or target API calls occur in the bootstrap.
 *
 * The EXT timer callback and an audio playlist open share one thread bootstrap.
 * The timer interval, native registration and original callback remain unchanged.
 * The independent server thread requests fresh title time through the public
 * synchronous MM API, which serializes the underlying PCE/AVD query on its
 * existing owner thread. Never issue that synchronous request from a native
 * callback: the caller can still hold the PCE event/callback mutexes.
 * Every request passes the MM gate (mm_gate.h) first: with MMEX held by trylock,
 * the slot free, no stream change or StartPlay pending and the guard patch in
 * place; any refusal is a failed sample, and the transport keeps its estimate.
 *
 * Teardown: stock API_Close (0x66e9c) sets
 * the MM id to 0xffffffff, runs Close, then sets the MM worker state to Exit
 * (3) and joins the worker without a timeout. The API queue (0x75cd4) stores
 * state 2 for a new request without checking for Exit, so a request of ours
 * that reaches the queue at that moment revives the worker after Exit and the
 * join never returns: apl_bdv hangs on a black screen. Stock issues these
 * requests only from the thread that also calls API_Close; ours is a second
 * thread. Two guards close this:
 *   - only ids that API_Open can assign (1..0x7fffffff) are used, never the
 *     0xffffffff Close sentinel nor 0 (no MM opened yet);
 *   - ub_hook_api_close stops new requests and waits for the ones in flight
 *     before stock Close starts. A request in flight is served by the MM
 *     worker as usual (stock would queue Close behind it anyway), so the wait
 *     ends; its bound only exceeds both stock 60 s queue waits.
 *
 * Log: channel "bdv" of the one RAM log (platform/log,
 * by path, no lock): the payload's identity line at the server thread's
 * start, and two lines per API_Close, the enter line after the request gate
 * is closed (with the requests then in flight) and the exit line after the
 * original returned; errno is kept across both.
 */
#include <stdint.h>
#include <errno.h>
#include <sys/eventfd.h>
#include <unistd.h>
#ifdef UB_PRECISION_SOURCE_TEST
extern void ub_precision_source_serve(int (*get)(uint32_t[2]),int (*paused)(uint32_t *),int event_fd);
#else
#include "platform/bus/clock/precision_transport.h"
#endif

#include "platform/os/payload_thread.h"
#include "platform/os/payload_time.h"
#include "platform/log/log.h"
#include "generated/build_info.h"
#include "hosts/bdv/bdv.h"

void (*ub_original_clock_callback)(const uint32_t *);
void (*ub_original_notify_callback)(const uint32_t *);
uint32_t (*ub_original_api_close)(uint32_t);
int (*ub_native_get_media_time)(uint32_t,uint32_t *);
volatile uint32_t *ub_precision_pce_state;
/* GLL Layer 1 (IOSDC) surface pointer, nonzero once BDROM_AVL_DFBInit opened
 * the layer: +0x450 of GLL's state block, 1.82 0x926a80, 1.85 0x926b70. */
volatile uint32_t *ub_gll_layer1_surface;

/* 0 not started, 1 thread creation in progress, 2 resident server started.
 * A failed pthread_create returns to 0 and can retry on the next natural
 * callback. Once a server exists, it owns reconnect/retry for this process's
 * lifetime; no forced cancellation or payload unloading is safe here. */
static uint32_t source_started;
/* The published descriptor remains open for the payload/process lifetime:
 * closing/reusing it while a native callback writes would be unsafe. Only
 * the server creates it, before entering the transport loop. The event
 * counter carries meaning; eventfd coalesces wakeups without losing epochs. */
static int source_event_fd=-1;
static uint32_t source_generation=1,source_clock_seen,source_clock_lo,source_clock_hi;
/* records seen (0: none yet); bumped after the low word is stored, read around it (ub_bdv_title_clock) */
static uint32_t source_clock_tick;
/* Close barrier: source_closing is set for the whole of stock API_Close,
 * source_requests counts native time requests that passed the barrier. Both
 * sides use sequentially consistent accesses (store own flag, then read the
 * other's), so a request either sees Close or is seen by it. Every request that
 * passed it decrements on every path, a gate refusal included: stock 0x87700
 * holds MMEX around API_Close, so a request counted just before Close finds
 * MMEX taken, skips and leaves at once, and Close never waits on it. */
static uint32_t source_closing,source_requests;
#ifndef UB_PRECISION_CLOSE_WAIT_MS
#define UB_PRECISION_CLOSE_WAIT_MS 130000u /* > the two stock 60 s queue waits */
#endif
#ifndef UB_PRECISION_CLOSE_POLL_US
#define UB_PRECISION_CLOSE_POLL_US 1000u
#endif
static uint32_t source_read(volatile uint32_t *p){return __atomic_load_n(p,__ATOMIC_ACQUIRE);}
/* the MM session admits a request and the getter is bound (the gate owns the MM state's rules) */
static int source_ready(void){return ub_native_get_media_time&&ub_bdv_mm_ready();}
/* Transport contract: zero supplies a valid little-endian two-word 45000-Hz
 * title-media time. On error, the caller's output is left untouched. The
 * native API copies its output even on some error paths, so querying into a
 * local buffer and checking its return value is mandatory. */
static int precision_native_time(uint32_t ticks[2]){
 uint32_t id,value[2]={0,0};int rc=-1;
 if(!ticks)return -1;
 __atomic_add_fetch(&source_requests,1,__ATOMIC_SEQ_CST);
 if(!__atomic_load_n(&source_closing,__ATOMIC_SEQ_CST)&&ub_native_get_media_time&&ub_bdv_mm_enter(UB_BDV_MM_MEDIA_TIME)==0){
  /* MMEX is held from here to the leave: exactly one request, no other lock */
  id=ub_bdv_mm_open_id();
  /* the id read for the request must itself be an open one, and still the same after it */
  if(id&&!ub_native_get_media_time(id,value)&&ub_bdv_mm_ready()&&source_read(ub_precision_mm_id)==id){
   ticks[0]=value[0];ticks[1]=value[1];rc=0;
  }
  ub_bdv_mm_leave();
 }
 __atomic_sub_fetch(&source_requests,1,__ATOMIC_SEQ_CST);
 return rc;
}
/* Stock API_Close(mm_id), called on the APL control thread (API_EXT_Close
 * 0x67b7c from the state machine 0x506f8), never on the MM worker that serves
 * our requests, so waiting here cannot wait on itself. New requests are
 * refused from the first store; requests already past the barrier finish
 * before Close sets the sentinel and queues its own command. The original's
 * arguments, result and errno are passed through. */
static uint32_t close_ms(void){uint64_t t=0;(void)ub_payload_now_ms(&t);return (uint32_t)t;}
uint32_t ub_hook_api_close(uint32_t id){
 int saved=errno;uint32_t rc,entered,waited,called,took;
 __atomic_store_n(&source_closing,1,__ATOMIC_SEQ_CST);
 /* external audio's readers leave their waits: no copy while stock closes (one gate, two users) */
 ub_bdv_audio_close_enter();
 /* the requests that passed the gate before it closed, sampled once it is closed */
 ub_log_line("bdv","API_Close(%u) enter, %u clock requests in flight",(unsigned)id,
             (unsigned)__atomic_load_n(&source_requests,__ATOMIC_SEQ_CST));
 entered=close_ms();
 /* A poll count, not a clock: the bound holds even without a usable clock,
  * and sleeping longer than asked only lengthens a never-expected wait. */
 for(uint32_t polls=0;__atomic_load_n(&source_requests,__ATOMIC_SEQ_CST)&&
     polls<UB_PRECISION_CLOSE_WAIT_MS*1000u/UB_PRECISION_CLOSE_POLL_US;polls++)usleep(UB_PRECISION_CLOSE_POLL_US);
 called=close_ms();waited=called-entered;
 errno=saved;
 rc=ub_original_api_close?ub_original_api_close(id):0x91000121u; /* BDROM_MM_E_FATAL */
 saved=errno;took=close_ms()-called;
 ub_bdv_audio_close_leave(id,rc);
 /* After Close the id is the sentinel: source_ready refuses until an Open. */
 __atomic_store_n(&source_closing,0,__ATOMIC_SEQ_CST);
 /* in: the original's own time; waited: the in-flight requests' before it */
 ub_log_line("bdv","API_Close returned 0x%08x in %u ms (waited %u ms)",(unsigned)rc,(unsigned)took,(unsigned)waited);
 errno=saved;return rc;
}
static int precision_native_paused(uint32_t *generation){
 uint32_t before,after,state;
 if(!generation)return -1;
 do {
  before=__atomic_load_n(&source_generation,__ATOMIC_ACQUIRE);
  state=ub_precision_pce_state?source_read(ub_precision_pce_state):0;
  after=__atomic_load_n(&source_generation,__ATOMIC_ACQUIRE);
 }while(before!=after);
 *generation=after;
 if(!ub_precision_pce_state||!source_ready()||source_read(ub_precision_mm_state)==2)return -1;
 /* Native PauseOff calls 0xb5270, whose exact predicate is state==7.
  * State8 is disc STILL (0xb5258), explicitly separate from PauseOnOff.
  * Other states do not authorize sleeping: normal play, title menus and
  * transitions keep the normal request behavior. Never infer pause from
  * an unchanged media timestamp or from the MM readiness enum. MM state2
  * is explicitly called TERMINATE by stock 0x73874: a residual PCE7 there
  * must not authorize sleeping, even though the time getter admits it. */
 return state==7;
}
static void precision_source_changed(void){
 uint64_t one=1;int fd;ssize_t rc;
 __atomic_fetch_add(&source_generation,1,__ATOMIC_RELEASE);
 fd=__atomic_load_n(&source_event_fd,__ATOMIC_ACQUIRE);
 if(fd<0)return;
 do {rc=write(fd,&one,sizeof(one));}while(rc<0&&errno==EINTR);
 /* EAGAIN means a previous event already makes the descriptor readable.
  * No queue operation, allocation or blocking native API belongs here. */
}
static void *precision_source_thread(void *unused){
 int fd;(void)unused;
 /* Log the payload identity once on the resident thread before starting audio or serving clock requests. */
 (void)ub_log_payload_identity("bdv","external_subtitles_precision_source",UB_HELPER_VERSION,(unsigned)UB_BUILD_ID);
 fd=eventfd(0,EFD_NONBLOCK|EFD_CLOEXEC);
 if(fd>=0)__atomic_store_n(&source_event_fd,fd,__ATOMIC_RELEASE);
 __atomic_store_n(&source_started,2,__ATOMIC_RELEASE);
 (void)ub_bdv_audio_start();
 /* The transport must retain polling when eventfd creation failed. */
 ub_precision_source_serve(precision_native_time,precision_native_paused,fd);
 ub_bdv_audio_stop();
 /* A server that returns must not be respawned from every video callback.
  * The transport owns its retry policy and this payload remains resident. */
 return 0;
}
static void precision_source_bootstrap(void){
 uint32_t expected=0;pthread_t thread;
 if(!source_ready()||!__atomic_compare_exchange_n(&source_started,&expected,1,0,__ATOMIC_ACQ_REL,__ATOMIC_ACQUIRE))return;
 if(ub_payload_thread_start(&thread,precision_source_thread,0)){
  __atomic_store_n(&source_started,0,__ATOMIC_RELEASE);return;
 }
 /* Failure to detach does not justify killing a thread that may own a
  * synchronous native request. Process teardown eventually reclaims it. */
 (void)pthread_detach(thread);
}
void ub_bdv_audio_bootstrap(void){precision_source_bootstrap();}
int ub_bdv_source_started(void){return (int)source_read(&source_started);}
void ub_hook_clock_callback(const uint32_t *info){
 int saved_errno;uint32_t lo,hi,seen;
 if(ub_original_clock_callback)ub_original_clock_callback(info);
 saved_errno=errno;
 if(info){
  /* Callback records are borrowed. Retain only scalar values; do not use
   * atomic64 on ARM32. Concurrent records can cause a harmless extra wake,
   * never an accepted clock sample. Actual samples still use the queued API.
   * An unchanged paused clock does not wake the sleeping server/client. */
  lo=__atomic_exchange_n(&source_clock_lo,info[0],__ATOMIC_RELAXED);
  hi=__atomic_exchange_n(&source_clock_hi,info[1],__ATOMIC_RELAXED);
  seen=__atomic_exchange_n(&source_clock_seen,1,__ATOMIC_RELAXED);
  /* Audio uses this count for busy waits and deferred changes. Keep it nonzero after the first record. */
  if(!__atomic_add_fetch(&source_clock_tick,1,__ATOMIC_RELEASE))__atomic_add_fetch(&source_clock_tick,1,__ATOMIC_RELEASE);
  if(!seen||lo!=info[0]||hi!=info[1])precision_source_changed();
 }
 precision_source_bootstrap();errno=saved_errno;
}
/* The title clock's low word with its count (bdv.h), read as a sequence lock: the count, the word, an acquire fence,
 * the count again, until both counts agree. The writer stores the word, then bumps the count with release, so the word
 * read is at least that of the count reported; one record newer is possible while a callback is storing (the next
 * read then sees a standing clock). No lock, no request. */
int ub_bdv_title_clock(uint32_t *lo,uint32_t *tick){
 uint32_t before,after,value;
 do {
  before=__atomic_load_n(&source_clock_tick,__ATOMIC_ACQUIRE);
  value=__atomic_load_n(&source_clock_lo,__ATOMIC_RELAXED);
  __atomic_thread_fence(__ATOMIC_ACQUIRE);
  after=__atomic_load_n(&source_clock_tick,__ATOMIC_RELAXED);
 }while(before!=after);
 if(!after)return -1;
 *lo=value;*tick=after;return 0;
}
void ub_hook_notify_callback(const uint32_t *info){
 int saved_errno;
 if(ub_original_notify_callback)ub_original_notify_callback(info);
 saved_errno=errno;
 /* Original APL_MEDA_BDV_cb_NotifyInfo (0x626ac) owns this record. Mask0x2
  * reports playback state, but other native notifications include title,
  * speed, boundary and lifecycle changes which must wake a paused client
  * too. A notification is only a wake: it never supplies a clock sample. */
 /* Stock 1.82/1.85 confirmed: mask bit 9 (0x627a2) copies primary
  * audio from byte 0x34 at 0x629f4. Announcement alone cannot settle. */
 if(info&&(info[0]&0x200u))ub_ah_announce(info[13]);
 if(info&&info[0])precision_source_changed();
 errno=saved_errno;
}
