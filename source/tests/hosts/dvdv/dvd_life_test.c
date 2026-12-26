/* apl_meda_dvdv's life adapter (hosts/dvdv/dvd_life.c) against a scripted stock and a fake record: the decision table,
 * the observation rules (a refused or split title read keeps everything), the admission gate, the fences, the token,
 * the exit latch, the wake protocol, and the replay of the adapter's own lines (and of recorded ones) through the pure
 * functions. Interleavings go through the adapter's seams and the fakes, never through sleeps; a bounded semaphore wait
 * only turns a hang into a failure. */
#define UB_CASE_TEST "dvd_life_test"
#define _GNU_SOURCE
#include "hosts/dvdv/dvd_life.c"
#include <semaphore.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
static int failures;
#include "tests/ub_test_case.h"
#define CHECK(c) do{if(!(c)){printf("FAIL dvd_life_test:%d: %s\n",__LINE__,#c);failures++;}}while(0)

/* ---- the scripted stock ---- */
static struct world { uint32_t rc_s,state,domain,rc_t,tt_domain,ttn; void (*after_state)(void),(*after_tt)(void); } wd;
uint32_t DVD_Current_State(uint32_t out[3]){
 uint32_t rc=wd.rc_s;
 if(!rc){out[0]=wd.state;out[1]=wd.domain;out[2]=0;}
 if(wd.after_state){void (*f)(void)=wd.after_state;wd.after_state=0;f();}
 return rc;
}
uint32_t DVD_Current_TT_Info(uint32_t *domain,uint32_t *ttn,uint32_t info[5]){
 uint32_t rc=wd.rc_t;
 if(!rc){*domain=wd.tt_domain;*ttn=wd.ttn;memset(info,0,20);}
 if(wd.after_tt){void (*f)(void)=wd.after_tt;wd.after_tt=0;f();}
 return rc;
}
static void w_title(uint32_t t){wd=(struct world){0,0x10000000u,1,0,1,t,0,0};}
static void w_menu(void){wd=(struct world){0,0x10000000u,4,0xa0080002u,0,0,0,0};}
static void w_stopped(void){wd=(struct world){0,0x40000000u,0x10,0xa0080002u,0,0,0,0};}
static void w_closed(void){wd=(struct world){UB_DVD_NAVI_CLOSED,0,0,0,0,0,0,0};}
/* a title still playing but unqueryable: the domain stays 1, TT_Info refuses (state outside 0x167ffc00) */
static void w_transient(uint32_t state){wd=(struct world){0,state,1,0xa0080003u,0,0,0,0};}

/* ---- the fake record (sub_host.h) and the firmware switch ---- */
static struct rec { uint32_t gen,live; int admits,admit_rc,waits,ends,end0,inside,overlap,displays,last_mode,on_count;
                    sem_t end_go;int end_blocks; void (*in_wait)(void),(*in_admit)(void); } rc_;
static pthread_mutex_t rec_mx=PTHREAD_MUTEX_INITIALIZER;
int ub_life_bootstrap(void){return 1;}
uint32_t ub_life_play_gen(void){return __atomic_load_n(&rc_.gen,__ATOMIC_ACQUIRE);}
uint32_t ub_life_live_gen(void){return __atomic_load_n(&rc_.live,__ATOMIC_ACQUIRE);}
int ub_life_live(void){return ub_life_live_gen()!=0;}
int ub_life_open_admit(const char *path,struct ub_life_ticket *t){
 (void)path;
 pthread_mutex_lock(&rec_mx);rc_.admits++;pthread_mutex_unlock(&rec_mx);
 if(rc_.admit_rc)return rc_.admit_rc;
 __atomic_store_n(&rc_.gen,rc_.gen+1,__ATOMIC_RELEASE);__atomic_store_n(&rc_.live,rc_.gen,__ATOMIC_RELEASE);
 if(rc_.in_admit){void (*f)(void)=rc_.in_admit;rc_.in_admit=0;f();}
 t->mine=rc_.gen;t->deadline=0;t->started=0;return 0;
}
int ub_life_open_wait(const struct ub_life_ticket *t){(void)t;rc_.waits++;if(rc_.in_wait){void (*f)(void)=rc_.in_wait;rc_.in_wait=0;f();}return 0;}
int ub_life_session_end(int notify,int (*original)(int)){
 int in=__atomic_add_fetch(&rc_.inside,1,__ATOMIC_ACQ_REL);
 if(in>1)__atomic_store_n(&rc_.overlap,1,__ATOMIC_RELEASE);
 pthread_mutex_lock(&rec_mx);rc_.ends++;if(!notify)rc_.end0++;pthread_mutex_unlock(&rec_mx);
 if(__atomic_load_n(&rc_.end_blocks,__ATOMIC_ACQUIRE)){__atomic_store_n(&rc_.end_blocks,0,__ATOMIC_RELEASE);sem_wait(&rc_.end_go);}
 __atomic_store_n(&rc_.live,0,__ATOMIC_RELEASE);
 __atomic_sub_fetch(&rc_.inside,1,__ATOMIC_ACQ_REL);
 (void)original;return 0;
}
int ub_hook_set_display(uint32_t mode){rc_.displays++;rc_.last_mode=(int)mode;if(!mode)rc_.on_count++;return 0;}

/* ---- the clock unit and the originals ---- */
static int quiesces,resumes,ps_rc,tm_calls,tm_code;
static sem_t ps_in,ps_go;static int ps_blocks;
int ub_dvd_clock_quiesce(void){__atomic_add_fetch(&quiesces,1,__ATOMIC_ACQ_REL);return 0;}
void ub_dvd_clock_resume(void){__atomic_add_fetch(&resumes,1,__ATOMIC_ACQ_REL);}
static int orig_playstop(void){if(__atomic_load_n(&ps_blocks,__ATOMIC_ACQUIRE)){sem_post(&ps_in);sem_wait(&ps_go);}return ps_rc;}
static void orig_terminate(int code){tm_calls++;tm_code=code;}
static int notify_calls;static void orig_notify(uint32_t *ev){(void)ev;notify_calls++;}

static int sem_wait_s(sem_t *s,int seconds){   /* only a failure ever waits this long */
 struct timespec t;clock_gettime(CLOCK_REALTIME,&t);t.tv_sec+=seconds;
 while(sem_timedwait(s,&t)){if(errno!=EINTR)return -1;}
 return 0;
}
static void reset(void){
 dvd_life_test_reset();
 ub_precision_wake_init(&dl.wake);
 dl.l_started=1;   /* no L thread: the tests call dl_pass themselves */
 memset(&wd,0,sizeof wd);
 sem_destroy(&rc_.end_go);
 memset(&rc_,0,sizeof rc_);sem_init(&rc_.end_go,0,0);
 quiesces=resumes=ps_rc=tm_calls=tm_code=notify_calls=0;ps_blocks=0;
 sem_destroy(&ps_in);sem_destroy(&ps_go);sem_init(&ps_in,0,0);sem_init(&ps_go,0,0);
 ub_original_dvd_playstop=orig_playstop;ub_original_dvd_terminate=orig_terminate;ub_original_dvd_notify=orig_notify;
}
static void run(void){while(dl_pass(ub_precision_wake_generation(&dl.wake))){}}
/* a title playing with G shown: one Open admitted for title t and its On posted */
static void shown(uint32_t t){w_title(t);run();CHECK(rc_.admits==1&&dl.lgen==1&&dl.lttn==t&&dl.shown==1&&rc_.on_count==1);}
static void *ps_thread(void *u){(void)u;(void)ub_hook_dvd_playstop();return 0;}
static void *tm_thread(void *u){(void)u;ub_hook_dvd_terminate(7);return 0;}
static void *l_thread(void *u){(void)u;run();return 0;}

/* ---- the cases ---- */
/* every class x view cell of the pure decision, and the classes of the stock answers */
static void decide_table(void){
 struct dvd_view none={0,0,0},hid={5,2,0},on={5,2,1};
 enum dvd_class c;
 for(c=DVD_C_NONE;c<=DVD_C_UNKNOWN;c++)CHECK(dvd_decide(c,2,&none)==(c==DVD_C_TITLE?DVD_A_OPEN:DVD_A_NOTHING));
 CHECK(dvd_decide(DVD_C_NONE,0,&hid)==DVD_A_END&&dvd_decide(DVD_C_NONE,0,&on)==DVD_A_END);
 CHECK(dvd_decide(DVD_C_TITLE,2,&hid)==DVD_A_SHOW&&dvd_decide(DVD_C_TITLE,2,&on)==DVD_A_NOTHING);
 CHECK(dvd_decide(DVD_C_TITLE,3,&hid)==DVD_A_END&&dvd_decide(DVD_C_TITLE,3,&on)==DVD_A_END);
 CHECK(dvd_decide(DVD_C_MENU,0,&hid)==DVD_A_NOTHING&&dvd_decide(DVD_C_MENU,0,&on)==DVD_A_HIDE);
 CHECK(dvd_decide(DVD_C_UNKNOWN,0,&hid)==DVD_A_NOTHING&&dvd_decide(DVD_C_UNKNOWN,0,&on)==DVD_A_NOTHING);
 {struct dvd_obs o={UB_DVD_NAVI_CLOSED,0,0,0,0,0,0};CHECK(dvd_classify(&o)==DVD_C_NONE);
  o.rc_s=0xa008000eu;CHECK(dvd_classify(&o)==DVD_C_UNKNOWN);   /* not the closed answer: no fact */
  o=(struct dvd_obs){0,0x40000000u,0x10,0,0,0,0};CHECK(dvd_classify(&o)==DVD_C_NONE);
  o.domain=0;CHECK(dvd_classify(&o)==DVD_C_NONE);
  o.domain=2;CHECK(dvd_classify(&o)==DVD_C_MENU);o.domain=8;CHECK(dvd_classify(&o)==DVD_C_MENU);
  o.domain=3;CHECK(dvd_classify(&o)==DVD_C_UNKNOWN);
  o=(struct dvd_obs){0,0x10000000u,1,1,0,1,4};CHECK(dvd_classify(&o)==DVD_C_TITLE);
  o.tt_read=0;CHECK(dvd_classify(&o)==DVD_C_UNKNOWN);}
}
/* a Pause pending (0x08000000) and a next-program request (0x20, 0x40): G, its display and the record stay */
static void pause_pending_keeps(void){
 static const uint32_t states[]={0x08000000u,0x20u,0x40u,0x20000000u};
 for(unsigned i=0;i<sizeof states/sizeof *states;i++){
  reset();shown(2);
  w_transient(states[i]);CHECK(!dl_pass(0));
  CHECK(rc_.ends==0&&dl.lgen==1&&dl.shown==1&&rc_.displays==1&&rc_.admits==1);
  w_title(2);run();CHECK(rc_.ends==0&&rc_.admits==1&&rc_.displays==1);   /* settled: nothing to change */
 }
}
static void next_pg_keeps(void){reset();shown(1);w_transient(0x20u);run();w_title(1);run();CHECK(!rc_.ends&&rc_.admits==1&&dl.shown==1);}
/* the domain moved between the two reads: TT_Info refuses (0xa0080002) or answers the new domain (resume flag) */
static void split_read_keeps(void){
 reset();shown(2);
 wd.tt_domain=2;wd.ttn=5;run();          /* answered, but for domain 2 */
 CHECK(!rc_.ends&&dl.lgen==1&&dl.shown==1);
 wd.rc_t=0xa0080002u;run();CHECK(!rc_.ends&&dl.lgen==1&&dl.shown==1);
}
/* UNKNOWN never posts an On, and never admits an Open */
static void no_on_from_unknown(void){
 reset();w_transient(0x08000000u);run();CHECK(!rc_.admits&&!rc_.displays);
 reset();w_title(3);rc_.in_wait=w_menu;run();   /* an Open, then a menu before the confirming read */
 CHECK(rc_.admits==1&&!rc_.on_count);
 w_transient(0x08000000u);run();CHECK(!rc_.on_count&&!rc_.ends);
 w_title(3);run();CHECK(rc_.on_count==1);
}
/* the title changed while the Open waited (O2): the read after it ends G instead of showing it */
static void w_title3(void){w_title(3);}
static void title_change_in_o2(void){
 reset();w_title(2);rc_.in_wait=w_title3;run();
 CHECK(rc_.admits==2&&rc_.ends==1&&dl.lgen==2&&dl.lttn==3&&rc_.on_count==1);
}
/* a PlayStop latched between L's read and its admission: no Open inside the fence; after it, one */
static pthread_t ps_t;
static void seam_start_ps(int where){
 if(where!=0)return;
 dl_test_seam=0;
 if(pthread_create(&ps_t,0,ps_thread,0)||sem_wait_s(&ps_in,5))failures++;   /* the PlayStop in its original */
}
static void no_open_inside_fence(void){
 reset();w_title(2);__atomic_store_n(&ps_blocks,1,__ATOMIC_RELEASE);
 dl_test_seam=seam_start_ps;
 CHECK(dl_pass(0)==1&&!rc_.admits);   /* the gate saw the fence move: read again */
 CHECK(dl_pass(0)==0&&!rc_.admits);   /* the fence is odd: the read is discarded until its completion wakes L */
 sem_post(&ps_go);pthread_join(ps_t,0);
 run();CHECK(rc_.admits==1&&dl.lgen==1);
}
/* a fence that comes while L's O1 runs waits for it (the gate's `opening`), then latches */
static sem_t fence_waits;
static void seam_fence(int where){if(where==3)sem_post(&fence_waits);}
static void admit_with_ps(void){
 if(pthread_create(&ps_t,0,ps_thread,0)||sem_wait_s(&fence_waits,2)){failures++;return;}
 CHECK(dl.fence==0);   /* not latched while O1 runs */
}
static void fence_waits_for_admission(void){
 reset();sem_destroy(&fence_waits);sem_init(&fence_waits,0,0);
 w_title(2);dl_test_seam=seam_fence;rc_.in_admit=admit_with_ps;
 CHECK(dl_pass(0)==1&&rc_.admits==1);
 pthread_join(ps_t,0);dl_test_seam=0;
 CHECK(dl.fence==2&&rc_.ends==1);   /* the PlayStop then ended the admitted generation */
}
/* a PlayStop that ran entirely during L's read: the read is stale and is not acted on */
static void ps_now(void){(void)ub_hook_dvd_playstop();w_stopped();}
static void stale_read_discarded(void){
 reset();w_title(2);wd.after_tt=ps_now;
 run();CHECK(!rc_.admits&&rc_.ends==0&&dl.fence==2);
}
/* PlayStop and Terminate at the same time: the token orders the endings, the latch stops every Open */
static void ps_tm_together(void){
 pthread_t a,b;
 reset();shown(2);__atomic_store_n(&ps_blocks,1,__ATOMIC_RELEASE);
 CHECK(!pthread_create(&a,0,ps_thread,0));CHECK(!sem_wait_s(&ps_in,5));   /* PlayStop in its original */
 CHECK(!pthread_create(&b,0,tm_thread,0));pthread_join(b,0);
 CHECK(tm_calls==1&&tm_code==7&&rc_.ends==2&&rc_.end0==1&&!rc_.overlap&&quiesces==2);
 sem_post(&ps_go);pthread_join(a,0);
 CHECK(resumes==1&&dl.fence==2);
 w_title(2);run();CHECK(rc_.admits==1&&rc_.ends==2);
}
/* L's ending and a PlayStop's: one at a time (the token) */
static sem_t tok_waiting;
static void seam_token(int where){if(where==1)sem_post(&tok_waiting);}
static void ps_during_l_ending(void){
 pthread_t l,p;
 reset();shown(2);sem_destroy(&tok_waiting);sem_init(&tok_waiting,0,0);
 w_stopped();__atomic_store_n(&rc_.end_blocks,1,__ATOMIC_RELEASE);dl_test_seam=seam_token;
 CHECK(!pthread_create(&l,0,l_thread,0));
 while(!__atomic_load_n(&rc_.inside,__ATOMIC_ACQUIRE))sched_yield();   /* L inside its ending, the token held */
 CHECK(!pthread_create(&p,0,ps_thread,0));
 CHECK(!sem_wait_s(&tok_waiting,2));   /* the PlayStop waits for the token */
 pthread_mutex_lock(&rec_mx);CHECK(rc_.ends==1);pthread_mutex_unlock(&rec_mx);
 sem_post(&rc_.end_go);pthread_join(l,0);pthread_join(p,0);
 CHECK(!rc_.overlap&&rc_.ends==1);   /* G was ended once: the PlayStop found nothing live */
 dl_test_seam=0;
}
/* a PlayStop ended G between L's decision and its ending: L does not end it again */
static void seam_ps_now(int where){if(where==2){dl_test_seam=0;(void)ub_hook_dvd_playstop();}}
static void l_end_after_ps(void){
 reset();shown(2);w_stopped();dl_test_seam=seam_ps_now;
 run();CHECK(rc_.ends==1&&dl.lgen==0);
}
/* G ended outside L (a fence) while stock still reports the title: the next read opens a new generation */
static void resume_same_title(void){
 reset();shown(2);
 __atomic_store_n(&rc_.live,0,__ATOMIC_RELEASE);   /* the fence's ending */
 run();CHECK(rc_.admits==2&&dl.lgen==2&&rc_.on_count==2);
}
/* the notify hook only publishes: it returns while the token and the gate are held elsewhere */
static sem_t notified;
static void *notify_thread(void *u){uint32_t ev=*(uint32_t *)u;ub_hook_dvd_notify(&ev);sem_post(&notified);return 0;}
static void notify_never_blocks(void){
 pthread_t t;uint32_t ev=1u|0x400u,g;
 reset();shown(2);sem_destroy(&notified);sem_init(&notified,0,0);
 g=ub_precision_wake_generation(&dl.wake);
 tok_take();dl_lock();dl.opening=1;dl_unlock();
 CHECK(!pthread_create(&t,0,notify_thread,&ev));
 if(sem_wait_s(&notified,2)){failures++;pthread_detach(t);dl_lock();dl.opening=0;dl_unlock();tok_release();return;}
 pthread_join(t,0);
 CHECK(notify_calls==1&&ub_precision_wake_generation(&dl.wake)==g+1&&(dl.cb_words&0x401u)==0x401u&&rc_.ends==0);
 ev=0x400u;CHECK(!pthread_create(&t,0,notify_thread,&ev));CHECK(!sem_wait_s(&notified,2));pthread_join(t,0);
 CHECK(ub_precision_wake_generation(&dl.wake)==g+1);   /* PB_TM alone: no wake */
 dl_lock();dl.opening=0;dl_unlock();tok_release();
}
/* the process exit from no playback: the ending still runs (USB drained before exit) */
static void exit_from_idle_drains(void){reset();ub_hook_dvd_terminate(0);CHECK(rc_.ends==1&&rc_.end0==1&&quiesces==1&&tm_calls==1);}
/* after the exit latch nothing is opened */
static void no_open_after_exit(void){reset();ub_hook_dvd_terminate(0);w_title(1);run();CHECK(!rc_.admits&&!rc_.displays);}
/* a refused Open (no controller): L waits for the next wake, it does not retry at once */
static void refused_open_waits(void){reset();rc_.admit_rc=3;w_title(1);CHECK(dl_pass(0)==0&&rc_.admits==1&&!dl.lgen&&!dl.opening);}
/* a callback during the read: the wake taken before it makes L read again (with or without the eventfd) */
static void notify_in_read(void){uint32_t ev=1;ub_hook_dvd_notify(&ev);}
static sem_t waited;
static void *wait_thread(void *u){dl_wait(*(uint32_t *)u);sem_post(&waited);return 0;}
static void wake_during_read_rereads(void){
 for(int fd=0;fd<2;fd++){
  pthread_t t;uint32_t g;
  reset();sem_destroy(&waited);sem_init(&waited,0,0);
  if(fd){close(dl.wake.fd);dl.wake.fd=-1;}
  w_menu();g=ub_precision_wake_generation(&dl.wake);wd.after_state=notify_in_read;
  CHECK(dl_pass(g)==0);
  CHECK(!pthread_create(&t,0,wait_thread,&g));
  if(sem_wait_s(&waited,2)){failures++;pthread_detach(t);return;}   /* a wait that never ends */
  pthread_join(t,0);
 }
}
/* a menu dip keeps G: Off in the menu, On again on the same title, no ending, no new Open */
static void menu_dip_keeps(void){
 reset();shown(2);w_menu();run();CHECK(rc_.last_mode==1&&!dl.shown&&dl.lgen==1);
 w_title(2);run();CHECK(rc_.on_count==2&&!rc_.ends&&rc_.admits==1);
}
/* The replay: every "L wake" line carries the inputs of its decision; parsing one back and feeding the pure functions
 * gives its class and decision again. First the lines this test's adapter wrote, then recorded ones. */
static int replay_line(const char *l,int *acted){
 unsigned rs,st,dm,rt=0,td=0,tn=0,lg,lt,sh;char cls[16],act[16],tt[64];const char *p=strstr(l," L wake ");
 struct dvd_obs o;struct dvd_view v;enum dvd_class c;
 if(!p)return 0;
 p=strstr(p," state ");if(!p||sscanf(p," state %x %x %x tt %63[^c]class %15s view %u %u %u -> %15s",&rs,&st,&dm,tt,cls,&lg,&lt,&sh,act)!=9)return -1;
 o=(struct dvd_obs){rs,st,dm,0,0,0,0};
 if(tt[0]!='-'){if(sscanf(tt,"%x %x %u",&rt,&td,&tn)!=3)return -1;o.tt_read=1;o.rc_t=rt;o.tt_domain=td;o.ttn=tn;}
 c=dvd_classify(&o);
 if(strcmp(cls,dvd_class_name[c]))return -1;
 if(!strcmp(act,"DISCARD")||!strcmp(act,"EXITING"))return 1;
 v=(struct dvd_view){lg,lt,sh};
 if(strcmp(act,dvd_act_name[dvd_decide(c,o.ttn,&v)]))return -1;
 (*acted)++;return 1;
}
static int replay_file(const char *path,int *lines,int *acted){
 char l[600];FILE *f=fopen(path,"r");int bad=0;
 if(!f)return -1;
 while(fgets(l,sizeof l,f)){int r=replay_line(l,acted);if(r<0){printf("FAIL dvd_life_test: replay: %s",l);bad++;}else if(r)(*lines)++;}
 fclose(f);return bad;
}
static void replay(void){
 int lines=0,acted=0;
 reset();shown(2);w_transient(0x08000000u);run();w_menu();run();w_title(2);run();
 wd.tt_domain=2;run();w_title(4);run();w_stopped();run();w_closed();run();
 CHECK(replay_file(UB_LOG_FILE,&lines,&acted)==0&&lines>=8&&acted>=8);
 lines=acted=0;
 CHECK(replay_file(UB_DVD_REPLAY_FIXTURE,&lines,&acted)==0&&lines>=10);
}
/* dvd_run1.log: all 83 decisions again from their inputs */
static void replay_run1(void){
 int lines=0,acted=0;
 CHECK(replay_file(UB_DVD_RUN1_FIXTURE,&lines,&acted)==0&&lines==83&&acted>=70);
}
/* the L line ends with its own monotonic ms and the last callback's, which the notify hook stamps */
static void line_times(void){
 char l[600];FILE *f;unsigned ms=0,cbms=0;int found=0;
 reset();ub_hook_dvd_notify(0);   /* no word: no stamp */
 {uint32_t w=1;__atomic_store_n(&dl.l_started,1u,__ATOMIC_RELEASE);ub_hook_dvd_notify(&w);}
 CHECK(dl.cb_ms!=0);
 w_menu();run();
 f=fopen(UB_LOG_FILE,"r");
 while(f&&fgets(l,sizeof l,f)){const char *p=strstr(l," L wake ");if(p&&(p=strstr(p," fence "))&&sscanf(p," fence %*u ms %u cbms %u",&ms,&cbms)==2)found=1;}
 if(f)fclose(f);
 CHECK(found&&cbms==dl.cb_ms&&ms>=cbms&&ms-cbms<10000u);
}

int main(void){
 unlink(UB_LOG_FILE);
 sem_init(&rc_.end_go,0,0);sem_init(&ps_in,0,0);sem_init(&ps_go,0,0);sem_init(&tok_waiting,0,0);sem_init(&notified,0,0);sem_init(&waited,0,0);sem_init(&fence_waits,0,0);
 UB_CASE("pure",decide_table);
 UB_CASE("observe",pause_pending_keeps);
 UB_CASE("observe",next_pg_keeps);
 UB_CASE("observe",split_read_keeps);
 UB_CASE("observe",no_on_from_unknown);
 UB_CASE("observe",title_change_in_o2);
 UB_CASE("observe",menu_dip_keeps);
 UB_CASE("fence",no_open_inside_fence);
 UB_CASE("fence",fence_waits_for_admission);
 UB_CASE("fence",stale_read_discarded);
 UB_CASE("fence",ps_tm_together);
 UB_CASE("fence",ps_during_l_ending);
 UB_CASE("fence",l_end_after_ps);
 UB_CASE("fence",resume_same_title);
 UB_CASE("fence",exit_from_idle_drains);
 UB_CASE("fence",no_open_after_exit);
 UB_CASE("wake",notify_never_blocks);
 UB_CASE("wake",refused_open_waits);
 UB_CASE("wake",wake_during_read_rereads);
 UB_CASE("replay",replay);
 UB_CASE("replay",replay_run1);
 UB_CASE("replay",line_times);
 if(ub_case_finish())failures++;
 if(failures)printf("dvd_life_test FAILED: %d failed checks\n",failures);
 else printf("dvd_life_test passed: %u cases\n",ub_case_count);
 return failures?1:0;
}
