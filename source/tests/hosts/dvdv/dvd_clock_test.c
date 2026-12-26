/* apl_meda_dvdv's clock (hosts/dvdv/dvd_clock.c, dvd_clock_map.h) against fake libnavi data, a fake libavcc and a
 * fake record: the title time of the 14 NTSC/PAL vectors stock libnavi composes the same way (both firmware images),
 * the 40 output-mode rows of the real VPTS writer (modes 4 and 0: no correction in any mode), the VOBU ring, the
 * NV_PCK feed's reads, a sample into the media clock, the AVCC handle held only while a subtitle is shown, the
 * quiesce (cancel, the open in progress, the bound), and the replay of a player's records. Interleavings go through
 * the fakes' semaphores and the seam; a bounded semaphore wait only turns a hang into a failure. */
#define UB_CASE_TEST "dvd_clock_test"
#define _GNU_SOURCE
#include <semaphore.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <errno.h>
#include "hosts/dvdv/dvd_clock.c"
static int failures;
#include "tests/ub_test_case.h"
#define CHECK(c) do{if(!(c)){printf("FAIL dvd_clock_test:%d: %s\n",__LINE__,#c);failures++;}}while(0)

/* ---- the fakes: the record, the controller, the presenter, the engines' clock, the mode query ---- */
static uint32_t f_gen=1,f_live=1,f_shown=1,f_pres_wakes;static uint64_t f_ms=1000;
uint32_t ub_life_play_gen(void){return __atomic_load_n(&f_gen,__ATOMIC_ACQUIRE);}
int ub_life_live(void){return (int)__atomic_load_n(&f_live,__ATOMIC_ACQUIRE);}
const struct sub_engine *ub_ctl_engine(void){return 0;}
int ub_ctl_subtitle_live(void){return (int)__atomic_load_n(&f_shown,__ATOMIC_ACQUIRE);}
void ub_pres_wake(void){__atomic_add_fetch(&f_pres_wakes,1,__ATOMIC_ACQ_REL);}
static uint64_t t_ms(void){return __atomic_load_n(&f_ms,__ATOMIC_ACQUIRE);}
const struct ub_engines ub_engines={.ms=t_ms};
/* libavio's output-frequency query (2: the 30 Hz class, output mode 4): the clock never asks it */
int _AVIO_UP_Get_VDecFrequency(int ch){(void)ch;return 2;}

/* ---- the fake libavcc ---- */
static int opens,closes,cancels,gets,ignore_cancel,open_blocks;static uint32_t get_value;static int get_rc;
static sem_t in_open,open_go,in_get,cancel_sem,release_get;
int AVCC_Open(int dd){(void)dd;if(__atomic_load_n(&open_blocks,__ATOMIC_ACQUIRE)){sem_post(&in_open);sem_wait(&open_go);}__atomic_add_fetch(&opens,1,__ATOMIC_ACQ_REL);return 0;}
int AVCC_Close(int dd){(void)dd;__atomic_add_fetch(&closes,1,__ATOMIC_ACQ_REL);return 0;}
int AVCC_Vpts_Cancel(int dd){(void)dd;__atomic_add_fetch(&cancels,1,__ATOMIC_ACQ_REL);sem_post(&cancel_sem);return 0;}
/* get_rc >= 0: answers at once (get_value, get_rc); -1: waits for a cancel (or, told to ignore it, the release) */
int AVCC_Vpts_Get(int dd,uint32_t min,uint32_t max,uint32_t timeout_ms,uint32_t *vpts){
 (void)dd;
 __atomic_add_fetch(&gets,1,__ATOMIC_ACQ_REL);
 if(min!=0||max!=0xffffffffu||timeout_ms<4)return -22;   /* the call as stock's facts allow it */
 if(get_rc>=0){if(!get_rc)*vpts=get_value;return -get_rc;}
 sem_post(&in_get);
 if(__atomic_load_n(&ignore_cancel,__ATOMIC_ACQUIRE)){sem_wait(&release_get);return -7;}
 sem_wait(&cancel_sem);return -3;
}
static int sem_wait_s(sem_t *s,int seconds){
 struct timespec t;clock_gettime(CLOCK_REALTIME,&t);t.tv_sec+=seconds;
 while(sem_timedwait(s,&t)){if(errno!=EINTR)return -1;}
 return 0;
}

/* ---- the libnavi data the feed reads ---- */
static uint32_t n_fps,n_cell,n_domain,n_ttn,n_starts[256],n_title_time;
static void navi_bind(void){
 ub_navi_pgc_fps=(uintptr_t)&n_fps;ub_navi_cell=(uintptr_t)&n_cell;ub_navi_cell_start=(uintptr_t)n_starts;
 ub_navi_domain=(uintptr_t)&n_domain;ub_navi_ttn=(uintptr_t)&n_ttn;ub_navi_title_time=(uintptr_t)&n_title_time;
}
static uint32_t orig_vobu(const uint8_t *nv){(void)nv;return 0;}
static void put32(uint8_t *p,uint32_t v){p[0]=(uint8_t)(v>>24);p[1]=(uint8_t)(v>>16);p[2]=(uint8_t)(v>>8);p[3]=(uint8_t)v;}
/* one NV_PCK through the feed: VOBU_S_PTM, VOBU_E_PTM, C_ELTM */
static void nv_feed(uint32_t s,uint32_t e,uint32_t eltm){uint8_t nv[0x50]={0};put32(nv+0x39,s);put32(nv+0x3d,e);put32(nv+0x45,eltm);(void)ub_hook_dvd_vobu(nv);}
static void published(struct dvd_ring *r){uint32_t w[DVD_RING_WORDS];memset(r,0,sizeof *r);if(!ub_seq_read(&dc.rseq,dc.rw,w,DVD_RING_WORDS,0))memcpy(r,w,sizeof *r);}
static void reset(void){
 ub_clock_test_reset();navi_bind();ub_original_dvd_vobu=orig_vobu;dc_test_seam=0;
 f_gen=1;f_live=1;f_shown=1;f_ms=1000;f_pres_wakes=0;
 opens=closes=cancels=gets=ignore_cancel=open_blocks=0;get_value=0;get_rc=0;
 n_fps=25;n_cell=1;n_domain=1;n_ttn=1;memset(n_starts,0,sizeof n_starts);n_title_time=0;
}

/* ---- the 14 vectors (stock dvd_pn_chk_state's own composition on both images: whole frames = floor(T90/tpf90)) ---- */
static const struct vec { const char *label; uint32_t fps,cs_s,cs_f,eltm,s_ptm,vpts; uint64_t t90; } vecs[]={
 {"NTSC title start",30,0,0,0x000000c0u,0x00010000u,0x00008000u,0},
 {"NTSC mid-VOBU +0.4 s",30,0,0,0x000001c2u,0x0012d686u,0x0009b190u,132090},
 {"NTSC last frame before carry",30,59,29,0x000000e9u,0x000dbba0u,0x0006dde0u,5489516},
 {"NTSC cell start 1h, eltm 59:59:29f",30,3600,0,0x005959e9u,0x23c34600u,0x11e1a8d0u,648647973},
 {"NTSC 2 h title",30,7080,0,0x000200c0u,0xb2d05e00u,0x596886e0u,648692992},
 {"NTSC VOBU across 32-bit 90k wrap",30,1800,7,0x000010c3u,0xffffb1e0u,0x00002710u,163132930},
 {"NTSC VPTS bit31 set (33-bit PTS)",30,100,0,0x000005c0u,0x0000a000u,0x80007320u,9477434},
 {"PAL title start",25,0,0,0x00000040u,0x00010000u,0x00008000u,0},
 {"PAL mid-VOBU +0.4 s",25,0,0,0x00000142u,0x0012d686u,0x0009b190u,133194},
 {"PAL last frame before carry",25,59,24,0x00000064u,0x000dbba0u,0x0006dde0u,5482832},
 {"PAL cell start 1h, eltm 59:59:24f",25,3600,0,0x00595964u,0x23c34600u,0x11e1a8d0u,647999376},
 {"PAL 2 h title",25,7080,0,0x00020040u,0xb2d05e00u,0x596886e0u,648044992},
 {"PAL VOBU across 32-bit 90k wrap",25,1800,7,0x00001043u,0xffffb1e0u,0x00002710u,162976000},
 {"PAL VPTS bit31 set (33-bit PTS)",25,100,0,0x00000540u,0x0000a000u,0x80007320u,9467984},
};
/* each vector through the whole chain: the feed's reads (PGC rate, cell, cell start, PCI) and the map */
static void vectors(void){
 unsigned i;
 for(i=0;i<sizeof vecs/sizeof *vecs;i++){
  const struct vec *x=&vecs[i];struct dvd_ring r;uint64_t t=0;
  reset();n_fps=x->fps;n_cell=3;n_starts[3]=x->cs_s|x->cs_f<<16;
  nv_feed(x->s_ptm,x->s_ptm+0x100000u,x->eltm);published(&r);
  if(!dvd_ring_map(&r,x->vpts,&t)||t!=x->t90){printf("FAIL dvd_clock_test: vector \"%s\": %llu, stock %llu\n",x->label,(unsigned long long)t,(unsigned long long)x->t90);failures++;}
 }
}
/* the PGC's rate decides the frame length, never C_ELTM's own flag bits (stock masks them off) */
static void rate_from_pgc(void){
 struct dvd_ring r;uint64_t t=0;
 reset();n_fps=25;nv_feed(0x10000u,0x110000u,0x000001c5u);published(&r);   /* 1 s 5 f, flag 0xc0 (30 fps) */
 CHECK(dvd_ring_map(&r,0x8000u,&t)&&t==(uint64_t)(25+5)*3600u);
 reset();n_fps=30;nv_feed(0x10000u,0x110000u,0x00000145u);published(&r);   /* flag 0x40 (25 fps) */
 CHECK(dvd_ring_map(&r,0x8000u,&t)&&t==(uint64_t)(30+5)*3003u);
}

/* ---- output modes: the real writer's rows (picture PTS, avccdd's masked VPTS); one formula, no correction ---- */
static const uint32_t mode_rows[][3]={   /* mode, pts45, avccdd */
 {4,90000,90000},{4,90000,91488},{4,90000,92992},{4,92252,92240},{4,92252,93744},{4,93754,93744},{4,93754,95248},
 {4,93754,96752},{4,96006,96000},{4,96006,97504},{4,97508,97504},{4,97508,99008},{4,97508,100496},{4,99760,99760},
 {4,99760,101248},{4,101261,101248},{4,101261,102752},{4,101261,104256},{4,103514,103504},{4,103514,105008},
 {0,90000,90000},{0,90000,90736},{0,90000,91488},{0,92252,92240},{0,92252,92992},{0,93754,93744},{0,93754,94496},
 {0,93754,95248},{0,96006,96000},{0,96006,96752},{0,97508,97504},{0,97508,98256},{0,97508,99008},{0,99760,99760},
 {0,99760,100496},{0,101261,101248},{0,101261,102000},{0,101261,102752},{0,103514,103504},{0,103514,104256},
};
static void output_modes(void){
 unsigned i;struct dvd_ring r={{{0,0,0,0}},0,0,0};uint64_t t=0;
 dvd_ring_push(&r,1,180000u,180000u+0x100000u,0,3003u);   /* a VOBU starting at the first picture, title time 0 */
 for(i=0;i<sizeof mode_rows/sizeof *mode_rows;i++){
  int64_t d;
  if(!dvd_ring_map(&r,mode_rows[i][2],&t)){failures++;printf("FAIL dvd_clock_test: mode row %u not held\n",i);continue;}
  d=(int64_t)t-2*(int64_t)(mode_rows[i][1]-90000u);   /* against the shown picture's own time */
  CHECK(t==2u*(uint64_t)(mode_rows[i][2]-90000u));      /* the VPTS as it is */
  CHECK(d>=-30&&d<=2*(mode_rows[i][0]==4?3003:1502));   /* 0..66.7 ms early at most in mode 4, never late */
 }
}

/* ---- the ring ---- */
static void ring_rules(void){
 struct dvd_ring r={{{0,0,0,0}},0,0,0};uint64_t t=0;unsigned i;
 for(i=0;i<5;i++)dvd_ring_push(&r,1,90000u,180000u,100,3600u);   /* one VOBU read five times: one entry */
 CHECK(r.n==1);
 for(i=1;i<=4;i++)dvd_ring_push(&r,1,90000u+90000u*i,180000u+90000u*i,100+25*i,3600u);
 CHECK(r.n==4);
 CHECK(!dvd_ring_map(&r,45000u+100u,&t));                         /* the first VOBU fell out of the ring */
 CHECK(dvd_ring_map(&r,90000u+100u,&t)&&t==(uint64_t)125*3600u+200u);   /* an older VOBU still holds its pictures */
 CHECK(dvd_ring_map(&r,225000u,&t)&&t==(uint64_t)200*3600u);       /* the newest */
 CHECK(!dvd_ring_map(&r,270000u,&t));                              /* past the newest: not read yet */
 dvd_ring_push(&r,2,0x10000u,0x20000u,7,3600u);                    /* another title: the ring starts again */
 CHECK(r.n==1&&r.ttn==2&&!dvd_ring_map(&r,225000u,&t));
}
/* the feed in a menu, with an unknown rate or a cell past the table: no VOBU (no sample from such a picture) */
static void feed_rules(void){
 struct dvd_ring r;uint64_t t;
 reset();nv_feed(0x10000u,0x20000u,0x40u);published(&r);CHECK(r.n==1);
 n_domain=4;nv_feed(0x30000u,0x40000u,0x40u);published(&r);CHECK(r.n==0);
 n_domain=1;n_fps=24;nv_feed(0x10000u,0x20000u,0x40u);published(&r);CHECK(r.n==0);
 n_fps=25;n_cell=256;nv_feed(0x10000u,0x20000u,0x40u);published(&r);CHECK(r.n==0);
 n_cell=0;n_starts[0]=0x00050010u;nv_feed(0x10000u,0x20000u,0x40u);published(&r);   /* cell 0: start 0 */
 CHECK(r.n==1&&dvd_ring_map(&r,0x8000u,&t)&&t==0);
}

/* ---- a sample into the media clock ---- */
static void sample_publishes(void){
 struct ub_clock_snap s;memset(&s,0,sizeof s);
 reset();n_fps=25;nv_feed(0x10000u,0x110000u,0x00000100u);   /* 1 s into the title at S_PTM */
 dc_sync(1000);
 dc_sample(0x8000u+900u,1000);
 CHECK(!ub_clock_read(&s)&&(s.flags&UB_CLK_VALID)&&(s.flags&UB_CLK_PRECISE)&&!(s.flags&UB_CLK_PAUSED)&&s.play_gen==1);
 CHECK(((uint64_t)s.ticks_hi<<32|s.ticks_lo)==(25u*3600u+1800u)/2u&&dc.samples==1);
 f_ms=1020;dc_sample(0x8000u+900u,1020);f_ms=1040;dc_sample(0x8000u+900u,1040);   /* a frozen picture: paused */
 CHECK(!ub_clock_read(&s)&&(s.flags&UB_CLK_PAUSED));
 dc_sample(0x7f000000u,1040);CHECK(dc.unmatched==1&&dc.samples==3);   /* held by no VOBU: no sample */
 f_gen=2;dc_sample(0x8000u+1800u,1060);CHECK(dc.samples==3);           /* the playback ended meanwhile: dropped */
 dc_sync(1060);memset(&s,0,sizeof s);CHECK(ub_clock_read(&s)==0&&!(s.flags&UB_CLK_VALID)&&s.play_gen==2);
}

/* ---- stock's title time beside Helper's in the log ---- */
static unsigned log_count(const char *needle){
 char l[512];unsigned n=0;FILE *f=fopen(UB_LOG_FILE,"r");
 if(!f)return 0;
 while(fgets(l,sizeof l,f))n+=strstr(l,needle)!=0;
 fclose(f);return n;
}
/* stock's word: seconds in the low half, frames (signed) in the high half; a line at the first sample, then at the
 * first sample after the word changed, at most every 10 s; an unchanged word gives none */
static void title_time_line(void){
 reset();unlink(UB_LOG_FILE);n_fps=25;n_title_time=1u|12u<<16;
 nv_feed(0x10000u,0x110000u,0x00000100u);dc_sync(1000);
 dc_sample(0x8000u+900u,1000);
 CHECK(log_count("dvdclk: gen 1: first sample, vpts 33668 title45 45900, stock 1 s 12 f of 25 fps")==1);
 n_title_time=2u;dc_sample(0x8000u+900u,5000);          /* changed, 4 s later: no line */
 dc_sample(0x8000u+900u,12000);                          /* 11 s later, unchanged since the last sample: no line */
 n_title_time=3u|0xfffeu<<16;dc_sample(0x8000u+900u,12500);   /* changed, 11.5 s after the last line */
 n_title_time=4u;dc_sample(0x8000u+900u,13000);          /* changed again, 0.5 s later: no line */
 CHECK(log_count("title time")==1);
 CHECK(log_count("dvdclk: gen 1: title time vpts 33668 title45 45900, stock 3 s -2 f of 25 fps")==1);
}

/* ---- the handle follows the shown subtitle: idle, no VPTS wait and no handle ---- */
static void idle_holds_nothing(void){
 reset();f_shown=0;
 CHECK(dc_pass()==0&&gets==0&&opens==0);                  /* nothing shown: no handle, no wait */
 f_shown=1;get_rc=7;
 CHECK(dc_pass()==1&&opens==1&&gets==1&&dc.open);         /* shown: open, one wait (a timeout here) */
 f_live=0;
 CHECK(dc_pass()==0&&closes==1&&!dc.open&&gets==1);       /* the playback ended: closed, no more waits */
 CHECK(dc_pass()==0&&gets==1);
}
/* ---- the quiesce ---- */
static int quiesce_rc;static sem_t quiesced,seam_sem;static uint32_t seam_busy[4];static unsigned seam_n;
static void *quiesce_thread(void *u){(void)u;quiesce_rc=ub_dvd_clock_quiesce();sem_post(&quiesced);return 0;}
static void seam_record(int where,uint32_t value){if(where==1&&seam_n<4){seam_busy[seam_n++]=value;sem_post(&seam_sem);}}
static void *open_thread(void *u){(void)u;(void)dc_open();return 0;}
/* an open in progress when the quiesce comes: "closed" only after it returned and its handle was closed */
static void quiesce_waits_for_open(void){
 pthread_t o,q;
 reset();seam_n=0;dc_test_seam=seam_record;__atomic_store_n(&open_blocks,1,__ATOMIC_RELEASE);
 CHECK(!pthread_create(&o,0,open_thread,0));
 if(sem_wait_s(&in_open,3)){failures++;pthread_detach(o);return;}
 CHECK(!pthread_create(&q,0,quiesce_thread,0));
 if(sem_wait_s(&seam_sem,3)){failures++;pthread_detach(q);sem_post(&open_go);pthread_detach(o);return;}
 CHECK(seam_busy[0]==1);                        /* the quiesce saw the open in progress */
 sem_post(&open_go);pthread_join(o,0);
 if(sem_wait_s(&quiesced,3)){failures++;pthread_detach(q);return;}
 pthread_join(q,0);
 CHECK(quiesce_rc==0&&opens==1&&closes==1&&!dc.open&&!dc.opening&&cancels==0);
 ub_dvd_clock_resume();CHECK(dc.hold==0);
}
/* a pump thread that does not end (a wait never cancelled) is a failure, not a hang */
static void join_s(pthread_t t,int seconds){
 struct timespec ts;clock_gettime(CLOCK_REALTIME,&ts);ts.tv_sec+=seconds;
 if(pthread_timedjoin_np(t,0,&ts)){failures++;printf("FAIL dvd_clock_test: the pump thread did not end\n");pthread_detach(t);}
}
static volatile int pump_stop;
static void *pump_thread(void *u){(void)u;while(!__atomic_load_n(&pump_stop,__ATOMIC_ACQUIRE)){if(!dc_pass())sched_yield();}if(dc.open)dc_close();return 0;}
/* a VPTS wait under way: the quiesce cancels it and returns once the thread closed; a resume opens again */
static void quiesce_cancels(void){
 pthread_t p,q;
 reset();get_rc=-1;pump_stop=0;
 CHECK(!pthread_create(&p,0,pump_thread,0));
 if(sem_wait_s(&in_get,3)){failures++;__atomic_store_n(&pump_stop,1,__ATOMIC_RELEASE);pthread_detach(p);return;}
 CHECK(!pthread_create(&q,0,quiesce_thread,0));
 if(sem_wait_s(&quiesced,3)){failures++;pthread_detach(q);}else pthread_join(q,0);
 CHECK(quiesce_rc==0&&cancels==1&&__atomic_load_n(&closes,__ATOMIC_ACQUIRE)==1);
 ub_dvd_clock_resume();
 CHECK(!sem_wait_s(&in_get,3)&&__atomic_load_n(&opens,__ATOMIC_ACQUIRE)==2);
 __atomic_store_n(&pump_stop,1,__ATOMIC_RELEASE);
 CHECK(ub_dvd_clock_quiesce()==0);join_s(p,3);
}
/* a wait that ignores the cancel: the quiesce gives up at its bound; the thread closes when the wait ends */
static void quiesce_bounded(void){
 pthread_t p,q;
 reset();get_rc=-1;pump_stop=0;__atomic_store_n(&ignore_cancel,1,__ATOMIC_RELEASE);
 CHECK(!pthread_create(&p,0,pump_thread,0));
 if(sem_wait_s(&in_get,3)){failures++;__atomic_store_n(&pump_stop,1,__ATOMIC_RELEASE);pthread_detach(p);return;}
 CHECK(!pthread_create(&q,0,quiesce_thread,0));
 if(sem_wait_s(&quiesced,4)){failures++;pthread_detach(q);}else pthread_join(q,0);
 CHECK(quiesce_rc==-1);
 __atomic_store_n(&pump_stop,1,__ATOMIC_RELEASE);
 __atomic_store_n(&ignore_cancel,0,__ATOMIC_RELEASE);sem_post(&release_get);join_s(p,3);
 CHECK(!dc.open&&__atomic_load_n(&closes,__ATOMIC_ACQUIRE)==1);
}

/* ---- a player's records: every VPTS sample taken in a title window is held by the VOBUs the feed had seen by the
 * sample's time, newest first. The feed's ring empties in a menu or a stop (domain not 1: classes MENU, NONE); a sample
 * from before the window (the log's stamp: 0.1 s) is no sample of it; one taken before a line's NV_PCK read (its "at")
 * sees the ring without that VOBU. ---- */
static int held_at(const struct dvd_ring *before,const struct dvd_ring *after,uint32_t v,uint32_t ms,uint32_t at,unsigned *lag1){
 const struct dvd_ring *r=ms<at?before:after;uint64_t t;
 const struct dvd_vobu *newest=&r->e[(r->head+DVD_RING-1u)%DVD_RING];
 if(!dvd_ring_map(r,v,&t))return 0;
 if(((v-newest->s45)&0x7fffffffu)>=newest->len45)(*lag1)++;
 return 1;
}
/* Each line goes through the NV_PCK hook itself (domain 1 in TITLE/UNKNOWN windows, a menu's otherwise; the PGC rate
 * and C_ELTM from the line, cell 0). After a menu dip the film's first VOBU line carries the samples taken between
 * the SHOW and that NV_PCK: the menu's frozen VPTS, which the ring (emptied by the menu's NV_PCK) holds nowhere, so
 * the clock takes none of them; dvd_run1.log contains 59-71 per return (1.3-1.45 s). */
#define REPLAY_GAP_MAX 100u   /* limit per SHOW/OPEN, above the fixture's largest gap (71 samples) */
static void replay_run1(void){
 char l[700],cls[16]="";FILE *f=fopen(UB_DVD_RUN1_FIXTURE,"r");struct dvd_ring before,after;
 unsigned checked=0,held=0,lag1=0,since=0,menu_lines=0,menu_empty=0,returns=0,gap_due=0,menu_seen=0,gap_max=0;
 if(!f){failures++;printf("FAIL dvd_clock_test: no fixture\n");return;}
 reset();n_cell=0;
 while(fgets(l,sizeof l,f)){
  const char *p;unsigned s,e,se,eltm,tsec,tfr,fps,n,first,fms,last,lms,at,same,ds,dt,ttn;
  if((p=strstr(l," class "))&&strstr(l," L wake ")){
   char was[16];memcpy(was,cls,sizeof was);
   if(sscanf(p," class %15s",cls)!=1)cls[0]=0;
   if(!strcmp(cls,"MENU"))menu_seen=1;
   if(!strcmp(cls,"TITLE")&&strcmp(was,"TITLE")){
    if(sscanf(l," %u.%u",&ds,&dt)==2)since=ds*1000u+dt*100u+100u;
    if(menu_seen)gap_due=1;
    menu_seen=0;
   }
   if((p=strstr(l," tt 0x0 0x1 "))&&sscanf(p," tt 0x0 0x1 %u",&ttn)==1)n_ttn=ttn;
   continue;
  }
  if(!strstr(l,"dvdclk: vobu "))continue;
  if(!(p=strstr(l," at "))||sscanf(p," at %u s %u e %u se %u eltm %x tt %u:%u fps %u",&at,&s,&e,&se,&eltm,&tsec,&tfr,&fps)!=8)continue;
  if(!(p=strstr(l,"| vpts n "))||sscanf(p,"| vpts n %u first %u @%u last %u @%u step %*u..%*u same %u",&n,&first,&fms,&last,&lms,&same)!=6)continue;
  published(&before);
  n_domain=!strcmp(cls,"TITLE")||!strcmp(cls,"UNKNOWN")?1u:4u;n_fps=fps;
  nv_feed(s,e,eltm);published(&after);
  if(n_domain!=1u){menu_lines++;if(!after.n)menu_empty++;continue;}   /* a menu's NV_PCK empties the ring */
  if(!n||strcmp(cls,"TITLE"))continue;
  if(gap_due){   /* the film's first VOBU after a menu: the frozen menu samples before it, held nowhere */
   uint64_t t;unsigned frozen=same+1u;
   gap_due=0;returns++;
   if(frozen>gap_max)gap_max=frozen;
   if(dvd_ring_map(&before,first,&t)||frozen>REPLAY_GAP_MAX){failures++;printf("FAIL dvd_clock_test: replay: menu gap %u samples, first %u held %d: %s",frozen,first,dvd_ring_map(&before,first,&t),l);}
  }
  if(fms>=since){checked++;if(held_at(&before,&after,first,fms,at,&lag1))held++;else printf("FAIL dvd_clock_test: replay: first %u held by no VOBU: %s",first,l);}
  if(lms>=since){checked++;if(held_at(&before,&after,last,lms,at,&lag1))held++;else printf("FAIL dvd_clock_test: replay: last %u held by no VOBU: %s",last,l);}
 }
 fclose(f);
 CHECK(checked>=1400&&held==checked&&lag1>0);   /* the ring's older VOBUs are needed, and enough */
 CHECK(menu_lines>=5&&menu_empty==menu_lines);    /* every menu NV_PCK empties the ring */
 CHECK(returns>=5&&gap_max>=50);                  /* the menu-to-film gaps are in the records, and bounded */
 printf("dvd_clock_test: replay: %u samples of title lines, %u held, %u by an older VOBU; %u menu NV_PCKs; %u returns from a menu, largest gap %u samples\n",
        checked,held,lag1,menu_lines,returns,gap_max);
}

/* ---- play_dat in the process's memory (playdat_mem.c): the controller's record outlives a title change ---- */
void ub_playdat_test_reset(void) UB_BD_LOCAL;
static void playdat_kept(void){
 struct ub_playdat h,h2;int32_t a[5];uint32_t on=9;
 ub_playdat_test_reset();
 CHECK(!ub_playdat_attrs(a,&on)&&!on&&!a[1]&&!a[2]&&!a[3]);                /* Off and zero at the process start */
 CHECK(!ub_playdat_set_byte5(1)&&!ub_playdat_set_sync(-3));
 CHECK(!ub_playdat_attrs(a,&on)&&on==1);
 CHECK(!ub_playdat_begin(&h)&&h.record[5]==1&&(int8_t)h.record[3]==-3);
 CHECK(ub_playdat_begin(&h2)==-2);                                          /* held: busy, never a wait */
 CHECK(!ub_playdat_write(&h,1,0x77)&&ub_playdat_write(&h,8,1)==-1);ub_playdat_end(&h);
 CHECK(!ub_playdat_start(-2,3,4,5,0)&&!ub_playdat_begin(&h));
 CHECK((int8_t)h.record[0]==-2&&h.record[1]==0x77&&h.record[2]==3&&h.record[3]==4&&h.record[4]==5&&h.record[5]==0);
 ub_playdat_end(&h);
 CHECK(!ub_playdat_start(1,1,1,1,-1)&&!ub_playdat_attrs(a,&on)&&!on&&a[1]==1&&a[2]==-1&&a[3]==1);   /* on < 0: b5 kept */
}

int main(void){
 unlink(UB_LOG_FILE);
 sem_init(&in_open,0,0);sem_init(&open_go,0,0);sem_init(&in_get,0,0);sem_init(&cancel_sem,0,0);sem_init(&release_get,0,0);
 sem_init(&quiesced,0,0);sem_init(&seam_sem,0,0);
 UB_CASE("time",vectors);
 UB_CASE("time",rate_from_pgc);
 UB_CASE("time",output_modes);
 UB_CASE("ring",ring_rules);
 UB_CASE("ring",feed_rules);
 UB_CASE("clock",sample_publishes);
 UB_CASE("clock",title_time_line);
 UB_CASE("clock",idle_holds_nothing);
 UB_CASE("quiesce",quiesce_waits_for_open);
 UB_CASE("quiesce",quiesce_cancels);
 UB_CASE("quiesce",quiesce_bounded);
 UB_CASE("replay",replay_run1);
 UB_CASE("playdat",playdat_kept);
 if(ub_case_finish())failures++;
 if(failures)printf("dvd_clock_test FAILED: %d failed checks\n",failures);
 else printf("dvd_clock_test passed: %u cases\n",ub_case_count);
 return failures?1:0;
}
