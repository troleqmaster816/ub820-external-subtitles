/* Native-clock adapter tests (hosts/bdv/precision_source.c with the real MM gate, hosts/bdv/mm_gate.c). No live
 * target APIs or sockets; real threads only in the Close cases. Cases (UB820_TEST_CASE names them):
 *   precision_requests          a sample only through the gate, in admissible MM states and ids; errors leave the
 *                               output untouched
 *   precision_bootstrap         the server thread starts on a natural callback, once; its identity line
 *   precision_pause_and_wake    the exact native pause predicate; notifications and clock changes only wake
 *   precision_ids               only ids API_Open can assign are used
 *   precision_close_passthrough API_Close's argument, result and errno pass through; its two log lines
 *   precision_close_waits_inflight  a request in the native call holds Close back until it returns
 *   precision_close_bounded     a request that never returns cannot hold Close forever
 *   precision_close_stress      requests and repeated Close never overlap a native call with Close
 *   mm_gate_skip_releases_barrier   a gate refusal (MMEX held) still releases the Close barrier
 *   mm_gate_close_holds_mmex    Close's caller holds MMEX (stock 0x87700) while a request is counted: the request
 *                               skips and Close's wait ends at once (1-s bound on the wait seam, no sleep)
 *   mm_gate_mmex_held_through_request  MMEX stays held for the whole native call (checked by the fake at two points:
 *                               after it takes the slot, before it replies) and is free after it; stock's own two
 *                               60-s deadlines are not modelled
 *   precision_skip_while_c158   samples fail while 0x8ba158 stays set and recover after its reset
 *   precision_needs_guard       the guard patch refused: no request reaches the fake stock
 * Built three ways: ASan/UBSan, TSan and static ARM under qemu-arm (tests/run_tests.py THREADED). */
#ifndef UB_HOST_TEST
#define UB_HOST_TEST 1
#endif
#define _GNU_SOURCE
#define UB_PRECISION_SOURCE_TEST
/* Short bound so the timeout case runs quickly; the logic is the same. */
#define UB_PRECISION_CLOSE_WAIT_MS 200u
#define UB_PRECISION_CLOSE_POLL_US 1000u
/* Closes against a spinning request thread (the TSan and ARM builds set fewer: tests/run_tests.py THREADED) */
#ifndef UB_PRECISION_STRESS_CLOSES
#define UB_PRECISION_STRESS_CLOSES 20000
#endif
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/eventfd.h>
#include <time.h>
#include <unistd.h>
static int failures;
#define UB_CASE_TEST "subtitle_precision_source_test"
#define UB_CASE_LIMIT_S 20u
#include "tests/ub_test_case.h"
#define CHECK(c) do{if(!(c)){printf("FAIL subtitle_precision_source_test:%d: %s\n",__LINE__,#c);__atomic_add_fetch(&failures,1,__ATOMIC_SEQ_CST);}}while(0)
/* seams: the server thread's creation and wake, Close's poll, and the gate's MMEX calls */
int precision_test_pthread_create(pthread_t *,const pthread_attr_t *,void *(*)(void *),void *);
int precision_test_pthread_detach(pthread_t);
int precision_test_eventfd(unsigned int,int);
ssize_t precision_test_write(int,const void *,size_t);
static int pst_usleep(useconds_t);
static int pst_trylock(pthread_mutex_t *);
static int pst_lock(pthread_mutex_t *);
#define pthread_create precision_test_pthread_create
#define pthread_detach precision_test_pthread_detach
#define eventfd precision_test_eventfd
#define write precision_test_write
#define usleep pst_usleep
#include "hosts/bdv/precision_source.c"
#undef pthread_create
#undef pthread_detach
#undef eventfd
#undef write
#undef usleep
#define pthread_mutex_trylock pst_trylock
#define pthread_mutex_lock pst_lock
#include "hosts/bdv/mm_gate.c"
#undef pthread_mutex_trylock
#undef pthread_mutex_lock
/* external audio's part of API_Close (hosts/bdv/audio_hooks.c): order and arguments recorded */
static int audio_enter_calls,audio_leave_calls;static uint32_t audio_leave_id,audio_leave_rc;
static unsigned host_starts,host_stops,host_stream;
int ub_bdv_audio_start(void){host_starts++;return 0;}
void ub_bdv_audio_stop(void){host_stops++;}
void ub_ah_announce(uint32_t stream){host_stream=stream;}
void ub_bdv_audio_close_enter(void){audio_enter_calls++;}
void ub_bdv_audio_close_leave(uint32_t id,uint32_t rc){audio_leave_calls++;audio_leave_id=id;audio_leave_rc=rc;}
#include "tests/platform/log/log_demux.h"   /* channel "bdv" of the one RAM log (UB_LOG_FILE: the job's own) */
static char bdv_log[1<<16];
static const char *bdv_lines(const char *channel){(void)ub_test_log_channel(UB_LOG_FILE,channel,bdv_log,sizeof bdv_log);return bdv_log;}

static int get_calls,get_rc,change_id,change_state,original_calls,original_active;
static int create_calls,create_failure,detach_calls,serve_calls;
static int eventfd_calls,eventfd_failure,event_writes,event_eintr,event_eagain,notify_calls;
static uint32_t mm_id=0x1234,mm_state=3,pce_state=6,expect_id=0x1234;
static void *(*created_entry)(void *);
static void *created_arg;
/* Close barrier fixtures (shared with a second thread: atomics only). */
static int get_block,get_entered,close_active,close_calls,close_saw_closing,close_errno_in;
static uint32_t close_id_in;
/* the gate's stock words (mm_gate.h) */
static pthread_mutex_t mmex=PTHREAD_MUTEX_INITIALIZER,avl=PTHREAD_MUTEX_INITIALIZER;
static uint32_t slot,avl_req,apireq,c158,c148;static uint16_t guard_site;
/* two points inside the fake stock request: the slot taken, then the reply (mm_gate_mmex_held_through_request) */
static int two_phases,phase_one_held,phase_two_held;
static int is_free(pthread_mutex_t *m){int rc=pthread_mutex_trylock(m);if(!rc)pthread_mutex_unlock(m);return !rc;}

static int native_get(uint32_t id,uint32_t *out){
 __atomic_add_fetch(&get_calls,1,__ATOMIC_SEQ_CST);CHECK(!original_active&&id==expect_id);
 /* Never while stock API_Close runs: that is the teardown race. */
 CHECK(!__atomic_load_n(&close_active,__ATOMIC_SEQ_CST));
 __atomic_store_n(&get_entered,1,__ATOMIC_SEQ_CST);
 if(two_phases){
  __atomic_store_n(&slot,1,__ATOMIC_SEQ_CST);phase_one_held=!is_free(&mmex);   /* set_queue: the slot is ours */
  __atomic_store_n(&slot,0,__ATOMIC_SEQ_CST);phase_two_held=!is_free(&mmex);   /* get_req_res: the reply */
 }
 while(__atomic_load_n(&get_block,__ATOMIC_SEQ_CST))usleep(200);
 out[0]=0x11223344;out[1]=0x55667788; /* Writes even on error, like stock. */
 if(change_id)mm_id=0x5678;
 if(change_state)mm_state=(uint32_t)change_state;
 return get_rc;
}
static uint32_t original_close(uint32_t id){
 uint32_t out[2]={0xaaaaaaaa,0xbbbbbbbb};int before=__atomic_load_n(&get_calls,__ATOMIC_SEQ_CST);
 __atomic_store_n(&close_active,1,__ATOMIC_SEQ_CST);
 close_calls++;close_id_in=id;close_errno_in=errno;
 close_saw_closing=__atomic_load_n(&source_closing,__ATOMIC_SEQ_CST)==1;
 /* external audio entered the gate before the original, and leaves only after it */
 CHECK(audio_enter_calls>audio_leave_calls);
 /* A request attempted during Close is refused without a native call. */
 CHECK(precision_native_time(out)<0&&__atomic_load_n(&get_calls,__ATOMIC_SEQ_CST)==before);
 CHECK(out[0]==0xaaaaaaaau&&out[1]==0xbbbbbbbbu);
 __atomic_store_n(&close_active,0,__ATOMIC_SEQ_CST);
 errno=EXDEV;return 0x91000122u;
}
static void *request_thread(void *unused){
 uint32_t out[2];(void)unused;return (void *)(intptr_t)precision_native_time(out);
}
static void *close_thread(void *unused){
 (void)unused;return (void *)(uintptr_t)ub_hook_api_close(0x1234);
}
static int stress_stop;
static void *stress_requests(void *unused){
 uint32_t out[2];int n=0;(void)unused;
 while(!__atomic_load_n(&stress_stop,__ATOMIC_SEQ_CST)){(void)precision_native_time(out);n++;}
 return (void *)(intptr_t)n;
}
static uint32_t stress_close(uint32_t id){
 (void)id;__atomic_store_n(&close_active,1,__ATOMIC_SEQ_CST);
 for(volatile int spin=0;spin<200;spin++){}
 __atomic_store_n(&close_active,0,__ATOMIC_SEQ_CST);return 0;
}
static void original_callback(const uint32_t *info){
 original_active=1;original_calls++;CHECK(info&&info[0]==77);original_active=0;
}
int precision_test_pthread_create(pthread_t *thread,const pthread_attr_t *attr,void *(*fn)(void *),void *arg){
 int inherit,policy;struct sched_param sched;sigset_t mask;
 create_calls++;CHECK(attr);
 CHECK(!pthread_attr_getinheritsched(attr,&inherit)&&inherit==PTHREAD_EXPLICIT_SCHED);
 CHECK(!pthread_attr_getschedpolicy(attr,&policy)&&policy==SCHED_OTHER);
 CHECK(!pthread_attr_getschedparam(attr,&sched)&&sched.sched_priority==0);
 CHECK(!pthread_sigmask(SIG_SETMASK,0,&mask)&&sigismember(&mask,SIGUSR1)==1&&sigismember(&mask,SIGUSR2)==1);
 CHECK(!sigismember(&mask,SIGSEGV)&&!sigismember(&mask,SIGBUS));
 CHECK(!sigismember(&mask,SIGILL)&&!sigismember(&mask,SIGFPE));
 CHECK(!sigismember(&mask,SIGTRAP)&&!sigismember(&mask,SIGABRT));
 /* This stub saves the entry for explicit execution AFTER the native hook
  * returns; it cannot accidentally run a synchronous query in the callback. */
 CHECK(!original_active);
 if(create_failure)return 11;
 *thread=123;created_entry=fn;created_arg=arg;return 0;
}
int precision_test_pthread_detach(pthread_t thread){CHECK(thread==123);detach_calls++;return 0;}
int precision_test_eventfd(unsigned int value,int flags){
 eventfd_calls++;CHECK(value==0&&flags==(EFD_NONBLOCK|EFD_CLOEXEC));
 if(eventfd_failure){errno=EMFILE;return -1;}return 1234;
}
ssize_t precision_test_write(int fd,const void *p,size_t size){
 const uint64_t *one=p;event_writes++;CHECK(fd==1234&&size==8&&*one==1);
 if(event_eintr){event_eintr=0;errno=EINTR;return -1;}
 if(event_eagain){errno=EAGAIN;return -1;}
 return (ssize_t)size;
}
static void original_notify(const uint32_t *info){
 notify_calls++;CHECK(info&&info[0]==2&&info[4]==1);errno=EDOM;
}
void ub_precision_source_serve(int (*get)(uint32_t[2]),int (*paused)(uint32_t *),int fd){
 uint32_t generation=0;CHECK(paused&&paused(&generation)==0&&generation!=0);
 CHECK(fd==(eventfd_failure?-1:1234));
 uint32_t out[2]={0,0};serve_calls++;CHECK(!original_active);CHECK(!get(out));
 CHECK(out[0]==0x11223344&&out[1]==0x55667788);
}

/* ---- the Close/MMEX interleaving (mm_gate_close_holds_mmex) ----
 * The request stops at the gate's MMEX call until Close is in its wait; Close's wait seam then waits, at most 1 s,
 * for the request to leave. A gate that blocked on MMEX would hold Close's wait past that bound. */
static int seam_close,r_at_mmex,close_waiting,close_quick,close_slow;
static long long now_ms(void){struct timespec t;clock_gettime(CLOCK_MONOTONIC,&t);return t.tv_sec*1000LL+t.tv_nsec/1000000;}
static int wait_flag(int *flag,long long ms){
 long long end=now_ms()+ms;
 while(!__atomic_load_n(flag,__ATOMIC_SEQ_CST)){if(now_ms()>end)return 0;sched_yield();}
 return 1;
}
static void mmex_seam(pthread_mutex_t *m){
 if(m!=&mmex||!__atomic_load_n(&seam_close,__ATOMIC_SEQ_CST))return;
 __atomic_store_n(&r_at_mmex,1,__ATOMIC_SEQ_CST);
 (void)wait_flag(&close_waiting,1000);
}
static int pst_trylock(pthread_mutex_t *m){mmex_seam(m);return pthread_mutex_trylock(m);}
static int pst_lock(pthread_mutex_t *m){mmex_seam(m);return pthread_mutex_lock(m);}
static int pst_usleep(useconds_t us){
 if(!__atomic_load_n(&seam_close,__ATOMIC_SEQ_CST))return usleep(us);
 if(!__atomic_load_n(&close_waiting,__ATOMIC_SEQ_CST)){
  long long end=now_ms()+1000;
  __atomic_store_n(&close_waiting,1,__ATOMIC_SEQ_CST);
  while(__atomic_load_n(&source_requests,__ATOMIC_SEQ_CST)&&now_ms()<=end)sched_yield();
  __atomic_store_n(__atomic_load_n(&source_requests,__ATOMIC_SEQ_CST)?&close_slow:&close_quick,1,__ATOMIC_SEQ_CST);
 }
 return 0;
}

static void reset_get(void){
 mm_id=0x1234;expect_id=0x1234;mm_state=3;pce_state=6;get_calls=get_rc=change_id=change_state=0;get_block=0;get_entered=0;
 ub_native_get_media_time=native_get;ub_precision_mm_id=&mm_id;ub_precision_mm_state=&mm_state;
 ub_precision_pce_state=&pce_state;
 slot=avl_req=apireq=c158=c148=0;guard_site=UB_BDV_MM_GUARD;two_phases=phase_one_held=phase_two_held=0;
 ub_bdv_mmex_mutex=&mmex;ub_bdv_avl_mutex=&avl;ub_bdv_mm_slot=&slot;ub_bdv_avl_req=&avl_req;ub_bdv_avl_apireq=&apireq;
 ub_bdv_pce_change=&c158;ub_bdv_pce_startplay=&c148;ub_bdv_mm_guard_site=&guard_site;ub_bdv_mm_set_wedged(0);
}
static void unchanged(const uint32_t *v){CHECK(v[0]==0xaaaaaaaau&&v[1]==0xbbbbbbbbu);}

static void precision_requests(void){
 uint32_t out[2];
 reset_get();out[0]=0;out[1]=0;CHECK(!precision_native_time(out));CHECK(get_calls==1&&out[0]==0x11223344&&out[1]==0x55667788);
 CHECK(is_free(&mmex)&&!source_requests);   /* MMEX released after the request */
 for(unsigned state=0;state<=15;state++){
  int admissible=state>=2&&state<=11&&state!=9&&state!=11;
  reset_get();mm_state=state;out[0]=0xaaaaaaaa;out[1]=0xbbbbbbbb;
  CHECK((precision_native_time(out)==0)==admissible);CHECK(get_calls==admissible);
  if(!admissible)unchanged(out);
 }
 reset_get();mm_id=0;out[0]=0xaaaaaaaa;out[1]=0xbbbbbbbb;CHECK(precision_native_time(out)<0&&!get_calls);unchanged(out);
 reset_get();ub_native_get_media_time=0;CHECK(precision_native_time(out)<0&&!get_calls);unchanged(out);
 reset_get();ub_precision_mm_id=0;CHECK(precision_native_time(out)<0&&!get_calls);unchanged(out);
 reset_get();ub_precision_mm_state=0;CHECK(precision_native_time(out)<0&&!get_calls);unchanged(out);
 reset_get();CHECK(precision_native_time(0)<0&&!get_calls);
 for(int rc=-1;rc<=1;rc+=2){reset_get();get_rc=rc;out[0]=0xaaaaaaaa;out[1]=0xbbbbbbbb;CHECK(precision_native_time(out)<0&&get_calls==1);unchanged(out);}
 reset_get();change_id=1;out[0]=0xaaaaaaaa;out[1]=0xbbbbbbbb;CHECK(precision_native_time(out)<0&&get_calls==1);unchanged(out);
 for(int state=9;state<=11;state+=2){reset_get();change_state=state;CHECK(precision_native_time(out)<0);unchanged(out);}
 reset_get();change_state=3;CHECK(!precision_native_time(out)); /* A valid state transition is not a fabricated clock error. */
 /* every gate refusal is a failed sample with the output untouched and MMEX free */
 reset_get();slot=1;out[0]=0xaaaaaaaa;out[1]=0xbbbbbbbb;CHECK(precision_native_time(out)<0&&!get_calls);unchanged(out);
 reset_get();avl_req=1u<<25;CHECK(precision_native_time(out)<0&&!get_calls);unchanged(out);
 reset_get();c148=1;CHECK(precision_native_time(out)<0&&!get_calls&&is_free(&mmex)&&!source_requests);unchanged(out);
}
/* external audio's title clock (ub_bdv_title_clock): -1 before the first title record, then each record's low word with
 * its count; the count never reads 0 again after a wrap */
static void precision_title_clock(void){
 uint32_t info[6]={100,0,0,0,0,0},lo=0,tick=0;
 reset_get();ub_original_clock_callback=0;
 __atomic_store_n(&source_started,2,__ATOMIC_SEQ_CST);   /* the server exists: the callback starts nothing */
 __atomic_store_n(&source_clock_tick,0,__ATOMIC_SEQ_CST);
 CHECK(ub_bdv_title_clock(&lo,&tick)==-1);
 ub_hook_clock_callback(info);
 CHECK(!ub_bdv_title_clock(&lo,&tick)&&lo==100&&tick==1);
 info[0]=145100;ub_hook_clock_callback(info);
 CHECK(!ub_bdv_title_clock(&lo,&tick)&&lo==145100&&tick==2);
 ub_hook_clock_callback(info);                           /* an unchanged clock is a record too (a pause) */
 CHECK(!ub_bdv_title_clock(&lo,&tick)&&lo==145100&&tick==3);
 __atomic_store_n(&source_clock_tick,0xffffffffu,__ATOMIC_SEQ_CST);
 info[0]=7;ub_hook_clock_callback(info);
 CHECK(!ub_bdv_title_clock(&lo,&tick)&&lo==7&&tick==1);
}
static void precision_bootstrap(void){
 uint32_t info[6]={77,0,0,0,0,0};
 host_starts=host_stops=0;
 unlink(UB_LOG_FILE);
 reset_get();ub_original_clock_callback=original_callback;original_calls=create_calls=detach_calls=serve_calls=0;
 /* Original native behavior always runs, even while the precision source is
  * not ready. Creation failure retries on a later natural invocation. */
 mm_state=9;source_started=0;ub_hook_clock_callback(info);CHECK(original_calls==1&&!create_calls&&!get_calls&&!source_started);
 reset_get();create_failure=1;ub_hook_clock_callback(info);CHECK(original_calls==2&&create_calls==1&&!source_started&&!get_calls);
 create_failure=0;ub_hook_clock_callback(info);CHECK(original_calls==3&&create_calls==2&&source_started==1&&detach_calls==1&&!get_calls);
 ub_hook_clock_callback(info);CHECK(original_calls==4&&create_calls==2&&!get_calls);
 CHECK(!strstr(bdv_lines("bdv"),"API_Close"));
 CHECK(created_entry);if(created_entry)CHECK(!created_entry(created_arg));
 CHECK(source_started==2&&serve_calls==1&&get_calls==1);
 CHECK(host_starts==1&&host_stops==1);
 /* the payload's identity line, once, at the server thread's start */
 {char ch[32],want[128];snprintf(ch,sizeof ch,"bdv[%d]",(int)getpid());
  snprintf(want,sizeof want,"Helper %s build 0x%08x payload external_subtitles_precision_source\n",UB_HELPER_VERSION,(unsigned)UB_BUILD_ID);
  CHECK(!strcmp(bdv_lines(ch),want));}
 ub_hook_clock_callback(info);CHECK(original_calls==5&&create_calls==2&&serve_calls==1&&get_calls==1);
 CHECK(info[0]==77&&info[1]==0); /* Borrowed callback storage was not changed. */
}
static void precision_pause_and_wake(void){
 /* The source uses the exact native pause predicate. STILL and transition
  * states must not be silently treated as pause; no clock query is needed. */
 uint32_t generation=0,old_generation,info[6]={77,0,0,0,0,0};int before,calls;
 reset_get();ub_original_clock_callback=original_callback;source_event_fd=1234;eventfd_failure=0;
 before=get_calls;
 for(uint32_t state=0;state<=0x24;state++){
  pce_state=state;CHECK(precision_native_paused(&generation)==(state==7));
 }
 CHECK(get_calls==before);pce_state=7;mm_state=9;
 CHECK(precision_native_paused(&generation)==-1);mm_state=2;
 CHECK(precision_native_paused(&generation)==-1);mm_state=3;
 ub_precision_pce_state=0;CHECK(precision_native_paused(&generation)==-1);
 ub_precision_pce_state=&pce_state;CHECK(precision_native_paused(0)==-1);
 /* A native pause/resume/title notification only wakes. Original behavior
  * is preserved first, including errno, and borrowed words stay intact. */
 uint32_t notification[14]={2,0,0,0,1,[13]=9};int writes=event_writes;
 ub_original_notify_callback=original_notify;old_generation=source_generation;notify_calls=0;
 event_eintr=1;errno=0;ub_hook_notify_callback(notification);
 CHECK(notify_calls==1&&errno==EDOM&&event_writes==writes+2);
 CHECK(source_generation==old_generation+1&&get_calls==before);
 CHECK(notification[0]==2&&notification[4]==1);
 ub_original_notify_callback=0;notification[0]=0;old_generation=source_generation;
 errno=ERANGE;ub_hook_notify_callback(notification);
 CHECK(source_generation==old_generation&&errno==ERANGE);
 notification[0]=0x1000000;event_eagain=1;ub_hook_notify_callback(notification);
 CHECK(source_generation==old_generation+1&&errno==ERANGE&&get_calls==before);
 CHECK(!host_stream);
 notification[0]=0x200;
 ub_hook_notify_callback(notification);
 CHECK(host_stream==9&&get_calls==before);
 event_eagain=0;
 /* An unchanged EXT position never causes a paused periodic wake; an exact
  * changed position (including high word) wakes, without becoming a sample. */
 source_started=2;ub_hook_clock_callback(info);   /* the position as seen */
 old_generation=source_generation;writes=event_writes;ub_hook_clock_callback(info);
 CHECK(source_generation==old_generation&&event_writes==writes);
 info[1]=1;ub_hook_clock_callback(info);
 CHECK(source_generation==old_generation+1&&event_writes==writes+1&&get_calls==before);
 /* Missing eventfd is handed to transport explicitly: it must keep polling.
  * The worker never publishes or closes an invalid descriptor. */
 pce_state=6;source_event_fd=-1;eventfd_failure=1;calls=eventfd_calls;serve_calls=0;
 CHECK(!precision_source_thread(0));CHECK(eventfd_calls==calls+1&&source_event_fd==-1&&serve_calls==1);
 eventfd_failure=0;
}
/* Only ids API_Open can assign are used: never the API_Close sentinel
 * 0xffffffff (stock compares it equal to itself), nor 0x80000000+. */
static void precision_ids(void){
 static const uint32_t refused[]={0xffffffffu,0x80000000u,0xfffffffeu};
 uint32_t out[2];
 for(unsigned i=0;i<sizeof refused/sizeof *refused;i++){
  reset_get();mm_id=refused[i];out[0]=0xaaaaaaaa;out[1]=0xbbbbbbbb;
  CHECK(precision_native_time(out)<0&&!get_calls);unchanged(out);
 }
 reset_get();mm_id=expect_id=0x7fffffff;CHECK(!precision_native_time(out)&&get_calls==1);
 reset_get();mm_id=expect_id=1;CHECK(!precision_native_time(out)&&get_calls==1);
 /* The sentinel also stops the pause predicate: no pause after Close. */
 reset_get();mm_id=0xffffffffu;pce_state=7;{uint32_t g;CHECK(precision_native_paused(&g)==-1);}
}
/* API_Close hook: argument, result and errno pass through; Close runs with
 * new requests refused; the barrier is open again afterwards. */
static void precision_close_passthrough(void){
 uint32_t rc,out[2];
 unlink(UB_LOG_FILE);
 reset_get();ub_original_api_close=original_close;close_calls=0;
 audio_enter_calls=audio_leave_calls=0;
 errno=ENOSPC;rc=ub_hook_api_close(0x1234);
 CHECK(rc==0x91000122u&&close_calls==1&&close_id_in==0x1234&&close_errno_in==ENOSPC);
 /* one gate, two users: audio saw the same id and the original's result */
 CHECK(audio_enter_calls==1&&audio_leave_calls==1&&audio_leave_id==0x1234&&audio_leave_rc==0x91000122u);
 CHECK(close_saw_closing&&errno==EXDEV&&!source_closing&&!source_requests);
 /* its two lines, enter (the gate closed, nothing in flight) before the exit with the original's result */
 {const char *l=bdv_lines("bdv"),*a=strstr(l,"API_Close(4660) enter, 0 clock requests in flight\n"),*b=strstr(l,"API_Close returned 0x91000122 in ");
  CHECK(a&&b&&a<b&&strstr(b," ms (waited ")&&!strstr(b+1,"API_Close returned"));}
 CHECK(!precision_native_time(out)&&get_calls==1);
 /* No original bound (never on target): fatal code, no crash. */
 ub_original_api_close=0;CHECK(ub_hook_api_close(1)==0x91000121u&&!source_closing);
}
/* A request already in the native call holds Close back until it returns. */
static void precision_close_waits_inflight(void){
 pthread_t request,closer;void *result;int calls_seen;
 unlink(UB_LOG_FILE);
 reset_get();ub_original_api_close=original_close;close_calls=0;
 __atomic_store_n(&get_block,1,__ATOMIC_SEQ_CST);
 CHECK(!pthread_create(&request,0,request_thread,0));
 while(!__atomic_load_n(&get_entered,__ATOMIC_SEQ_CST))usleep(100);
 CHECK(!pthread_create(&closer,0,close_thread,0));
 /* Close is past its gate once its enter line is written; the request is still in flight, so it waits */
 for(int i=0;i<20000&&!strstr(bdv_lines("bdv"),"API_Close(4660) enter, 1 clock requests in flight\n");i++)usleep(500);
 calls_seen=close_calls;CHECK(!calls_seen&&__atomic_load_n(&source_closing,__ATOMIC_SEQ_CST));
 __atomic_store_n(&get_block,0,__ATOMIC_SEQ_CST);
 CHECK(!pthread_join(request,&result)&&(intptr_t)result==0);
 CHECK(!pthread_join(closer,&result)&&(uintptr_t)result==0x91000122u);
 CHECK(close_calls==1&&!source_requests&&!source_closing);
 /* the enter line counted the request in flight when the gate closed */
 CHECK(strstr(bdv_lines("bdv"),"API_Close(4660) enter, 1 clock requests in flight\n"));
}
/* Bounded: a request that never returns cannot hold Close forever. */
static void precision_close_bounded(void){
 pthread_t request,closer;void *result;
 reset_get();ub_original_api_close=original_close;close_calls=0;
 __atomic_store_n(&get_block,1,__ATOMIC_SEQ_CST);
 CHECK(!pthread_create(&request,0,request_thread,0));
 while(!__atomic_load_n(&get_entered,__ATOMIC_SEQ_CST))usleep(100);
 /* The stuck request passed native_get's entry check before Close began;
  * Close proceeds once the bound (200 ms here) expires. */
 CHECK(!pthread_create(&closer,0,close_thread,0));
 CHECK(!pthread_join(closer,&result)&&close_calls==1);
 __atomic_store_n(&get_block,0,__ATOMIC_SEQ_CST);
 CHECK(!pthread_join(request,&result));
 CHECK(!source_requests&&!source_closing);
}
/* Stress: a request thread and repeated Close never overlap a native call
 * with the original Close (native_get checks close_active). */
static void precision_close_stress(void){
 pthread_t request;void *result;
 reset_get();ub_original_api_close=stress_close;
 __atomic_store_n(&stress_stop,0,__ATOMIC_SEQ_CST);
 CHECK(!pthread_create(&request,0,stress_requests,0));
 /* Start the Closes only once the request thread runs, so the two always
  * overlap and the final counts do not depend on scheduling. */
 while(!__atomic_load_n(&get_calls,__ATOMIC_SEQ_CST))sched_yield();
 for(int i=0;i<UB_PRECISION_STRESS_CLOSES;i++)(void)ub_hook_api_close(0x1234);
 printf("precision close stress: %u closes\n",(unsigned)UB_PRECISION_STRESS_CLOSES);
 __atomic_store_n(&stress_stop,1,__ATOMIC_SEQ_CST);
 CHECK(!pthread_join(request,&result)&&(intptr_t)result>0);
 CHECK(!source_requests&&!source_closing&&get_calls>0);
}
/* stock 0x87700 holds MMEX and is about to call API_Close: our request is refused and leaves the barrier */
static void mm_gate_skip_releases_barrier(void){
 uint32_t out[2]={0xaaaaaaaa,0xbbbbbbbb};
 reset_get();
 pthread_mutex_lock(&mmex);
 CHECK(precision_native_time(out)<0&&!get_calls);unchanged(out);
 CHECK(!__atomic_load_n(&source_requests,__ATOMIC_SEQ_CST)&&!source_closing);
 pthread_mutex_unlock(&mmex);
 CHECK(!precision_native_time(out)&&get_calls==1&&!source_requests);
}
static uint32_t refusing_close(uint32_t id){
 (void)id;CHECK(!__atomic_load_n(&source_requests,__ATOMIC_SEQ_CST));close_calls++;return 0;
}
static void mm_gate_close_holds_mmex(void){
 pthread_t request;void *result;
 reset_get();ub_original_api_close=refusing_close;close_calls=0;
 r_at_mmex=close_waiting=close_quick=close_slow=0;
 pthread_mutex_lock(&mmex);   /* 0x87700: MMEX first, then API_Close */
 __atomic_store_n(&seam_close,1,__ATOMIC_SEQ_CST);
 CHECK(!pthread_create(&request,0,request_thread,0));
 CHECK(wait_flag(&r_at_mmex,5000));   /* counted past the barrier, at the gate's MMEX call */
 CHECK(ub_hook_api_close(0x1234)==0&&close_calls==1);
 pthread_mutex_unlock(&mmex);
 CHECK(!pthread_join(request,&result)&&(intptr_t)result==-1);
 __atomic_store_n(&seam_close,0,__ATOMIC_SEQ_CST);
 /* Close's wait ended once the request left: it never waited on a request that holds nothing */
 CHECK(close_quick&&!close_slow);
 CHECK(!get_calls&&!source_requests&&!source_closing&&is_free(&mmex));
}
static void mm_gate_mmex_held_through_request(void){
 uint32_t out[2];
 reset_get();two_phases=1;
 CHECK(!precision_native_time(out)&&get_calls==1);
 /* MMEX held at both points of the fake request and free after it (not a model of stock's deadlines) */
 CHECK(phase_one_held&&phase_two_held&&is_free(&mmex));
}
static void precision_skip_while_c158(void){
 uint32_t out[2]={0xaaaaaaaa,0xbbbbbbbb};
 reset_get();c158=1;   /* a dropped stock change: 0x8ba158 stays set until the reset 0xc135c */
 for(int i=0;i<5;i++){CHECK(precision_native_time(out)<0);unchanged(out);}
 CHECK(!get_calls&&is_free(&mmex)&&!source_requests);
 c158=0;   /* the reset */
 CHECK(!precision_native_time(out)&&get_calls==1&&out[0]==0x11223344u);
}
static void precision_needs_guard(void){
 uint32_t out[2]={0xaaaaaaaa,0xbbbbbbbb};
 reset_get();guard_site=UB_BDV_MM_GUARD_STOCK;   /* the loader refused the guard unit, the payload runs */
 for(int i=0;i<3;i++){CHECK(precision_native_time(out)<0);unchanged(out);}
 CHECK(!get_calls&&is_free(&mmex)&&!source_requests);
}
int main(void){
 unlink(UB_LOG_FILE);
 UB_CASE(0,precision_requests);
 UB_CASE(0,precision_bootstrap);
 UB_CASE(0,precision_pause_and_wake);
 UB_CASE(0,precision_ids);
 UB_CASE(0,precision_close_passthrough);
 UB_CASE(0,precision_close_waits_inflight);
 UB_CASE(0,precision_close_bounded);
 UB_CASE(0,precision_close_stress);
 UB_CASE(0,mm_gate_skip_releases_barrier);
 UB_CASE(0,mm_gate_close_holds_mmex);
 UB_CASE(0,mm_gate_mmex_held_through_request);
 UB_CASE(0,precision_skip_while_c158);
 UB_CASE(0,precision_needs_guard);
 UB_CASE(0,precision_title_clock);
 if(ub_case_finish())return 1;
 printf("subtitle_precision_source_test %s\n",failures?"FAILED":"passed: samples only through the MM gate; Close barrier, MMEX and guard cases");return failures?1:0;
}
