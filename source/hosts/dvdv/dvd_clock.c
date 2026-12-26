/* The clock of apl_meda_dvdv with Helper: the one writer of the media clock (media_clock.h), the same estimator and
 * snapshot BD's clock publishes, fed with the title time of the picture on screen. Stock apl_meda_dvdv has no
 * subtitle clock of its own.
 *
 * Inputs:
 *  - the NV_PCK feed: dvd_pn_chk_state 0x2a371aa8 (libnavi_api.so; its only caller 0x2a373a20 holds the navi lock and
 *    PBV_LockCurrentNVPCK's sector). Its post-call reads the PCI (VOBU_S_PTM +0x39, VOBU_E_PTM +0x3d, C_ELTM +0x45,
 *    big-endian), the PGC rate 0x2a3b1690, the cell dvd_pn_chk_state just resolved (0x2a3b1540) and its start
 *    (the lookup at 0x2a376cb0: the table at 0x2a3b1f90), the domain 0x2a3b48ec and the title number 0x2a3b1320, and publishes
 *    the title's last VOBUs (dvd_clock_map.h) through the single-writer sequence lock. No lock, no log, no call.
 *  - the VPTS: libavcc AVCC_Vpts_Get(0, 0, 0xffffffff, 1000 ms, &v) on this thread (ioctl 0xc010a728; avccdd.ko
 *    Avccdd_Vpts_Get 0x105778 holds one driver-wide semaphore for the wait, resets its condition on entry, so a cancel
 *    before the wait began is lost; it returns at the next VPTS interrupt inside [min, max] (min == max never wakes):
 *    0 with the value, 7 timeout, 3 cancelled (Avccdd_Vpts_Cancel); libavcc negates positive results, prints a console
 *    line for every negative one but -3, writes *v only on 0, and counts the process's opens of /dev/avcr in
 *    AVCC_Open 0x285d365c / AVCC_Close 0x285d36fc).
 * The log's reference: stock's own title time, the word dvd_pn_chk_state writes at every NV_PCK (0x2a3b1544 u16
 * seconds, 0x2a3b1546 s16 frames at the PGC rate: the cell start plus C_ELTM plus PBV's play PTS minus VOBU_S_PTM,
 * the time stock's display shows), read in one aligned 32-bit load next to Helper's title time of the same sample: at
 * the first sample of a playback and at the first sample after that word changed, at most every DC_TITLE_LINE_MS.
 * It is only logged, never used.
 * The thread holds an AVCC handle only while a subtitle is shown in a live playback (ub_life_live and
 * ub_ctl_subtitle_live, as BD asks its clock lane): idle, it waits for its wake with no timeout, so no VPTS wait times
 * out after a stop or in a menu. A paused picture keeps answering its frozen VPTS (the estimator's "standing still").
 *
 * Before stock PlayStop and exit, the fences (dvd_life.c) request cancellation and wait for the handle
 * to close, reporting failure at the deadline. The thread marks an AVCC_Open it is about to make under mx
 * (`opening`) before calling it, so a quiesce never reports "closed" while an open is under way. */
#define _GNU_SOURCE
#include <poll.h>
#include <pthread.h>
#include <unistd.h>
#include "features/subtitles/host/sub_host.h"
#include "features/subtitles/host/media_clock.h"
#include "features/subtitles/present/present_rt.h"   /* ub_pres_wake: a new snapshot */
#include "hosts/dvdv/dvd_clock_map.h"
#include "hosts/dvdv/dvd_life.h"
#include "platform/os/payload_time.h"
#include "platform/os/precision_wake.h"
#include "platform/os/seqlock.h"
#include "platform/log/log.h"

/* bindings (dvd_subs_hooks.json): libnavi_api.so data, the same addresses in 1.82 and 1.85 */
uintptr_t ub_navi_pgc_fps,ub_navi_cell,ub_navi_cell_start,ub_navi_domain,ub_navi_ttn,ub_navi_title_time;
uint32_t (*ub_original_dvd_vobu)(const uint8_t *);
#ifndef UB_HOST_TEST
extern int AVCC_Open(int dd);
extern int AVCC_Close(int dd);
extern int AVCC_Vpts_Get(int dd,uint32_t min,uint32_t max,uint32_t timeout_ms,uint32_t *vpts);
extern int AVCC_Vpts_Cancel(int dd);
#else
int AVCC_Open(int dd);
int AVCC_Close(int dd);
int AVCC_Vpts_Get(int dd,uint32_t min,uint32_t max,uint32_t timeout_ms,uint32_t *vpts);
int AVCC_Vpts_Cancel(int dd);
#endif
#define DC_VPTS_TIMEOUT_MS 1000u   /* >= 4 (avccdd: timeout_ms >> 2 jiffies; 1..3 return at once) */
#define DC_CELLS 255u              /* cells of a PGC: the table's last word */
#define DC_RETRY_MS 1000           /* a failed AVCC_Open is tried again after this, while a subtitle is shown */
#define DC_TITLE_LINE_MS 10000u    /* the title time line (stock's next to Helper's) at most this often */

/* The clock's state.
 * feed: the NV_PCK hook's ring (its one writer, under the navi lock) and the published copy (rseq/rw).
 * mx: hold (quiesces not yet resumed), open (this thread holds an AVCC handle), opening (it is inside AVCC_Open);
 *     closed: this thread's wake after each AVCC_Close or given-up open (a quiesce's bounded wait); once: their start.
 * wake: this thread's wake (lifecycle actions, display changes, resumes).
 * The rest is this thread's own: the estimator, the playback it serves, the error it last logged, the samples of the
 * current handle and the ones no VOBU held, and the title time line's state (stock's word at the last sample, the
 * time of the last line). */
static struct dvd_clock_ctx {
 struct dvd_ring feed;
 uint32_t rseq,rw[DVD_RING_WORDS];
 pthread_mutex_t mx;pthread_once_t once;
 uint32_t hold,open,opening;
 struct ub_precision_wake closed,wake;
 struct ub_mc clk;
 uint32_t live_seen,last_rc,samples,unmatched,first_said,stock_seen,title_said_ms;
} dc={.mx=PTHREAD_MUTEX_INITIALIZER,.once=PTHREAD_ONCE_INIT,.closed={-1,0},.wake={-1,0}};

#ifdef UB_HOST_TEST
static void (*dc_test_seam)(int where,uint32_t value);   /* 1: a quiesce read whether the handle is busy */
#define DC_SEAM(w,v) do{if(dc_test_seam)dc_test_seam(w,v);}while(0)
#else
#define DC_SEAM(w,v) do{}while(0)
#endif
static void dc_init(void){ub_precision_wake_init(&dc.closed);ub_precision_wake_init(&dc.wake);}
static void dc_lock(void){pthread_once(&dc.once,dc_init);pthread_mutex_lock(&dc.mx);}
static void dc_unlock(void){pthread_mutex_unlock(&dc.mx);}
static uint32_t be32(const uint8_t *p){return (uint32_t)p[0]<<24|(uint32_t)p[1]<<16|(uint32_t)p[2]<<8|p[3];}
static uint32_t rd32(uintptr_t a){return *(volatile const uint32_t *)a;}

/* ---- the NV_PCK feed: dvd_pn_chk_state's post-call under the navi lock ---- */
uint32_t ub_hook_dvd_vobu(const uint8_t *nv){
 uint32_t r=ub_original_dvd_vobu(nv),fps,tpf,cell,start,w[DVD_RING_WORDS];
 if(!nv)return r;
 fps=rd32(ub_navi_pgc_fps);tpf=dvd_tpf90(fps);cell=rd32(ub_navi_cell);
 if(rd32(ub_navi_domain)!=1u||!tpf||cell>DC_CELLS)dc.feed.n=0;   /* a menu, a rate or cell stock never writes: no VOBU */
 else{
  start=cell?rd32(ub_navi_cell_start+4u*cell):0u;   /* the lookup 0x2a376cb0 does */
  dvd_ring_push(&dc.feed,rd32(ub_navi_ttn),be32(nv+0x39),be32(nv+0x3d),dvd_vobu_frames(fps,start,be32(nv+0x45)),tpf);
 }
 __builtin_memcpy(w,&dc.feed,sizeof w);
 ub_seq_write(&dc.rseq,dc.rw,w,DVD_RING_WORDS);
 return r;
}

/* ---- the clock thread's steps (tests call them inline) ---- */
static uint64_t dc_now(void){return ub_engines.ms();}
static uint32_t dc_mono_ms(void){uint64_t t=0;(void)ub_payload_now_ms(&t);return (uint32_t)t;}   /* the quiesce's bound */
static void dc_publish(uint64_t now,int changed){
 const struct sub_engine *e=ub_ctl_engine();
 if(ub_mc_publish(&dc.clk,now)||changed){
  if(e&&e->clock_moved)e->clock_moved();
  ub_pres_wake();
 }
}
/* a new playback, or the end of one: the estimator starts again under the record's generation */
static void dc_sync(uint64_t now){
 uint32_t g=ub_life_play_gen();
 dc.live_seen=(uint32_t)ub_life_live();
 if(dc.clk.published&&dc.clk.play_gen==g)return;
 ub_mc_reset(&dc.clk,g);dc.first_said=0;dc_publish(now,1);
}
/* One VPTS sample v at now: the title time of the picture on screen, for the estimator and the engine running now
 * (its session taken before the playback is checked, as BD's clock hands a sample to that session or nowhere). */
static void dc_sample(uint32_t v,uint64_t now){
 uint32_t w[DVD_RING_WORDS];struct dvd_ring ring;uint64_t t90;
 const struct sub_engine *e=ub_ctl_engine();uint32_t session=0;int changed;
 if(e){struct ub_engine_now n;e->now(&n);session=n.session;}
 if(ub_seq_read(&dc.rseq,dc.rw,w,DVD_RING_WORDS,0)){dc.unmatched++;return;}
 __builtin_memcpy(&ring,w,sizeof ring);
 if(!dvd_ring_map(&ring,v,&t90)){dc.unmatched++;return;}
 if(dc.clk.play_gen!=ub_life_play_gen())return;   /* a sample of the playback that just ended */
 dc.samples++;
 {
  uint32_t st=rd32(ub_navi_title_time),fps=rd32(ub_navi_pgc_fps);   /* stock's seconds (low half) and frames (high) */
  if(!dc.first_said){
   dc.first_said=1;dc.title_said_ms=(uint32_t)now;
   ub_log_line("dvdclk","gen %u: first sample, vpts %u title45 %u, stock %u s %d f of %u fps",(unsigned)dc.clk.play_gen,(unsigned)v,
               (unsigned)(t90>>1),(unsigned)(st&0xffffu),(int)(int16_t)(st>>16),(unsigned)fps);
  }else if(st!=dc.stock_seen&&(uint32_t)now-dc.title_said_ms>=DC_TITLE_LINE_MS){
   dc.title_said_ms=(uint32_t)now;
   ub_log_line("dvdclk","gen %u: title time vpts %u title45 %u, stock %u s %d f of %u fps",(unsigned)dc.clk.play_gen,(unsigned)v,
               (unsigned)(t90>>1),(unsigned)(st&0xffffu),(int)(int16_t)(st>>16),(unsigned)fps);
  }
  dc.stock_seen=st;
 }
 changed=ub_mc_input(&dc.clk,t90>>1,now,1,0,now);
 if(e&&e->clock){e->clock(t90>>1,now,1,session);ub_pres_wake();}
 dc_publish(now,changed);
}
/* AVCC_Open, marked under mx before the call: a quiesce that comes meanwhile waits for it. 1 the handle is held. */
static int dc_open(void){
 int rc;
 dc_lock();
 if(dc.hold){dc_unlock();return 0;}
 dc.opening=1;dc_unlock();
 rc=AVCC_Open(0);
 dc_lock();dc.opening=0;
 if(rc>=0&&!dc.hold){dc.open=1;dc_unlock();dc.samples=dc.unmatched=0;ub_log_line("dvdclk","AVCC_Open(0) 0: sampling");return 1;}
 dc_unlock();
 if(rc>=0)(void)AVCC_Close(0);   /* a quiesce came during the open */
 else ub_log_line("dvdclk","AVCC_Open(0) rc %d",rc);
 ub_precision_wake_signal(&dc.closed);
 return 0;
}
static void dc_close(void){
 int rc=AVCC_Close(0);
 dc_lock();dc.open=0;dc_unlock();
 ub_precision_wake_signal(&dc.closed);
 ub_log_line("dvdclk","AVCC_Close(0) rc %d after %u samples, %u held by no VOBU",rc,(unsigned)dc.samples,(unsigned)dc.unmatched);
}
/* One pass of the thread: what moved, then the handle as the playback needs it, then one VPTS wait. 1: a VPTS wait
 * ran (look again at once), 0: idle (wait for the wake), -1: an open failed (wait at most DC_RETRY_MS). */
static int dc_pass(void){
 uint32_t v=0,h;int rc,active;
 dc_sync(dc_now());
 dc_lock();h=dc.hold;dc_unlock();
 active=!h&&ub_life_live()&&ub_ctl_subtitle_live();
 if(!active){if(dc.open)dc_close();dc_publish(dc_now(),0);return 0;}   /* FRESH ends when samples stop */
 if(!dc.open&&!dc_open())return -1;
 rc=AVCC_Vpts_Get(0,0,0xffffffffu,DC_VPTS_TIMEOUT_MS,&v);
 if(!rc){dc.last_rc=0;dc_sample(v,dc_now());}
 else if(rc!=-3&&(uint32_t)rc!=dc.last_rc){dc.last_rc=(uint32_t)rc;ub_log_line("dvdclk","vpts rc %d",rc);}   /* -3: a quiesce */
 dc_publish(dc_now(),0);
 return 1;
}
void *ub_clock_main(void *unused){
 (void)unused;
 dc_lock();dc_unlock();   /* the wakes exist */
 for(;;){
  uint32_t g=ub_precision_wake_generation(&dc.wake);int r,fd;
  ub_precision_wake_drain(&dc.wake);
  if((r=dc_pass())>0)continue;
  if(ub_precision_wake_generation(&dc.wake)!=g)continue;
  fd=ub_precision_wake_fd(&dc.wake);
  if(fd>=0){struct pollfd p={fd,POLLIN,0};(void)poll(&p,1,r<0?DC_RETRY_MS:-1);}
  else usleep(r<0?(unsigned)DC_RETRY_MS*1000u:10000u);
 }
 return 0;
}

/* ---- the clock's interface (sub_host.h) ---- */
int ub_clock_read(struct ub_clock_snap *io){return ub_mc_read(io,ub_life_play_gen());}
int ub_clock_read_gen(struct ub_clock_snap *io,uint32_t play_gen){return ub_mc_read(io,play_gen);}
/* the Draw hook's mailbox: BD's ESL Draw only; apl_meda_dvdv has no such hook (every DVD sample is precise) */
void ub_clock_draw_post(uint32_t play_gen,uint32_t seconds,uint32_t mono_lo){(void)play_gen;(void)seconds;(void)mono_lo;}
void ub_clock_wake(void){dc_lock();dc_unlock();ub_precision_wake_signal(&dc.wake);}
/* an engine switch: on BD the clock lane's samples in flight are dropped; every DVD sample is read when it is used */
void ub_clock_invalidate(void){ub_clock_wake();}
/* the start-up hint's precision_on switches BD's clock lane (apl_bdv's samples); the DVD clock is the player's own */
void ub_clock_precision(int on){(void)on;}

/* ---- the fences' quiesce (dvd_life.h) ---- */
int ub_dvd_clock_quiesce(void){
 uint32_t t0=dc_mono_ms(),busy,cancel;
 dc_lock();dc.hold++;cancel=dc.open;dc_unlock();
 if(cancel)(void)AVCC_Vpts_Cancel(0);
 for(;;){   /* one absolute bound from the quiesce's start; the wake's generation before the predicate */
  uint32_t g=ub_precision_wake_generation(&dc.closed),spent,left;int fd;
  dc_lock();busy=dc.open||dc.opening;dc_unlock();
  DC_SEAM(1,busy);
  spent=dc_mono_ms()-t0;
  if(!busy||spent>=UB_DVD_CLOCK_CLOSE_MS)break;
  if(ub_precision_wake_generation(&dc.closed)!=g)continue;
  left=UB_DVD_CLOCK_CLOSE_MS-spent;fd=ub_precision_wake_fd(&dc.closed);
  if(fd>=0){struct pollfd p={fd,POLLIN,0};(void)poll(&p,1,(int)left);ub_precision_wake_drain(&dc.closed);}
  else usleep(left<10u?left*1000u:10000u);
 }
 return busy?-1:0;
}
void ub_dvd_clock_resume(void){dc_lock();if(dc.hold)dc.hold--;dc_unlock();ub_precision_wake_signal(&dc.wake);}

#ifdef UB_HOST_TEST
void ub_clock_test_reset(void) UB_BD_LOCAL;
void ub_clock_test_reset(void){
 if(dc.closed.fd>=0)close(dc.closed.fd);
 if(dc.wake.fd>=0)close(dc.wake.fd);
 dc=(struct dvd_clock_ctx){.mx=PTHREAD_MUTEX_INITIALIZER,.once=PTHREAD_ONCE_INIT,.closed={-1,0},.wake={-1,0}};
 memset(&ub_mc_pub,0,sizeof ub_mc_pub);memset(&ub_mc_draw_box,0,sizeof ub_mc_draw_box);
}
#endif
