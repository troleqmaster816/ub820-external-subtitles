/* The MM gate (hosts/bdv/mm_gate.c) on the host: fake stock words and real mutexes behind seams that record every
 * lock, log line and clock read. Cases (UB820_TEST_CASE names them):
 *   mm_gate_not_ready            MM id 0, 0x80000000+, the Close sentinel, states 0, 1, 9, 11, 12, an unknown kind:
 *                                -1 with MMEX never touched
 *   mm_gate_mmex_held            MMEX held by another thread: -1 at once (the holder lets go after 1 s at the latest)
 *   mm_gate_slot_busy            the MM slot taken: -1, MMEX free after
 *   mm_gate_bit25                0xb3a590 bits 25..29 each: -1 for both kinds; bits 24 and 30: admitted
 *   mm_gate_apireq               0xb3a45c & 0x8000: -1; its other bits: admitted
 *   mm_gate_startplay            0x8ba148 set: -1
 *   mm_gate_pce_change           0x8ba158 set: -1
 *   mm_gate_select_snapshot_busy the AVL mutex held: SELECT -1 (UNKNOWN), MEDIA_TIME admitted
 *   mm_gate_wedged               the WEDGED latch set: -1; cleared: admitted
 *   mm_gate_clear                all clear: 0 with MMEX held (and the AVL mutex not), leave unlocks
 *   mm_gate_null_binding         each binding NULL: -1, MMEX free (the AVL mutex: SELECT only)
 *   mm_gate_needs_guard          0x75ff8 holding stock 63 6d (the guard unit refused): -1 for both kinds, MMEX free,
 *                                one log line for the process
 *   mm_gate_avl_section_loads_only  between the AVL trylock and its unlock: no lock, log or clock read
 *   mm_gate_avl_states           the snapshot's states from each word
 *   mm_gate_reentry              enter twice on one thread: the test build aborts
 *   mm_gate_ready_again          the MM state or id changes between the first readiness check and MMEX (at the
 *                                trylock seam): -1 for both kinds, MMEX free
 *   mm_gate_relaxed              the audio judge's pre-check: the snapshot's judgement on every row, with no lock, log
 *                                or clock read; bit 28 alone for WEDGED; UNKNOWN / 0 when unbound
 * Built three ways: ASan/UBSan, TSan and static ARM under qemu-arm (tests/run_tests.py THREADED). */
#define _GNU_SOURCE
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#ifndef UB_HOST_TEST
#define UB_HOST_TEST 1
#endif
static int failures;
#define UB_CASE_TEST "mm_gate_test"
#define UB_CASE_LIMIT_S 10u
#include "tests/ub_test_case.h"
#define CHECK(c) do{if(!(c)){printf("FAIL mm_gate_test:%d: %s\n",__LINE__,#c);__atomic_add_fetch(&failures,1,__ATOMIC_SEQ_CST);}}while(0)

/* ---- seams: every lock, log line and clock read of the gate is recorded ---- */
static pthread_mutex_t mmex=PTHREAD_MUTEX_INITIALIZER,avl=PTHREAD_MUTEX_INITIALIZER;
static int in_section,section_events,avl_sections,mmex_calls,log_lines;
/* run once at the gate's MMEX trylock, before it (mm_gate_ready_again) */
static void (*at_mmex)(void);
static char last_log[256];
static void seam_event(void){if(__atomic_load_n(&in_section,__ATOMIC_SEQ_CST))__atomic_add_fetch(&section_events,1,__ATOMIC_SEQ_CST);}
static int gt_trylock(pthread_mutex_t *m){
 int rc;seam_event();
 if(m==&mmex)__atomic_add_fetch(&mmex_calls,1,__ATOMIC_SEQ_CST);
 if(m==&mmex&&at_mmex){void (*f)(void)=at_mmex;at_mmex=0;f();}
 rc=pthread_mutex_trylock(m);
 if(m==&avl&&!rc){__atomic_store_n(&in_section,1,__ATOMIC_SEQ_CST);avl_sections++;}
 return rc;
}
static int gt_lock(pthread_mutex_t *m){
 seam_event();
 if(m==&mmex)__atomic_add_fetch(&mmex_calls,1,__ATOMIC_SEQ_CST);
 return pthread_mutex_lock(m);
}
static int gt_unlock(pthread_mutex_t *m){
 if(m==&avl)__atomic_store_n(&in_section,0,__ATOMIC_SEQ_CST);else seam_event();
 return pthread_mutex_unlock(m);
}
static int gt_clock(clockid_t id,struct timespec *t){seam_event();return clock_gettime(id,t);}
int gt_log(const char *channel,const char *fmt,...){
 va_list ap;seam_event();
 CHECK(!strcmp(channel,"bdv"));
 va_start(ap,fmt);vsnprintf(last_log,sizeof last_log,fmt,ap);va_end(ap);
 log_lines++;return 0;
}
#define pthread_mutex_trylock gt_trylock
#define pthread_mutex_lock gt_lock
#define pthread_mutex_unlock gt_unlock
#define clock_gettime gt_clock
#define ub_log_line gt_log
#include "hosts/bdv/mm_gate.c"
#undef pthread_mutex_trylock
#undef pthread_mutex_lock
#undef pthread_mutex_unlock
#undef clock_gettime
#undef ub_log_line

/* ---- fake stock ---- */
static uint32_t mm_id,mm_state,slot,avl_req,apireq,c158,c148;
static uint16_t guard_site;
static void bind_all(void){
 ub_precision_mm_id=&mm_id;ub_precision_mm_state=&mm_state;ub_bdv_mmex_mutex=&mmex;ub_bdv_avl_mutex=&avl;
 ub_bdv_mm_slot=&slot;ub_bdv_avl_req=&avl_req;ub_bdv_avl_apireq=&apireq;ub_bdv_pce_change=&c158;
 ub_bdv_pce_startplay=&c148;ub_bdv_mm_guard_site=&guard_site;
}
static void reset(void){
 bind_all();
 mm_id=0x1234;mm_state=3;slot=avl_req=apireq=c158=c148=0;guard_site=UB_BDV_MM_GUARD;
 ub_bdv_mm_set_wedged(0);
 __atomic_store_n(&gate.guard_said,0,__ATOMIC_SEQ_CST);
 in_section=section_events=avl_sections=mmex_calls=log_lines=0;last_log[0]=0;
}
/* the test's own probe of a mutex, outside the seams */
static int is_free(pthread_mutex_t *m){int rc=pthread_mutex_trylock(m);if(!rc)pthread_mutex_unlock(m);return !rc;}
static const enum ub_bdv_mm_kind KINDS[]={UB_BDV_MM_MEDIA_TIME,UB_BDV_MM_SELECT};
/* each kind refused, with MMEX free after */
static void refused_both(int line){
 for(unsigned k=0;k<2;k++){
  int rc=ub_bdv_mm_enter(KINDS[k]);
  if(rc==0)ub_bdv_mm_leave();
  if(rc!=-1||!is_free(&mmex)){printf("FAIL mm_gate_test:%d: kind %d admitted or MMEX held (rc %d)\n",line,(int)KINDS[k],rc);failures++;}
 }
}
static void admitted(enum ub_bdv_mm_kind kind,int line){
 int rc=ub_bdv_mm_enter(kind);
 if(rc){printf("FAIL mm_gate_test:%d: kind %d refused\n",line,(int)kind);failures++;return;}
 if(is_free(&mmex)){printf("FAIL mm_gate_test:%d: admitted without MMEX\n",line);failures++;}
 ub_bdv_mm_leave();
 if(!is_free(&mmex)){printf("FAIL mm_gate_test:%d: MMEX held after leave\n",line);failures++;}
}
static long long now_ms(void){struct timespec t;clock_gettime(CLOCK_MONOTONIC,&t);return t.tv_sec*1000LL+t.tv_nsec/1000000;}
/* a bounded wait for another thread's flag (no timing assumption: the bound only ends a broken run) */
static int wait_flag(int *flag,long long ms){
 long long end=now_ms()+ms;
 while(!__atomic_load_n(flag,__ATOMIC_SEQ_CST)){if(now_ms()>end)return 0;sched_yield();}
 return 1;
}

static void mm_gate_not_ready(void){
 static const uint32_t ids[]={0,0x80000000u,0xffffffffu,0xfffffffeu};
 static const uint32_t states[]={0,1,9,11,12,0xffffffffu};
 for(unsigned i=0;i<sizeof ids/sizeof *ids;i++){reset();mm_id=ids[i];refused_both(__LINE__);CHECK(!mmex_calls&&!ub_bdv_mm_ready()&&!ub_bdv_mm_open_id());}
 for(unsigned i=0;i<sizeof states/sizeof *states;i++){reset();mm_state=states[i];refused_both(__LINE__);CHECK(!mmex_calls&&!ub_bdv_mm_ready());}
 reset();CHECK(ub_bdv_mm_enter((enum ub_bdv_mm_kind)0)==-1&&ub_bdv_mm_enter((enum ub_bdv_mm_kind)3)==-1&&!mmex_calls);
 /* the admissible ends: 2, 10 and ids 1, 0x7fffffff */
 reset();mm_state=2;CHECK(ub_bdv_mm_ready());reset();mm_state=10;CHECK(ub_bdv_mm_ready());
 reset();mm_id=1;CHECK(ub_bdv_mm_open_id()==1);reset();mm_id=0x7fffffff;CHECK(ub_bdv_mm_open_id()==0x7fffffffu);
}
/* MMEX held by a key command or Close: the gate never waits for it */
static int holder_locked,holder_release,holder_timed_out;
static void *holder(void *unused){
 (void)unused;
 pthread_mutex_lock(&mmex);
 __atomic_store_n(&holder_locked,1,__ATOMIC_SEQ_CST);
 /* lets go once the gate answered, or after 1 s (a gate that waits for MMEX gets it then) */
 if(!wait_flag(&holder_release,1000))__atomic_store_n(&holder_timed_out,1,__ATOMIC_SEQ_CST);
 pthread_mutex_unlock(&mmex);
 return 0;
}
static void mm_gate_mmex_held(void){
 for(unsigned k=0;k<2;k++){
  pthread_t t;int rc;
  reset();holder_locked=holder_release=holder_timed_out=0;
  CHECK(!pthread_create(&t,0,holder,0));
  CHECK(wait_flag(&holder_locked,5000));
  rc=ub_bdv_mm_enter(KINDS[k]);
  __atomic_store_n(&holder_release,1,__ATOMIC_SEQ_CST);
  CHECK(!pthread_join(t,0));
  CHECK(rc==-1&&!__atomic_load_n(&holder_timed_out,__ATOMIC_SEQ_CST));
  if(rc==0)ub_bdv_mm_leave();
  CHECK(is_free(&mmex));
 }
}
static void mm_gate_slot_busy(void){
 reset();slot=0x8abd00;refused_both(__LINE__);
 reset();slot=0;admitted(UB_BDV_MM_MEDIA_TIME,__LINE__);admitted(UB_BDV_MM_SELECT,__LINE__);
}
static void mm_gate_bit25(void){
 for(unsigned bit=25;bit<=29;bit++){reset();avl_req=1u<<bit;refused_both(__LINE__);}
 reset();avl_req=(1u<<24)|(1u<<30)|1u;admitted(UB_BDV_MM_MEDIA_TIME,__LINE__);admitted(UB_BDV_MM_SELECT,__LINE__);
}
static void mm_gate_apireq(void){
 reset();apireq=0x8000;refused_both(__LINE__);
 reset();apireq=0xffff7fffu;admitted(UB_BDV_MM_MEDIA_TIME,__LINE__);admitted(UB_BDV_MM_SELECT,__LINE__);
}
static void mm_gate_startplay(void){reset();c148=1;refused_both(__LINE__);}
static void mm_gate_pce_change(void){reset();c158=1;refused_both(__LINE__);}
static void mm_gate_select_snapshot_busy(void){
 reset();
 pthread_mutex_lock(&avl);   /* the AVL dispatcher inside a pass */
 CHECK(ub_bdv_avl_state()==UB_BDV_AVL_UNKNOWN);
 CHECK(ub_bdv_mm_enter(UB_BDV_MM_SELECT)==-1&&is_free(&mmex));
 admitted(UB_BDV_MM_MEDIA_TIME,__LINE__);   /* media time never takes the AVL mutex */
 pthread_mutex_unlock(&avl);
 admitted(UB_BDV_MM_SELECT,__LINE__);
}
static void mm_gate_wedged(void){
 reset();ub_bdv_mm_set_wedged(1);refused_both(__LINE__);
 ub_bdv_mm_set_wedged(0);admitted(UB_BDV_MM_MEDIA_TIME,__LINE__);admitted(UB_BDV_MM_SELECT,__LINE__);
}
static void mm_gate_clear(void){
 for(unsigned k=0;k<2;k++){
  reset();
  CHECK(ub_bdv_mm_enter(KINDS[k])==0);
  CHECK(!is_free(&mmex)&&is_free(&avl));   /* MMEX held for the request; the AVL snapshot already released */
  ub_bdv_mm_leave();
  CHECK(is_free(&mmex));
 }
}
static void mm_gate_null_binding(void){
 for(unsigned i=0;i<10;i++){
  reset();
  switch(i){
   case 0:ub_precision_mm_id=0;break; case 1:ub_precision_mm_state=0;break; case 2:ub_bdv_mmex_mutex=0;break;
   case 3:ub_bdv_mm_slot=0;break; case 4:ub_bdv_avl_req=0;break; case 5:ub_bdv_avl_apireq=0;break;
   case 6:ub_bdv_pce_change=0;break; case 7:ub_bdv_pce_startplay=0;break; case 8:ub_bdv_mm_guard_site=0;break;
   default:ub_bdv_avl_mutex=0;break;
  }
  if(i<9)refused_both(__LINE__);
  else{CHECK(ub_bdv_mm_enter(UB_BDV_MM_SELECT)==-1&&is_free(&mmex)&&ub_bdv_avl_state()==UB_BDV_AVL_UNKNOWN);admitted(UB_BDV_MM_MEDIA_TIME,__LINE__);}
 }
}
static void mm_gate_needs_guard(void){
 reset();guard_site=UB_BDV_MM_GUARD_STOCK;
 for(int round=0;round<3;round++)refused_both(__LINE__);
 /* said once for the process, with what the site holds */
 CHECK(log_lines==1&&strstr(last_log,"MM guard not in place (0x75ff8 holds 63 6d)"));
 guard_site=0;refused_both(__LINE__);   /* any other bytes as well */
 guard_site=UB_BDV_MM_GUARD;admitted(UB_BDV_MM_MEDIA_TIME,__LINE__);admitted(UB_BDV_MM_SELECT,__LINE__);
 CHECK(log_lines==1);
}
static void mm_gate_avl_section_loads_only(void){
 reset();
 CHECK(ub_bdv_avl_state()==UB_BDV_AVL_IDLE);
 admitted(UB_BDV_MM_SELECT,__LINE__);
 avl_req=1u<<28;CHECK(ub_bdv_avl_state()==UB_BDV_AVL_RUNNING);
 CHECK(avl_sections==3&&!section_events&&!in_section);
}
static void mm_gate_avl_states(void){
 static const struct {uint32_t r,q,c,s;enum ub_bdv_avl want;} rows[]={
  {0,0,0,0,UB_BDV_AVL_IDLE},{0,0x8000,0,0,UB_BDV_AVL_REQUESTED},{1u<<25,0,0,0,UB_BDV_AVL_DEFERRED},
  {1u<<26,0,0,0,UB_BDV_AVL_ENDING},{1u<<27,0,0,0,UB_BDV_AVL_ENDING},{1u<<28,0,0,0,UB_BDV_AVL_RUNNING},
  {1u<<29,0,0,0,UB_BDV_AVL_ENDING},{0,0,1,0,UB_BDV_AVL_PCE_PENDING},{0,0,0,1,UB_BDV_AVL_PCE_PENDING},
  {(1u<<25)|(1u<<28),0x8000,1,1,UB_BDV_AVL_REQUESTED},{(1u<<28)|(1u<<29),0,0,0,UB_BDV_AVL_RUNNING},
  {1u|(1u<<24)|(1u<<30)|(1u<<31),0x7fff,0,0,UB_BDV_AVL_IDLE}};
 for(unsigned i=0;i<sizeof rows/sizeof *rows;i++){
  reset();avl_req=rows[i].r;apireq=rows[i].q;c158=rows[i].c;c148=rows[i].s;
  if(ub_bdv_avl_state()!=rows[i].want){printf("FAIL mm_gate_test: avl row %u: state %d, want %d\n",i,(int)ub_bdv_avl_state(),(int)rows[i].want);failures++;}
 }
}
/* the relaxed reading (no AVL mutex): the same judgement as the snapshot's, and bit 28 for WEDGED */
static void mm_gate_relaxed(void){
 static const struct {uint32_t r,q,c,s;enum ub_bdv_avl want;} rows[]={
  {0,0,0,0,UB_BDV_AVL_IDLE},{0,0x8000,0,0,UB_BDV_AVL_REQUESTED},{1u<<25,0,0,0,UB_BDV_AVL_DEFERRED},
  {1u<<27,0,0,0,UB_BDV_AVL_ENDING},{1u<<28,0,0,0,UB_BDV_AVL_RUNNING},{0,0,1,0,UB_BDV_AVL_PCE_PENDING},
  {0,0,0,1,UB_BDV_AVL_PCE_PENDING},{1u|(1u<<24)|(1u<<30),0x7fff,0,0,UB_BDV_AVL_IDLE}};
 for(unsigned i=0;i<sizeof rows/sizeof *rows;i++){
  reset();avl_req=rows[i].r;apireq=rows[i].q;c158=rows[i].c;c148=rows[i].s;
  CHECK(ub_bdv_avl_relaxed()==rows[i].want);
  CHECK(ub_bdv_avl_running()==(rows[i].r==1u<<28));
  CHECK(!avl_sections&&!mmex_calls&&!log_lines);        /* no lock: the AVL mutex is never taken */
 }
 /* the AVL mutex held by the dispatcher: the relaxed reading still answers (it never waits) */
 reset();pthread_mutex_lock(&avl);avl_req=1u<<28;
 CHECK(ub_bdv_avl_relaxed()==UB_BDV_AVL_RUNNING&&ub_bdv_avl_running()&&ub_bdv_avl_state()==UB_BDV_AVL_UNKNOWN);
 pthread_mutex_unlock(&avl);
 reset();ub_bdv_avl_req=0;CHECK(ub_bdv_avl_relaxed()==UB_BDV_AVL_UNKNOWN&&!ub_bdv_avl_running());
 reset();ub_bdv_pce_startplay=0;CHECK(ub_bdv_avl_relaxed()==UB_BDV_AVL_UNKNOWN);
}
/* check readiness again with MMEX held (the state word moves without MMEX) */
static void state_to_9(void){mm_state=9;}
static void id_to_sentinel(void){mm_id=0xffffffffu;}
static void mm_gate_ready_again(void){
 for(unsigned k=0;k<2;k++){
  for(int w=0;w<2;w++){
   int rc;
   reset();at_mmex=w?id_to_sentinel:state_to_9;
   rc=ub_bdv_mm_enter(KINDS[k]);
   CHECK(!at_mmex&&mmex_calls==1);   /* the change landed after the first check, at the trylock */
   if(rc==0)ub_bdv_mm_leave();
   CHECK(rc==-1&&is_free(&mmex));
  }
 }
 at_mmex=0;
}
static void mm_gate_reentry(void){
 pid_t pid;int status=0;
 reset();
 fflush(stdout);
 pid=fork();
 if(!pid){
  signal(SIGABRT,SIG_DFL);
  if(ub_bdv_mm_enter(UB_BDV_MM_MEDIA_TIME))_exit(3);
  (void)ub_bdv_mm_enter(UB_BDV_MM_MEDIA_TIME);
  _exit(0);
 }
 CHECK(pid>0&&waitpid(pid,&status,0)==pid);
 CHECK(WIFSIGNALED(status)&&WTERMSIG(status)==SIGABRT);
}
int main(void){
 UB_CASE(0,mm_gate_not_ready);
 UB_CASE(0,mm_gate_mmex_held);
 UB_CASE(0,mm_gate_slot_busy);
 UB_CASE(0,mm_gate_bit25);
 UB_CASE(0,mm_gate_apireq);
 UB_CASE(0,mm_gate_startplay);
 UB_CASE(0,mm_gate_pce_change);
 UB_CASE(0,mm_gate_select_snapshot_busy);
 UB_CASE(0,mm_gate_wedged);
 UB_CASE(0,mm_gate_clear);
 UB_CASE(0,mm_gate_null_binding);
 UB_CASE(0,mm_gate_needs_guard);
 UB_CASE(0,mm_gate_avl_section_loads_only);
 UB_CASE(0,mm_gate_avl_states);
 UB_CASE(0,mm_gate_reentry);
 UB_CASE(0,mm_gate_ready_again);
 UB_CASE(0,mm_gate_relaxed);
 if(ub_case_finish())return 1;
 printf("mm_gate_test %s\n",failures?"FAILED":"passed: readiness, MMEX by trylock, slot, change words, StartPlay, guard, latch, bindings, the AVL snapshot");
 return failures?1:0;
}
