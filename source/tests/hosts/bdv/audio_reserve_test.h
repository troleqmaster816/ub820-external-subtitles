/* The rules of a track's reserve, one by one: the long track of audio_index_test.h with the real worker (units of 960 ticks). The
 * tables look at the worker's own decisions; the whole chain runs in tests/features/audio/walk. */
enum { RES_4S=UB_RES_READY/960, RES_20S=UB_RES_FULL/960, RES_1S=(UB_AUD_SPARE+959)/960, RES_BACK=(UB_RES_BEHIND+959)/960 };
static struct ub_aud_plan *res_track(void) { long_frame=4096; return long_track(6000); }
static void res_done(void) { large_audio.size=0; long_frame=32768; pread_fails=0; }
/* p's run is [from, to), asked for at; the worker's answer: how urgent, *move. */
static int res_owed(struct ub_aud_plan *p,uint32_t from,uint32_t to,uint32_t at,int64_t x,int *move) {
 struct ub_aud_raw *r=p->ctx;
 p->res.from=p->res.hole=from; p->res.to=to; p->res.at=at;
 r->supply.ord=to; r->supply.cold=0;
 LOCK(&aud);
 int rank=supply_owed(r,x,move);
 UNLOCK(&aud);
 return rank;
}
/* Rests of 0: nothing comes before a playing track that is short, except every other turn while it holds a second. */
static void reserve_order(void) {
 struct ub_aud_plan *p=res_track();
 if (!p) return;
 struct ub_aud_raw *r=p->ctx;
 struct ub_aud_io *io=aud.io;
 struct ub_aud_reserve *v=&p->res;
 int m;
 played(p);
 while (ub_aud_io_pass(&aud)) {}
 static const struct { uint32_t from,to,at,silent; uint8_t turn; int rank,move; } t[]={
  {1000,1000+RES_4S-1,1000,0,0,0,0}, {1000,1000+RES_4S,1000,0,0,4,0}, {1000,1000+RES_20S,1000,0,0,-1,0},
  {1000,1000+RES_1S-1,1000,0,1,0,0}, {1000,1000+RES_1S,1000,0,1,4,0},                 /* a pick's turn: from a second on */
  {1000,1001,1000,UB_AUD_POOR-1,1,0,0}, {1000,1001,1000,UB_AUD_POOR,1,4,0}, {1000,1001,1000,UB_AUD_POOR,0,0,0},
  {1000,1100,1100+RES_4S,0,0,0,0}, {1000,1100,1101+RES_4S,0,0,0,1}, {1000,1100,999,0,0,0,1},   /* going on, or a new run */
  {1000,6000,5999,0,0,-1,0}, {1000,6000,6000,0,0,-1,0},                               /* all there; past the end */
 };
 for (unsigned i=0;i<sizeof t/sizeof *t;i++) {
  v->count=6000; v->silent=t[i].silent; io->turn=t[i].turn;
  int rank=res_owed(p,t[i].from,t[i].to,t[i].at,0,&m);
  if (rank!=t[i].rank || (rank>=0 && m!=t[i].move)) { printf("order %u: rank %d move %d\n",i,rank,m); CHECK(0); }
 }
 /* The requested slot precedes the first decodable AU of a cold run. */
 v->hole=v->at=999; v->from=1000; v->to=r->supply.ord=1100;
 LOCK(&aud); int rank=supply_owed(r,0,&m); UNLOCK(&aud);
 CHECK(rank>=0 && !m);
 v->silent=0; io->turn=0;
 /* A blind read yields on the admission turn, except to its own file. */
 io->turn=1; v->waits=37; io->state=J_QUEUED;
 io->want.size=r->e.size; io->want.path_len=r->hold_len;
 memcpy(io->want.path,r->hold_path,r->hold_len);
 CHECK(res_owed(p,1000,1001,5000,0,&m)==0 && io->wait==37);
 io->want.path[0]^=1; io->wait=0;
 CHECK(res_owed(p,1000,1001,5000,0,&m)==4 && !io->wait);
 io->want.path[0]^=1; io->want.size++;
 CHECK(res_owed(p,1000,1001,5000,0,&m)==4);
 io->state=J_IDLE; io->turn=0; v->waits=0;
 /* what the decoder reads next is in memory: before other reads, but never before a pick's turn */
 r->lane=&io->lane[0]; r->lane->next_at=io->cache_at=1; io->cache_len=1; io->cache_of=r;
 CHECK(res_owed(p,1000,1000+RES_4S,1000,0,&m)==2);
 io->turn=1; CHECK(res_owed(p,1000,1000+RES_4S,1000,0,&m)==4);
 r->lane=NULL; io->turn=0;
 /* nobody reads it, it is broken, silent, or without a ring while both are given: nothing */
 CHECK(res_owed(p,1000,1001,UB_RES_NONE,0,&m)<0);
 v->broken=1; CHECK(res_owed(p,1000,1001,1000,0,&m)<0); v->broken=0;
 p->muted=1; CHECK(res_owed(p,1000,1001,1000,0,&m)<0); p->muted=0;
 aud.rd[0].open=0; CHECK(res_owed(p,1000,1001,1000,0,&m)<0); aud.rd[0].open=1;
 uint8_t *mem=v->mem;
 v->mem=NULL; io->rings=UB_RES_RINGS; CHECK(res_owed(p,1000,1001,1000,0,&m)<0);
 io->rings=1; CHECK(!res_owed(p,1000,1001,1000,0,&m) && m); v->mem=mem;
 /* the next track: after the playing one, overtaken or not */
 v->starts=0; v->cuts=io->cuts;
 CHECK(res_owed(p,1000,1100,0,1050*960ll,&m)==3 && !m);
 v->outrun=1; CHECK(res_owed(p,1000,1100,0,1050*960ll,&m)==1);
 CHECK(res_owed(p,1000,1100+RES_4S,0,1050*960ll,&m)==4);
 res_done();
}
/* The film overtakes the next track's run. While the run comes within its grace nothing is counted; then it begins anew, ahead of the film
 * by what it was behind and 4 s more. The third time ends it. A jump, or a file that has not answered yet, is no such defeat. */
static void reserve_chase(void) {
 struct ub_aud_plan *p=res_track();
 if (!p) return;
 struct ub_aud_io *io=aud.io;
 struct ub_aud_reserve *v=&p->res;
 int m;
 while (ub_aud_io_pass(&aud)) {}
#define FILM(u) ((int64_t)(u)*960+UB_RES_BEHIND)
 for (unsigned n=1;n<=3;n++) {
  v->cuts=io->cuts; v->lead=0;
  CHECK(res_owed(p,1000,1100,0,FILM(1050),&m)>=0 && v->at==1050 && v->due==1100+RES_4S/2);
  CHECK(res_owed(p,1050,1100,0,FILM(1099+RES_4S/2),&m)>=0 && !m && v->outrun==n-1);
  int rank=res_owed(p,1050,1100,0,FILM(1100+RES_4S/2),&m);
  CHECK(v->outrun==n && v->from==UB_RES_NONE && v->broken==(n==3) && (n==3 ? rank<0 : rank==1 && m));
  CHECK(v->lead==RES_4S/2+RES_4S && v->at==1100+RES_4S/2+v->lead && v->due==v->at+RES_4S);
 }
 v->broken=0; v->outrun=1; v->lead=0;
 /* a run begun ahead of the film is waited for */
 v->cuts=io->cuts;
 CHECK(res_owed(p,1000,1100,0,FILM(900),&m)>=0 && !m && v->at==1000);
 /* elsewhere after a cut, and no run yet: due counts from here */
 v->lead=RES_4S;
 aud.host.moved++;
 (void)film(io);
 CHECK(res_owed(p,1000,1100,0,FILM(100),&m)>=0 && m && !v->lead && v->from==UB_RES_NONE && v->at==100);
 aud.host.moved++;
 (void)film(io);
 CHECK(res_owed(p,1000,1100,0,FILM(3000),&m)>=0 && m && v->outrun==1 && v->at==3000 && v->due==3000+RES_4S);
 for (unsigned u=3000;u<5000;u+=500) {
  LOCK(&aud); v->from=v->to=UB_RES_NONE; (void)supply_owed(p->ctx,FILM(u),&m); UNLOCK(&aud);
  CHECK(v->outrun==1 && v->due==u+RES_4S);
 }
 put_plan(p);
 res_done();
}
/* What is called ready stays: the change that follows (stock asks for the format, a cut to a new element) finds the run in place, although
 * the worker looks a little before the film's clock. */
static void reserve_same_place(void) {
 struct ub_aud_plan *p=res_track();
 if (!p) return;
 struct ub_aud_reserve *v=&p->res;
 int m,ready=0,not_yet=0;
 while (ub_aud_io_pass(&aud)) {}
 CHECK(v->mem && !v->owes);
 for (int64_t x=1000*960-2*UB_RES_BEHIND;x<=1000*960+2*UB_RES_BEHIND;x+=240) {
  struct ub_ac_view view={.clock_valid=1,.x=x};
  v->from=v->hole=1000; v->to=1000+RES_20S;
  LOCK(&aud); int yes=position_at(p,&view)>0; UNLOCK(&aud);
  if (!yes) { not_yet++; continue; }
  ready++;
  v->cuts=aud.io->cuts;
  aud.io->cuts=++aud.host.moved;
  (void)res_owed(p,1000,1000+RES_20S,0,x,&m);
  if (m || v->from==UB_RES_NONE) { printf("ready at %lld, begun again\n",(long long)x); CHECK(0); break; }
 }
 CHECK(ready && not_yet);
 put_plan(p);
 res_done();
}
/* When a second is given up: 0.3 s before the film needs it. A film that stands, or whose clock is from before the last start, may wait for
 * us: 1.5 s. Nothing is late in a pause. */
static void reserve_late(void) {
 reset();
 struct ub_ac_view *v=&aud.host.core.view;
 int64_t seen=-1; uint32_t stood=0;
 *v=(struct ub_ac_view){.now=1,.play=1,.clock_valid=1,.clock_seq=2,.x=1000000};
 aud.host.old_clock=1; aud.host.film_known=1;
 CHECK(!late(&aud,1000000+UB_AUD_LEAD+1,50,&seen,&stood) && late(&aud,1000000+UB_AUD_LEAD,0,&seen,&stood));
 seen=-1; stood=0;
 for (unsigned ms=0;ms<UB_AUD_STAND_MS;ms+=50) CHECK(!late(&aud,2000000,ms ? 50 : 0,&seen,&stood));
 CHECK(late(&aud,2000000,50,&seen,&stood));                          /* it stood all the time */
 v->x+=100; CHECK(!late(&aud,2000000,50,&seen,&stood) && !stood);    /* it moves */
 v->clock_seq=1; aud.host.film_known=0; seen=-1; stood=0;
 CHECK(!late(&aud,900000,1000,&seen,&stood) && late(&aud,900000,500,&seen,&stood));   /* an old clock says nothing */
 v->play=0; CHECK(!late(&aud,0,100000,&seen,&stood));
}
/* Nothing owed, the worker sleeps: full, past the end, or behind a read that failed. What wakes it is stock's thread asking for another
 * place, and a new start asks anew where nothing came. */
static void reserve_rests(void) {
 struct ub_aud_plan *p=res_track();
 if (!p) return;
 struct ub_aud_reserve *v=&p->res;
 unsigned n=0;
 int c;
 while (n<1000 && ub_aud_io_pass(&aud)) n++;   /* its index as well */
 CHECK(n<1000 && !v->owes);
 played(p);
 look_at(p,1);
 while (n<2000 && ub_aud_io_pass(&aud)) n++;
 CHECK(n<2000 && !v->owes && v->to-v->from>=RES_20S);
 drain(aud.w.wake_fd);
 worker_stands=io_auto=1; (void)locate(&aud,&aud.rd[0],p,20*90000,21*90000,20*90000,90000,&c); worker_stands=io_auto=0;
 struct pollfd w={aud.w.wake_fd,POLLIN,0};
 CHECK(poll(&w,1,0)==1 && ub_aud_io_pass(&aud));
 while (ub_aud_io_pass(&aud)) {}
 /* the stick is gone: one step for the place, and rest */
 pread_fails=1; aud.io->cache_len=0;
 ub_aud_cancel(&aud,1);
 CHECK(v->at==UB_RES_NONE);   /* a jump invalidates the old place before START */
 start_el(0,0);
 CHECK(!v->broken && heard_units(p,50*90000,51*90000)<=0);
 for (n=0;n<100 && ub_aud_io_pass(&aud);n++) {}
 CHECK(n<100 && v->broken && !v->owes && !p->failed);
 pread_fails=0;
 CHECK(!ub_aud_io_pass(&aud));
 ub_aud_cancel(&aud,1); start_el(0,0);
 CHECK(!v->broken); look_at(p,50);
 res_done();
}
/* A run that nothing follows is heard to its end. A pick finds too little of it, and only a film whose place is known has come there. */
static void reserve_end(void) {
 struct ub_aud_plan *p=res_track();
 if (!p) return;
 struct ub_aud_reserve *v=&p->res;
 int c=0;
 while (ub_aud_io_pass(&aud)) {}
 played(p);
 LOCK(&aud); v->broken=1; UNLOCK(&aud);
 uint32_t to=v->to;
 int64_t end=(int64_t)to*960;
 CHECK(!locate(&aud,&aud.rd[0],p,end-90000,end+90000,end-90000,90000,&c) && c==93);   /* the part there is */
 CHECK(!locate(&aud,&aud.rd[0],p,end,end+90000,end,90000,&c) && !c && !p->failed);    /* silence, not a wait */
 struct ub_ac_view view={.clock_valid=1,.x=end-UB_RES_READY-960};
 LOCK(&aud);
 CHECK(!ub_aud_ran_out(p,end-1) && ub_aud_ran_out(p,end) && position_at(p,&view)==1);
 view.x+=960; CHECK(position_at(p,&view)==-1);
 v->broken=0; CHECK(!ub_aud_ran_out(p,end));
 UNLOCK(&aud);
 res_done();
}
/* Two reserves at most. A third track waits until one comes back, and none comes back while stock's thread copies from it. */
static void reserve_two(void) {
 struct ub_aud_plan *p=res_track(),*q[2]={0};
 if (!p) return;
 for (unsigned i=0;i<2;i++) { while (ub_aud_io_pass(&aud)) {} CHECK(!admit("Long.dts",p->size,&q[i]) && q[i]); }
 if (!q[0] || !q[1]) return;
 while (ub_aud_io_pass(&aud)) {}
 CHECK(aud.io->rings==2 && p->res.mem && q[0]->res.mem && !q[1]->res.mem);
 LOCK(&aud); p->muted=p->res.read=1; UNLOCK(&aud);
 while (ub_aud_io_pass(&aud)) {}
 CHECK(p->res.mem && !q[1]->res.mem);
 LOCK(&aud); p->res.read=0; UNLOCK(&aud);
 while (ub_aud_io_pass(&aud)) {}
 CHECK(aud.io->rings==2 && !p->res.mem && q[1]->res.mem && q[1]->res.to!=UB_RES_NONE);
 put_plan(p); put_plan(q[0]); put_plan(q[1]);
 while (ub_aud_io_pass(&aud)) {}
 CHECK(!aud.io->rings);
 /* A full pending reserve still cannot bind after a failed background comparison. */
 p=res_track();
 if (!p) return;
 while (supply_turn(&aud,4)) {}
 struct ub_aud_raw *r=p->ctx;
 CHECK(p->res.to>p->res.from && !p->res.starts && !r->index->stop);
 r->vol.digest^=1;
 scan_child(r);
 CHECK(r->drawn && !r->lost);
 clk+=1000;
 scan_child(r);
 CHECK(r->lost && p->failed && ub_aud_position(p,&aud.host)<0);
 put_plan(p);
 while (ub_aud_io_pass(&aud)) {}
 res_done();
}
/* The kernel's own figures for a thread: here this one stands in for the worker. */
static void worker_cost(void) {
 struct ub_aud_plan *p=res_track();
 if (!p) return;
 struct ub_aud_cost c;
 ub_aud_io_cost(&aud,&c);
 CHECK(c.cpu==-1 && c.ready==-1 && c.disk==-1);                       /* no worker yet: not a guess */
 aud.io->tid=(uint32_t)syscall(SYS_gettid);
 ub_aud_io_cost(&aud,&c);
 clock_t t=clock();
 while (clock()-t<CLOCKS_PER_SEC/10) {}
 usleep(150000);
 ub_aud_io_cost(&aud,&c);
 CHECK(c.cpu>=80 && c.cpu<2000 && c.ready>=0 && c.disk>=0 && c.disk<1000);
 char b[256]="7 (io 5) x) S";
 for (unsigned i=4;i<=52;i++) snprintf(b+strlen(b),8," %u",i);
 CHECK(disk_wait(b)==42 && disk_wait("7 (x) S 4 5")==-1 && disk_wait("")==-1);
 put_plan(p);
 res_done();
}
