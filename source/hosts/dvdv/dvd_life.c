/* apl_meda_dvdv's side of Helper's subtitle session (1.82 and 1.85: the same bytes and addresses): the life adapter.
 * Stock apl_meda_dvdv has no subtitle session to hook (no ESL), so the adapter reconciles what stock plays with the
 * life record (life_record.c) through the record's entry points, the same ones BD's hooks call (sub_host.h).
 *
 * Inputs (dvd_subs_hooks.json):
 *  - the notify callback 0x23494, which apl_meda_dvdv registers with DVD_Set_Notify (0x23a10, mask 0xe95ef); libnavi's
 *    dispatcher (dvd_nv_callback 0x2a36fc84) calls it on its notify worker after releasing the navi lock (0x2a38a13c).
 *    Its argument points at the event word: bit 0 STATE, 1 DOMAIN, 2 TTN. The hook publishes a wake and returns: no
 *    lock, no wait, no record call; its first call creates L.
 *  - PlayStop 0x239c0 (int fn(void); its only caller EV_STOP 0x1b7e4, after UOP_Stop): DVD_Disc_Close,
 *    DVD_Player_Close, DVD_Core_Exit. Its fence ends the session before the original and closes after it, in every
 *    outcome of the original (0, 0xd, 0xe, 0xf), with or without a callback.
 *  - Terminate 0x13fac (void fn(int code)): RPC_end_all, then exit(code) (0x13c34: exit, not _exit). Its fence latches
 *    the exit, ends the session from any state and returns only into the original.
 * L, one thread, the only caller of the record's Open in the process: it reads what plays (dvd_decide.h), decides with
 * the pure function and acts: an ending, an Open (admitted under the gate below, then waited for with nothing held),
 * or the firmware display switch (ub_hook_set_display, the post BD's ESL_Set_DisplayMode hook makes). Every
 * observation is one line on channel "dvd" with every input of the decision.
 *
 * Locks: dl.mx is a leaf, never held across a call into stock, the record, the clock or the log. The token (tok_busy)
 * orders the three enders (L's ending, PlayStop's, Terminate's); the record's own locks are taken only inside the
 * record. The admission gate: L admits (the record's O1) only with the fence counter it read even and unchanged and no
 * exit latched, under dl.mx, and marks `opening` until O1 returned; the fences wait for `opening` before they latch
 * (O1 is RAM work and one log line), so no Open is admitted inside a fence or after the exit latch. O2/O3 hold
 * nothing: an ending invalidates the waiting Open. */
#define _GNU_SOURCE
#include <poll.h>
#include <pthread.h>
#include <stdio.h>
#include <unistd.h>
#include "features/subtitles/host/sub_host.h"
#include "features/subtitles/model/bdplay_wire.h"   /* UB_DEFAULT_SRT: the record's Open path (the remembered file swaps in) */
#include "hosts/dvdv/dvd_decide.h"
#include "hosts/dvdv/dvd_life.h"
#include "platform/os/payload_thread.h"
#include "platform/os/payload_time.h"
#include "platform/os/precision_wake.h"
#include "platform/log/log.h"

/* the stock entries the manifest fills (dvd_subs_hooks.json) */
void (*ub_original_dvd_notify)(uint32_t *);
int (*ub_original_dvd_playstop)(void);
void (*ub_original_dvd_terminate)(int);
/* libnavi_api.so's public getters (exported; apl_meda_dvdv imports both): dvd_decide.h */
#ifndef UB_HOST_TEST
extern uint32_t DVD_Current_State(uint32_t out[3]);
extern uint32_t DVD_Current_TT_Info(uint32_t *domain,uint32_t *ttn,uint32_t info[5]);
#else
uint32_t DVD_Current_State(uint32_t out[3]);
uint32_t DVD_Current_TT_Info(uint32_t *domain,uint32_t *ttn,uint32_t info[5]);
#endif
int ub_hook_set_display(uint32_t mode);   /* the firmware switch's post (0 On), hooks.c */
/* what this host states to the life record and the controller (sub_host.h): no stock subtitle bytes (apl_meda_dvdv has
 * no ESL: the record's loaded byte, coarse clock and Open-thread byte stay untouched by its NULL guards), the identity
 * line's payload name, the player's kind (the controller's bus role) */
const struct ub_api ub_life_stock UB_BD_LOCAL={0,0,0};
const char ub_life_payload[] UB_BD_LOCAL="dvdv";
const uint32_t ub_host_kind UB_BD_LOCAL=UB_HOST_DVDV;

/* The adapter's state. The wake, the callback words and the last callback's time (monotonic ms, low 32 bits) are the
 * notify hook's posts; tok_busy, opening, fence and exiting are under mx; lgen, lttn and shown are L's own (only L
 * reads or writes them). fence: PlayStop's counter, odd while a PlayStop is between its latch and its original's
 * return. */
static struct dvd_life_ctx {
 struct ub_precision_wake wake;
 volatile uint32_t cb_words;   /* every event word since L's last observation, ORed */
 volatile uint32_t cb_ms,l_started,l_starting,ev;
 pthread_mutex_t mx;pthread_cond_t cv;
 uint32_t tok_busy,opening,fence,exiting;
 uint32_t lgen,lttn,shown;
} dl={{-1,0},0,0,0,0,0,PTHREAD_MUTEX_INITIALIZER,PTHREAD_COND_INITIALIZER,0,0,0,0,0,0,0};

#ifdef UB_HOST_TEST
static void (*dl_test_seam)(int where);   /* 0 L's Open, before the gate's check; 1 an ender waits for the token
                                           * (mx held: the seam only posts); 2 L's ending, before the token;
                                           * 3 a fence waits for L's O1 (mx held: the seam only posts) */
#define DL_SEAM(w) do{if(dl_test_seam)dl_test_seam(w);}while(0)
#else
#define DL_SEAM(w) do{}while(0)
#endif

static uint32_t dl_ev(void){return __atomic_add_fetch(&dl.ev,1u,__ATOMIC_RELAXED);}
static uint32_t dl_ms(void){uint64_t t=0;(void)ub_payload_now_ms(&t);return (uint32_t)t;}
static void dl_lock(void){pthread_mutex_lock(&dl.mx);}
static void dl_unlock(void){pthread_mutex_unlock(&dl.mx);}
/* the ending token: one ending at a time (the record's E1-E3 have one caller on BD, three sources here) */
static void tok_take(void){dl_lock();while(dl.tok_busy){DL_SEAM(1);pthread_cond_wait(&dl.cv,&dl.mx);}dl.tok_busy=1;dl_unlock();}
static void tok_release(void){dl_lock();dl.tok_busy=0;pthread_cond_broadcast(&dl.cv);dl_unlock();}
/* mx held: until L's O1 returned (bounded: RAM work and one log line) */
static void opening_wait_locked(void){while(dl.opening){DL_SEAM(3);pthread_cond_wait(&dl.cv,&dl.mx);}}

/* one observation: DVD_Current_State, then DVD_Current_TT_Info only in domain 1 (two navi-lock sections) */
static void dl_read(struct dvd_obs *o){
 uint32_t s[3]={0,0,0},info[5],d=0,t=0;
 o->rc_s=DVD_Current_State(s);o->state=s[0];o->domain=s[1];
 if(!o->rc_s&&o->domain==1){
  o->tt_read=1;o->rc_t=DVD_Current_TT_Info(&d,&t,info);
  if(!o->rc_t){o->tt_domain=d;o->ttn=t;}
 }
}
/* The observation's line: every input of the decision (the replay's record) and its outcome, then the line's own
 * monotonic ms and the last callback's (the RAM log's stamp is 0.1 s; these measure callback-to-decision latency). */
static void dl_say(uint32_t wake,uint32_t words,const struct dvd_obs *o,enum dvd_class c,const struct dvd_view *v,
                   const char *outcome,uint32_t fence){
 char tt[48];uint32_t now=dl_ms(),cb=__atomic_load_n(&dl.cb_ms,__ATOMIC_ACQUIRE);
 if(o->tt_read)snprintf(tt,sizeof tt,"0x%x 0x%x %u",(unsigned)o->rc_t,(unsigned)o->tt_domain,(unsigned)o->ttn);
 else snprintf(tt,sizeof tt,"-");
 ub_log_line("dvd","#%u L wake %u cb 0x%x state 0x%x 0x%x 0x%x tt %s class %s view %u %u %u -> %s fence %u ms %u cbms %u",
             dl_ev(),(unsigned)wake,(unsigned)words,(unsigned)o->rc_s,(unsigned)o->state,(unsigned)o->domain,tt,
             dvd_class_name[c],(unsigned)v->lgen,(unsigned)v->lttn,(unsigned)v->shown,outcome,(unsigned)fence,(unsigned)now,
             (unsigned)cb);
}
/* L's ending of its generation g: under the token, only while g is still the live one (a fence may have ended it) */
static void dl_end(uint32_t g){
 DL_SEAM(2);
 tok_take();
 if(ub_life_live_gen()==g)(void)ub_life_session_end(1,0);
 tok_release();
}

/* L: one observation, its decision and its action. 1: observe again at once; 0: wait for the next wake. */
static int dl_pass(uint32_t wake){
 struct dvd_obs o={0,0,0,0,0,0,0};struct dvd_view v;struct ub_life_ticket tk;
 enum dvd_class c;enum dvd_act a;uint32_t f0,f1,ex,words;int ok,rc;
 dl_lock();f0=dl.fence;dl_unlock();
 if(dl.lgen&&ub_life_live_gen()!=dl.lgen){dl.lgen=0;dl.shown=0;}   /* ended by a fence */
 words=__atomic_exchange_n(&dl.cb_words,0u,__ATOMIC_ACQ_REL);
 dl_read(&o);
 c=dvd_classify(&o);
 dl_lock();f1=dl.fence;ex=dl.exiting;dl_unlock();
 v=(struct dvd_view){dl.lgen,dl.lttn,dl.shown};
 /* a fence began or completed during the read: the read is stale. While one is open its completion wakes L */
 if(f1!=f0||(f1&1u)){dl_say(wake,words,&o,c,&v,"DISCARD",f1);return !(f1&1u);}
 if(ex){dl_say(wake,words,&o,c,&v,"EXITING",f1);return 0;}
 a=dvd_decide(c,o.ttn,&v);
 dl_say(wake,words,&o,c,&v,dvd_act_name[a],f1);
 switch(a){
  case DVD_A_END:dl_end(dl.lgen);dl.lgen=0;dl.shown=0;return 1;
  case DVD_A_HIDE:(void)ub_hook_set_display(1);dl.shown=0;return 0;
  case DVD_A_SHOW:(void)ub_hook_set_display(0);dl.shown=1;return 0;
  case DVD_A_OPEN:
   DL_SEAM(0);
   dl_lock();ok=!dl.exiting&&dl.fence==f1;if(ok)dl.opening=1;dl_unlock();
   if(!ok)return 1;                                   /* a fence or the exit came first: read again */
   rc=ub_life_open_admit(UB_DEFAULT_SRT,&tk);         /* O1 alone */
   dl_lock();dl.opening=0;pthread_cond_broadcast(&dl.cv);dl_unlock();
   if(rc){ub_log_line("dvd","#%u L Open refused (rc %d): waits for the next wake",dl_ev(),rc);return 0;}
   (void)ub_life_open_wait(&tk);                      /* O2/O3, nothing held */
   dl.lgen=tk.mine;dl.lttn=o.ttn;dl.shown=0;
   return 1;                                          /* read again before any On */
  default:return 0;   /* NOTHING: UNKNOWN, or nothing to change */
 }
}
/* the wait for a wake after generation g: the eventfd, or 10 ms slices while it could not be opened */
static void dl_wait(uint32_t g){
 for(;;){
  int fd;
  if(ub_precision_wake_generation(&dl.wake)!=g)return;
  fd=ub_precision_wake_fd(&dl.wake);
  if(fd>=0){struct pollfd p={fd,POLLIN,0};(void)poll(&p,1,-1);ub_precision_wake_drain(&dl.wake);}
  else usleep(10000);
 }
}
/* L's thread: the record's threads first (the picker browses from the disc menu on), then a read before any wait;
 * each wake's generation is taken before the read, so a callback during it makes L read again */
static void *dl_main(void *unused){
 uint32_t g;
 (void)unused;
 ub_precision_wake_init(&dl.wake);
 (void)ub_life_bootstrap();
 for(;;){
  g=ub_precision_wake_generation(&dl.wake);
  while(dl_pass(g)){}
  dl_wait(g);
 }
 return 0;
}
/* the notify hook's first call creates L; a failed start is tried again by the next call */
static void dl_start(void){
 pthread_t tid;
 if(__atomic_load_n(&dl.l_started,__ATOMIC_ACQUIRE)||__atomic_exchange_n(&dl.l_starting,1u,__ATOMIC_ACQ_REL))return;
 if(!ub_payload_thread_start(&tid,dl_main,0)){pthread_detach(tid);__atomic_store_n(&dl.l_started,1u,__ATOMIC_RELEASE);}
 __atomic_store_n(&dl.l_starting,0u,__ATOMIC_RELEASE);
}

/* 0x23494 on libnavi's notify worker: the word is read before the original (its handlers act on the same event) */
void ub_hook_dvd_notify(uint32_t *ev){
 uint32_t w=ev?*ev:0u;
 ub_original_dvd_notify(ev);
 if(w){
  __atomic_store_n(&dl.cb_ms,dl_ms(),__ATOMIC_RELEASE);
  __atomic_or_fetch(&dl.cb_words,w,__ATOMIC_ACQ_REL);
  if(w&7u)ub_precision_wake_signal(&dl.wake);   /* STATE, DOMAIN, TTN: what L reads may have changed */
 }
 dl_start();
}
/* PlayStop 0x239c0 on apl_meda_dvdv's main thread */
int ub_hook_dvd_playstop(void){
 uint32_t f,live,t0;int rc,clock;
 dl_lock();opening_wait_locked();f=++dl.fence;dl_unlock();   /* odd: no read from here on is acted on */
 tok_take();
 live=ub_life_live_gen();
 if(live)(void)ub_life_session_end(1,0);
 tok_release();
 clock=ub_dvd_clock_quiesce();   /* wait up to UB_DVD_CLOCK_CLOSE_MS for the Helper AVCC handle to close */
 ub_log_line("dvd","#%u PlayStop fence %u: ended gen %u, clock %s",dl_ev(),(unsigned)f,(unsigned)live,clock?"still open":"closed");
 t0=dl_ms();
 rc=ub_original_dvd_playstop();
 dl_lock();f=++dl.fence;dl_unlock();   /* even: in every outcome of the original */
 ub_dvd_clock_resume();
 ub_log_line("dvd","#%u PlayStop original rc %d in %u ms, fence %u",dl_ev(),rc,(unsigned)(dl_ms()-t0),(unsigned)f);
 ub_precision_wake_signal(&dl.wake);
 return rc;
}
/* Terminate 0x13fac: the exit latch, the ending from any state (the record's SessionEnd(0) waits for USB
 * to drain), then a bounded wait for the clock to close before the original exits */
void ub_hook_dvd_terminate(int code){
 int clock;
 dl_lock();opening_wait_locked();dl.exiting=1;dl_unlock();
 tok_take();
 (void)ub_life_session_end(0,0);
 tok_release();
 clock=ub_dvd_clock_quiesce();
 ub_log_line("dvd","#%u Terminate(%d) fence: ended, clock %s",dl_ev(),code,clock?"still open":"closed");
 ub_precision_wake_signal(&dl.wake);
 ub_original_dvd_terminate(code);
}

#ifdef UB_HOST_TEST
/* tests: every test starts from the initial state (no L thread runs: tests call dl_pass inline) */
void dvd_life_test_reset(void){
 if(dl.wake.fd>=0)close(dl.wake.fd);
 dl=(struct dvd_life_ctx){{-1,0},0,0,0,0,0,PTHREAD_MUTEX_INITIALIZER,PTHREAD_COND_INITIALIZER,0,0,0,0,0,0,0};
 dl_test_seam=0;
}
#endif
