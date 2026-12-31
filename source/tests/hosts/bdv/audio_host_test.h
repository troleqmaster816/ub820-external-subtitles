/* Real hook evidence, APTS gate, serialized pass and selection outcome. The load
 * and previously admitted binding stand in for the inactive publisher. */
static const char *host_trace;
static pthread_barrier_t launch;
static void *launch_audio(void *result) {
 pthread_barrier_wait(&launch);
 *(int *)result = ub_bdv_audio_start();
 return NULL;
}

/* Every topic a case hands to apl_bdv goes through the bus's encoding: what the wire does not carry is not there. */
static void topic_sent(struct ub_bdv_audio *a, const struct ub_ai_topic *t, uint64_t server) {
 static uint8_t wire[4096];
 struct ub_ai_topic out = *t, in;
 int n = ub_ai_body(&out,UB_AUD_TOPIC,wire,NULL,sizeof wire);
 CHECK(n && ub_ai_body(&in,UB_AUD_TOPIC,NULL,wire,(unsigned)n) == n);
 if (n) audio_event(a,&in,server);
}
#define audio_event topic_sent
static void host_lifecycle(void) {
 pthread_t starters[2];
 int rc[2];
 CHECK(!pthread_barrier_init(&launch,NULL,2));
 CHECK(!sem_init(&host_passed,0,0) && !sem_init(&host_resume,0,0) && !sem_init(&host_exited,0,0));
 for (int i=0;i<2;i++) CHECK(!pthread_create(starters+i,NULL,launch_audio,rc+i));
 for (int i=0;i<2;i++) CHECK(!pthread_join(starters[i],NULL));
 CHECK((!rc[0])+(!rc[1]) == 1);
 sem_wait(&host_passed);
 CHECK(ub_ah_running(&aud.host) && !aud.host.selection && !aud.ready && !aud.io && !aud.inject);
 CHECK(aud.host.core.view.mm == mm_open_id && aud.ctl_fd >= 0);
 ub_ah_announce(2);
 uint8_t format[3] = {0};
 CHECK(!ub_aud_getter(&aud,1,1,format) && aud.host.facts.announced == 2 && aud.last_start_index == 1);
 ub_bdv_audio_close_enter();
 ub_bdv_audio_close_leave(mm_open_id,0);
 CHECK(!aud.host.facts.announced && aud.last_start_index == UB_AUD_NONE && ub_ah_running(&aud.host));
 ctl_drain();
 ub_bdv_audio_stop();
 struct pollfd wake = {aud.ctl_fd,POLLIN,0};
 CHECK(poll(&wake,1,0) == 1 && (wake.revents & POLLIN));
 __atomic_store_n(&aud.host.projection,ub_ah_projection(1,1,2,0),__ATOMIC_RELEASE);
 sem_post(&host_resume);
 sem_wait(&host_exited);
 CHECK(aud.host.running == AH_STOPPED && aud.ctl_fd == -1 && ub_bdv_audio_start() == -1);
 CHECK(!aud.host.projection);
 CHECK(!pthread_barrier_destroy(&launch));
 CHECK(!sem_destroy(&host_passed) && !sem_destroy(&host_resume) && !sem_destroy(&host_exited));
}

static struct ub_aud_host *host_playing(void) {
 reset();
 decoder_setup();
 mm_open_id = 7;
 CHECK(!ub_hook_avl_avd_open(0));
 load(1,2);
 ub_aud_alloc_avbuf(&aud,1,1);
 picked_current(1);
 struct ub_aud_host *h = &aud.host;
 struct ub_ac_load l = {.epoch=aud.cur_epoch,.mm=mm_open_id,.discs=2,.engage_birth=42,
   .h={.boot=11,.media=1,.pid=41,.birth=33,.load=1,.disc={1},.edition={2}}};
 CHECK(ub_ac_load(&h->core,&l));
 h->core.bound[0] = (struct ub_ac_plan){.binding=1,.eligible=1,.back=2,.revision=1};
 h->binding_gen[0] = aud.bgen[0];
 h->core.attempts = 1;
 h->selection = 0;
 h->running = 1;
 h->back = 2;
 ub_ah_announce(3);
 sels = sel_tries = pue_calls = 0;
 return h;
}

static void host_sample(int64_t at, uint32_t pts, uint32_t tick, uint32_t title, int play, int trick) {
 avd.word = pts;
 avd.title = tclk_lo = title;
 avd.tick = tclk_tick = tick;
 avd.pce = pce = play ? 6 : 7;
 unsigned taps = tap.n;
 ub_ah_pass(&aud,at,trick || aud.stock->off_speed());
 /* every pass hands the diagnostic tap the clock it read, as the stock fake gave it (no record: the word stays 0) */
 CHECK(tap.n == taps + 1 && tap.clock45 == (tick ? title : 0) && tap.seq == tick && tap.valid == (tick != 0) && tap.play == play);
}

static void host_flat(unsigned first, unsigned end) {
 for (unsigned i=first; i<=end; i++) host_sample(i*50000ll,32,i+1,i*2250,1,0);
}

static void film_step(int64_t at, unsigned state, const char *line) {
 unsigned first=log_at;
 avd.pce=pce=state;
 ub_ah_pass(&aud,at,0);
 CHECK(log_at-first<=8);
 for (;first!=log_at;first++) {
  const char *s=log_ring[first&7];
  if (strncmp(s,"film state ",11)) continue;
  CHECK(line && !strcmp(s,line));
  line=NULL;
 }
 CHECK(!line);
}

static void host_idle_log(void) {
 reset(); decoder_setup();
 aud.host.running = AH_RUNNING;
 aud.host.selection = 0;
 observe_lines = none_lines = mm_open_id = 0;
 for (unsigned i=0;i<60;i++) host_sample(i*1000000ll,0,i+1,0,0,0);
 CHECK(observe_lines == 1 && none_lines == 1);
 ub_ah_announce(2);
 host_sample(60000000,0,61,0,0,0);
 CHECK(observe_lines == 1 && none_lines == 2);
 CHECK(!ub_hook_avl_avd_open(0));
 host_sample(61000000,0,62,0,0,0);
 CHECK(observe_lines == 2 && none_lines == 2);
 mm_open_id = 7;
 host_flat(1240,1280); /* 62, 63 and 64 seconds */
 CHECK(observe_lines == 3 && none_lines == 3);
 mm_open_id = 0;
 host_flat(1300,1340);
 CHECK(observe_lines == 4 && none_lines == 4);
 mm_open_id = 7;
 struct ub_aud_host *h=host_playing();
 film_step(0,6,NULL);
 CHECK(h->core.life.binding);
 film_step(50000,6,NULL);
 film_step(100000,7,"film state 6 playing -> 7 paused");
 film_step(150000,6,"film state 7 paused -> 6 playing");
 film_step(200000,11,"film state 6 playing -> 11 stopping");
 film_step(250000,5,"film state 11 stopping -> 5 stopped");
 load(1,2);
 film_step(300000,6,NULL);
 film_step(350000,21,"film state 6 playing -> 21 error");
 film_step(400000,21,NULL);
 film_step(450000,22,"film state 21 error -> 22 VFS error");
 film_step(500000,23,"film state 22 VFS error -> 23 CPS error");
 film_step(550000,24,"film state 23 CPS error -> 24 AWM error");
 film_step(600000,31,"film state 24 AWM error -> 31");
 film_step(650000,8,"film state 31 -> 8 disc still");
 ub_aud_load_none(&aud);
 film_step(700000,6,NULL);
}

static void host_restore_owner(void) {
 struct ub_aud_host *h = host_playing();
 host_flat(0,0);
 plan_a.failed = 1;
 host_flat(1,1);
 CHECK(h->core.a.action == AC_RESTORE && !h->core.bound[0].return_sent);
 CHECK(!judge(0) && !sels && !gate_enters);   /* the controller owns the return: the judge has no receipt of its own */
}

/* A run that nothing follows (reserve_end): the disc comes back when the film has heard it out, not before - and not while stock has yet to
 * say where it asks next, as after a jump. */
static void host_run_ends(void) {
 struct ub_aud_host *h = host_playing();
 host_flat(0,3);
 CHECK(h->core.view.clock_valid);
 plan_a.res.broken = 1; plan_a.res.from = plan_a.res.hole = 0;
 plan_a.res.to = (uint32_t)(h->core.view.x/plan_a.ticks)+8;   /* 0.26 s on */
 host_flat(4,8);
 CHECK(!plan_a.failed && h->core.a.action != AC_RESTORE);
 plan_a.res.at = UB_RES_NONE;
 host_flat(9,20);
 CHECK(!plan_a.failed && h->core.a.action != AC_RESTORE);
 plan_a.res.at = plan_a.res.to;
 host_flat(21,21);
 CHECK(plan_a.failed && h->core.a.action == AC_RESTORE);
}

static void *host_announce_thread(void *arg) {
 (void)arg;
 sem_wait(&avd.start);
 ub_ah_announce(2);
 sem_post(&avd.done);
 return NULL;
}

static void host_turnover(void) {
 struct ub_aud_host *h = host_playing();
 host_flat(0,129);
 pthread_t thread;
 CHECK(!sem_init(&avd.start,0,0) && !sem_init(&avd.done,0,0));
 CHECK(!pthread_create(&thread,NULL,host_announce_thread,NULL));
 avd.announce = 1;
 host_flat(130,130);
 CHECK(!pthread_join(thread,NULL));
 CHECK(!sem_destroy(&avd.start) && !sem_destroy(&avd.done));
 CHECK(!h->core.silent && h->facts.announced == 2);
}

static uint32_t viewer_rc, viewer_mark;
static uint32_t viewer_pb(uint32_t *cmd) {
 viewer_mark = aud.host.mark;
 return cmd[1] ? viewer_rc : 1;
}
static uint32_t viewer_change(uint32_t target) {
 struct ub_aud_host *h=&aud.host;
 h->projection = ub_ah_projection(aud.cur_epoch,1,2,0)|1;
 ub_original_aud_pb = viewer_pb;
 uint32_t change[3]={1,target,0};
 return ub_hook_aud_pb(change);
}
static void helper_scope(void) {
 struct ub_aud_host *h = host_playing();
 uint32_t pb=3, change[3]={1,1,0};
 volatile uint32_t *saved=ub_precision_pce_state;
 uint32_t state=6;
 ub_precision_pce_state=&state;
 ub_aud_bind_pb_audio=&pb;
 uint64_t epoch=(uint64_t)aud.cur_epoch<<32;
 h->projection=ub_ah_projection(aud.cur_epoch,1,2,0)|1;
 h->call=epoch | 3<<8 | 1;
 ub_original_aud_pb=viewer_pb;
 viewer_rc=0;
 CHECK(!ub_hook_aud_pb(change) && !viewer_mark && !h->mark && !output(h->projection));
 h->call=epoch | 1<<8 | 3;
 pb=2;
 CHECK(ub_hook_aud_pce_change(3,3)==0xb0010004 && (h->call&AUD_DEFERRED));
 h->call=epoch | 2<<8 | 3;
 ub_aud_close_enter(&aud);
 ub_aud_close_leave(&aud,7,0);
 CHECK(!h->projection && ub_hook_aud_pce_change(3,3)==0xb0010004 && !(h->call&AUD_DEFERRED));
 load(1,2);
 CHECK(ub_hook_aud_pce_change(3,3)==0xb0010004 && !output(h->projection));
 h->call=0;
 ub_aud_bind_pb_audio=NULL;
 ub_precision_pce_state=saved;
}
static void viewer_exit(void) {
 struct ub_aud_host *h = host_playing();
 viewer_rc=0xb0010004;
 CHECK(viewer_change(1)==viewer_rc && viewer_mark==aud.cur_epoch && !h->mark && output(h->projection)==3);
 viewer_rc=0;
 CHECK(!viewer_change(2) && h->mark==aud.cur_epoch && !output(h->projection));
 host_flat(0,0);  /* the controller sees our START after the viewer has already pressed AUDIO */
 CHECK(h->core.life.serving && !h->external && h->mark==aud.cur_epoch);
 h->ack=2;   /* the next pick is still at HEAD */
 start(1); ub_ah_announce(2);
 host_flat(1,1);
 CHECK(!h->mark && !h->ack && h->last_rev==2 && ub_ah_status(h).reason==UB_AI_DEPARTED);
 ub_aud_load_none(&aud);
 CHECK(!h->projection && !h->mark);
}

static void host_stall(void) {
 struct ub_aud_host *h = host_playing();
 host_flat(0,129);
 CHECK(h->core.life.binding == 1 && !h->core.silent);
 host_flat(130,130);
 CHECK(h->core.silent == 1 && h->reason == UB_AI_STALLED && strstr(last_log,"STALLED"));
 /* Another serving START of the same binding, as after a jump, ends it. */
 uint32_t previous = h->core.life.serving;
 CHECK(start_el(0,0));
 ub_ah_pass(&aud,6500001,0);
 CHECK(h->core.life.serving > previous && !h->core.silent);
 plan_a.failed = 1;
 CHECK(!judge(0));
 h->selection = 1;
 start(1); ub_ah_announce(2); host_flat(131,131);
 CHECK(!sels && !gate_enters);
 ub_aud_load_none(&aud); host_flat(132,132);
 CHECK(!h->core.live && !h->core.silent);
}

/* AUDIO after a stall, while a restart is asked for and while Helper's own return is on the way: the disc's track is the
 * viewer's choice, and engage hears so (it remembers it). */
static void stall_audio_key(void) {
 for (int returning = 0; returning < 3; returning++) {   /* 2: the return goes to the very track the viewer chooses */
  struct ub_aud_host *h = host_playing();
  h->selection = 1; h->last_rev = 1;
  host_flat(0,0); h->core.fed = 1; aud.rd[0].serve = 1;
  h->external = 1; h->rerun_x = returning;                 /* restarted a moment ago: this stall leaves for the disc */
  host_flat(1,131);
  CHECK(h->core.silent && h->reason == UB_AI_STALLED && (h->core.a.action == AC_RESTORE) == !!returning);
  pue_rc = 0;
  uint32_t to = returning == 2 ? h->core.a.stream : 1;
  CHECK(!viewer_change(to) && h->mark == aud.cur_epoch);
  start(to-1); ub_ah_announce(to); host_flat(132,133);
  struct ub_ai_status s = ub_ah_status(h);
  CHECK(!h->core.silent && s.actual == UB_AI_DISC && s.reason == UB_AI_DEPARTED);
  pue_rc = 0x91000001u; ub_original_aud_user_event = NULL;
 }
}
/* Stock's change loop as the hook sees it: t ms after the first call, which answers rc. */
static uint32_t change_calls;
static uint32_t change_rc;
static uint32_t f_change(int n) { (void)n; change_calls++; __atomic_store_n(&aud.host.facts.refused,0,__ATOMIC_RELEASE); return change_rc; }   /* its start call */
static uint32_t (*volatile change_fn)(int);
static __attribute__((noinline)) uint32_t change_call(int n) { volatile uint32_t rc = change_fn(n); return rc; }   /* one call site: one return address */
static uint32_t change_site(int n) { (void)n; ub_aud_bind_change_ra = (void *)((uintptr_t)__builtin_return_address(0) & ~(uintptr_t)1); return 0; }
static uint32_t change_loop(void) {   /* how long the loop runs, in steps of 100 ms; 9999: without end */
 uint64_t t0 = clk;
 while (change_call(0) == 4) { clk += 100; if (clk-t0 > 60000) return 9999; }
 return (uint32_t)(clk-t0);
}
static void change_begin(void) {
 host_playing();
 ub_original_aud_change = f_change; change_rc = 4; change_calls = 0;
 change_fn = change_site; (void)change_call(0); change_fn = ub_hook_aud_change;
}
static void change_end(void) { ub_aud_bind_change_ra = NULL; ub_original_aud_change = NULL; }
static void change_limits(void) {
 change_begin();
 CHECK(change_loop() == 5000 && aud.host.facts.refused && ctl_woken());
 CHECK(change_loop() == 1000 && aud.host.facts.refused);                 /* the last one was refused: read before its start call clears that */
 change_rc = 0; CHECK(!change_call(0) && !aud.host.facts.refused); change_rc = 4;
 aud.host.quick = 1;
 CHECK(change_call(0) == 4); aud.host.quick = 0;         /* ours stalled; the pass sees the next track during the loop */
 CHECK(change_loop() == 1000 && aud.host.facts.refused);
 load(1,2); CHECK(!aud.host.facts.refused && change_loop() == 5000);        /* nothing of the last title counts */
 change_end();
}
static void change_own_time(void) {
 change_begin();
 CHECK(change_call(0) == 4); clk += 4900; CHECK(change_call(0) == 4);
 change_rc = 0; CHECK(!change_call(0)); change_rc = 4;              /* it went through */
 clk += 500; CHECK(change_loop() == 5000);                                /* another change has its full time */
 change_end();
}
static void change_others(void) {
 change_begin();
 change_rc = 4;
 for (int i=0; i<100; i++) { clk += 100; CHECK(change_call(1) == 4); }   /* the second decoder's loop */
 ub_aud_bind_change_ra = (void *)2;                                          /* another caller */
 for (int i=0; i<100; i++) { clk += 100; CHECK(change_call(0) == 4); }
 change_begin(); change_rc = 7; CHECK(change_call(0) == 7 && !aud.host.facts.refused);
 change_end();
}
/* A refused change to the disc: neither the disc nor ours plays, no Off settles on it, and the next start call ends it. */
static void change_refused(void) {
 struct ub_aud_host *h = host_playing();
 host_flat(0,0);
 uint32_t id = ub_aud_attempt_begin(&aud,UB_AUD_NONE,0,1,UB_AUD_NONE);
 ub_aud_attempt_returned(&aud,id,0);
 start(1); ub_ah_announce(2); l1_state = 4;
 __atomic_store_n(&h->facts.refused,1,__ATOMIC_RELEASE);
 host_flat(1,2);
 struct ub_ai_status s = ub_ah_status(h);
 CHECK(s.actual == UB_AI_UNKNOWN && s.reason == UB_AI_BUSY && id && aud.att.id == id && aud.att.settled != id);
 start(1); host_flat(3,4);                                                 /* a jump */
 s = ub_ah_status(h);
 CHECK(s.actual == UB_AI_DISC && s.reason != UB_AI_BUSY && aud.att.settled == id);
}
static void host_trick(void) {
 struct ub_aud_host *h = host_playing();
 host_flat(0,80);
 out.off_speed=1;
 host_sample(4050000,32,82,182250,1,0);   /* even a normal clock step during slow motion */
 CHECK(h->core.progress.in_trick && !h->core.progress.confirmed);
 out.off_speed=0;
 host_sample(4100000,32,83,184500,1,0);
 CHECK(!h->core.progress.in_trick && h->core.progress.arm == 7600000);
 host_sample(4150000,32,84,186750,1,0);
 CHECK(h->core.progress.confirmed && h->core.progress.arm == 7600000);
 out.off_speed=1;
 host_sample(4150001,32,84,186750,1,0);   /* before the next APTS sample */
 CHECK(!h->core.progress.confirmed && h->core.progress.in_trick);
 out.off_speed=0;
}

/* A chapter jump restarts ours: until its first file AU the report states nothing playing, so neither route nor
 * list, for the same revision (engage keeps both, audio_memory_test repick_keeps_track). */
static void host_jump_report(void) {
 struct ub_aud_host *h = host_playing();
 h->last_rev = 1; h->waiting.action = UB_AI_PICK; h->waiting.route = 2; h->waiting.tracks.n = 1; h->waiting.channels = 6;
 host_flat(0,0);
 h->core.fed = 1;
 struct ub_ai_topic r = report_body(h,h->core.load.h);
 CHECK(r.h.rev == 1 && r.state.actual == UB_AI_EXTERNAL && r.state.active == 1 && r.route == 2 && r.tracks.n == 1 && r.channels == 6);
 CHECK(start_el(0,0));
 host_flat(1,1);
 r = report_body(h,h->core.load.h);
 CHECK(r.h.rev == 1 && r.state.actual == UB_AI_UNKNOWN && r.state.active==1 && !r.state.pending && !r.route && !r.tracks.n);
}

/* The bound plan's call for its other form goes out with the playing revision only: not in a jump, not while a change
 * is on the way, and it ends when the plan no longer says so. */
static void again_jump(void) {
 struct ub_aud_host *h = host_playing();
 h->last_rev = 1; h->waiting.action = UB_AI_PICK; h->waiting.route = 1;
 host_flat(0,0);
 h->core.fed = 1;
 CHECK(!report_body(h,h->core.load.h).again);
 plan_a.again = 1;
 host_flat(1,1);
 struct ub_ai_topic r = report_body(h,h->core.load.h);
 CHECK(r.state.active == 1 && r.again);
 host_flat(2,2);
 struct ub_ai_topic s = report_body(h,h->core.load.h);
 CHECK(s.again && report_same(&r,&s));             /* it stays said, once */
 plan_a.again = 0;
 host_flat(3,3);
 s = report_body(h,h->core.load.h);
 CHECK(!s.again && !report_same(&r,&s));           /* and taken back */
 plan_a.again = 1;
 h->action = AC_PICK;
 CHECK(!report_body(h,h->core.load.h).again);
 h->action = 0;
 CHECK(start_el(0,0));                             /* the jump */
 host_flat(4,4);
 r = report_body(h,h->core.load.h);
 CHECK(r.state.active==1 && r.state.actual==UB_AI_UNKNOWN && !r.again);
 h->core.fed = 1;
 r = report_body(h,h->core.load.h);
 CHECK(r.state.active == 1 && r.again);
 plan_a.again = 0;
}

static void host_latest(void) {
 struct ub_aud_host *h = host_playing();
 host_flat(0,0);
 struct ub_ai_topic t = {.h=h->core.load.h,.action=UB_AI_OFF};
 t.h.rev = 2;
 CHECK(ub_ah_queue(h,&t));
 t.h.rev = 1;
 CHECK(!ub_ah_queue(h,&t));
 host_flat(1,110);
 CHECK(h->core.a.action == AC_OFF && h->core.revision == 2 && !sels && !gate_enters);
}

static struct ub_ac_effect host_departure(void) {
 struct ub_aud_host *h = host_playing();
 for (unsigned i=0; i<=90; i++) host_sample(i*50000ll,32+i*16,i+1,i*2250,1,0);
 struct ub_ai_topic t = {.h=h->core.load.h,.action=UB_AI_OFF};
 t.h.rev = 1;
 CHECK(ub_ah_queue(h,&t));
 host_sample(4550000,2000,92,204750,1,0);
 host_sample(4600000,2016,93,207000,1,0);
 CHECK(h->last_op == AC_SELECT && !sels && !gate_enters && !h->core.a.claim);
 struct ub_ac_effect e = ub_ac_poll(&h->core);
 CHECK(e.op == AC_SELECT && !ub_ah_dispatch(&aud,&e));
 return e;
}
static void banks(void) {
 reset();
 for (unsigned i=0; i<3; i++) {
  mpls_len = mk_mpls(2,2);
  CHECK(!ub_clip_mpls_parse(mpls_file,mpls_len,&mp));
  mp.pi[0].n_audio = i;
  mp.n_fill = 2-i;
  CHECK(!ub_clip_mpls_geoms(&mp,mg));
  uint64_t before = projection();
  CHECK(ub_aud_load_commit(&aud,&mp,mg,ub_aud_names_find(&aud,4),7,1) == i);
  CHECK(parts(projection()) == (i == 2 ? 0u : 2u));
  CHECK(authored(projection(),0) == i && authored(projection(),1) == 2);
  if (i) CHECK(authored(before,0) == i-1);
 }
 aud.cur_epoch = UINT32_MAX-1u;
 CHECK(ub_aud_loads_full(&aud));
 CHECK(ub_aud_load_commit(&aud,&mp,mg,ub_aud_names_find(&aud,4),7,1) == UB_AUD_NONE);
}

static uint32_t part_pl, part_index;
static uint8_t part_psr;
static struct ub_aud_stock part_ops;
static void part_counts(unsigned a, unsigned b) {
 part_pl = 1; part_index = 0; part_psr = 1;
 ub_aud_bind_pl = &part_pl;
 ub_aud_bind_item = &part_index;
 ub_aud_bind_psr1 = &part_psr;
 part_ops = *aud.stock;
 aud.stock = &part_ops;
 memcpy(aud.host.tracks[aud.cur_epoch&1],(uint8_t[]){2,a,b},3);
}

static void resolver(void) {
 struct ub_ac_effect e = host_departure();
 struct ub_aud_host *h = &aud.host;
 h->selection = 1;
 part_counts(1,0);
 CHECK(return_to(aud.cur_epoch-1,2) < 0);
 uint64_t prior = projection();
 h->projection = ub_ah_projection(aud.cur_epoch+1,1,2,0);
 CHECK(ub_ah_return_to(h,prior,aud.cur_epoch,2,&part_pl,&part_index,&part_psr) < 0);
 h->projection = prior;
 part_pl = 2;
 CHECK(!ub_ah_dispatch(&aud,&e) && !h->mute && !sels);
 part_pl = 1; part_index = 2;
 CHECK(!ub_ah_dispatch(&aud,&e) && !h->mute && !sels);
 part_index = 0;
 CHECK(return_to(aud.cur_epoch,2) == 1);
 for (unsigned i=0; i<4; i++) {
  part_psr = (uint8_t[]){0,255,2,4}[i];
  CHECK(!return_to(aud.cur_epoch,2));
  CHECK(!ub_ah_dispatch(&aud,&e) && h->mute && plan_a.muted && !sels);
  h->mute = plan_a.muted = 0;
 }
 part_index = 1;
 CHECK(!ub_ah_dispatch(&aud,&e) && h->mute && plan_a.muted && !sels);
 aud.stock = &fake;
}

static void crossed_cut(void) {
 struct ub_aud_host *h = host_playing();
 part_counts(1,0);
 uint32_t pb = 3;
 uint64_t epoch = (uint64_t)aud.cur_epoch<<32;
 ub_aud_bind_pb_audio = &pb;
 h->call = epoch | 3<<8 | 2;
 CHECK(ub_hook_aud_pce_change(3,2) == 0xb0010004 && (h->call&AUD_DEFERRED));
 part_index = 1;
 pb = 1;
 h->call = epoch | 1<<8 | 3;
 CHECK(ub_hook_aud_pce_change(3,3) == 0xb0010004 && (h->call&AUD_DEFERRED));
 h->call = 0;
 ub_aud_bind_pb_audio = NULL;
 aud.stock = &fake;
}

static void off_at_cut(void) {
 struct ub_ac_effect e = host_departure();
 struct ub_aud_host *h = &aud.host;
 struct ub_ac *c = &h->core;
 h->selection = 1;
 part_counts(2,1);
 part_ops.select = st_select;
 ub_original_aud_user_event = deferred_pue;
 select_at = 4600001;
 CHECK(e.stream == 2 && !ub_ah_dispatch(&aud,&e) && pue_calls == 1 && aud.att.refused);
 uint32_t old = h->native_attempt;
 part_index = 1;
 CHECK(!ub_ah_dispatch(&aud,&e) && !h->dispatch_attempt && c->a.stream == 1 && c->serial != e.serial);
 CHECK(!ub_ah_dispatch(&aud,&e) && pue_calls == 1);
 e = ub_ac_poll(c);
 ub_original_aud_user_event = f_pue;
 pue_rc = 0;
 CHECK(e.stream == 1 && ub_ah_dispatch(&aud,&e) && pue_calls == 2 && pue_data[0] == 1);
 CHECK(h->native_attempt != old && h->grant.destination == 1 && aud.att.idx == 0 && c->a.claim);
 CHECK(!ub_ah_dispatch(&aud,&e) && pue_calls == 2 && !ub_ac_poll(c).op);
 aud.stock = &fake;
 ub_original_aud_user_event = NULL;
 pue_rc = 0x91000001u;
}

static void long_tail(void) {
 struct ub_ac_effect e = host_departure();
 struct ub_aud_host *h = &aud.host;
 h->selection = 1;
 part_counts(0,2);
 CHECK(!ub_ah_dispatch(&aud,&e) && h->mute);
 for (unsigned i=1; i<=410; i++)
  host_sample(4600000+i*50000,2016+i*16,93+i,207000+i*2250,1,0);
 CHECK(h->mute && h->core.a.action == AC_OFF && !h->reason && !sels);
 ub_aud_load_none(&aud);
 host_sample(25200000,9000,505,1134000,1,0);
 CHECK(!h->core.a.id && !h->core.live && !h->reason && !h->mute && !sels);
 aud.stock = &fake;
}

static void silent_tail_end(void) {
 struct ub_ac_effect e = host_departure();
 struct ub_aud_host *h = &aud.host;
 h->selection = 1;
 part_counts(0,2);
 h->core.fed = 1;
 h->core.a.action = AC_END;
 CHECK(!ub_ah_dispatch(&aud,&e) && !sels && h->reason == UB_AI_ENDED);
 struct ub_ai_status s = ub_ah_status(h);
 CHECK(s.pending == UB_AI_OFF && s.actual == UB_AI_UNKNOWN && s.reason == UB_AI_ENDED);
 aud.stock = &fake;
}

static void host_fence(void) {
 struct ub_ac_effect e = host_departure();
 struct ub_aud_host *h = &aud.host;
 h->selection = 1;
 h->grant = e.grant;
 h->permit = e.serial;
 CHECK(!ub_ah_claim(&aud,e.stream,7,4850001));
 start(2); /* same index, same start_seq, nevertheless a new getter */
 CHECK(!ub_ah_claim(&aud,e.stream,7,4600001));
 h->permit = e.serial;
 CHECK(!ub_hook_avl_avd_close(1));
 CHECK(!ub_ah_claim(&aud,e.stream,7,4600001));
}

static void getter_at_fence(void) { start(2); }
static void pause_at_fence(void) { pce = 7; }
static void speed_at_fence(void) { out.off_speed=1; }
static void host_dispatch(void) {
 for (unsigned race=0;race<5;race++) {
  struct ub_ac_effect e = host_departure();
  struct ub_aud_host *h = &aud.host;
  struct ub_aud_stock stock_test = fake;
  stock_test.select = st_select;
  aud.stock = &stock_test;
  ub_original_aud_user_event = f_pue;
  pue_rc = 0;
  select_at = race == 2 ? 4850001 : 4600001;
  if (race == 1) gate_script = getter_at_fence;
  if (race == 3) gate_script = pause_at_fence;
  if (race == 4) gate_script = speed_at_fence;
  CHECK(!ub_ah_dispatch(&aud,&e) && !gate_enters && !pue_calls);
  h->selection = 1;
  CHECK(ub_ah_dispatch(&aud,&e) == !race);
  CHECK(gate_enters == 1 && gate_leaves == gate_enters && !gate_held && pue_calls == !race);
  CHECK(!h->permit && !ub_ah_dispatch(&aud,&e) && pue_calls == !race);
  if (race==4) {
   CHECK(!aud.att.refused && h->core.a.action==AC_OFF && !h->core.progress.confirmed);
   out.off_speed=0;
   for (int i=1;i<=2;i++) {
    select_at=4600000+i*50000;
    host_sample(select_at,2016+i*16,93+i,207000+i*2250,1,0);
   }
   CHECK(pue_calls==1 && h->core.a.claim);
  }
  aud.stock = &fake;
  pue_rc = 0x91000001u;
  ub_original_aud_user_event = NULL;
 }
}

static void busy_off_gate(void) {
 struct ub_ac_effect e = host_departure();
 struct ub_aud_host *h = &aud.host;
 struct ub_aud_stock stock_test = fake;
 stock_test.select = st_select;
 aud.stock = &stock_test;
 ub_original_aud_user_event = f_pue;
 pue_rc = 0;
 h->selection = 1;
 gate_refuse = 1;
 CHECK(!ub_ah_dispatch(&aud,&e) && !pue_calls);
 uint32_t attempt = h->native_attempt;
 for (unsigned i=1; i<=60; i++) {
  clk += 50;
  select_at = 4600000+i*50000;
  host_sample(select_at,2016+i*16,93+i,207000+i*2250,1,0);
 }
 CHECK(!pue_calls && h->native_attempt==attempt && h->core.a.action==AC_OFF && !h->core.a.claim);
 gate_refuse = 0;
 select_at += 50000;
 host_sample(select_at,3000,154,344250,1,0);
 CHECK(pue_calls==1 && h->core.a.claim && h->native_attempt==attempt);
 aud.stock = &fake;
 ub_original_aud_user_event = NULL;
 pue_rc = 0x91000001u;
}

static void host_inner_guards(void) {
 struct ub_aud_host *h = host_playing();
 h->native_attempt = ub_aud_attempt_begin(&aud,UB_AUD_NONE,0,1,0);
 h->permit = 1;
 CHECK(h->native_attempt && ub_aud_select(&aud,h->native_attempt) == UB_AUD_SEL_ENDED && !sel_tries);
 struct ub_aud_fence f = {.epoch=aud.cur_epoch,.mm_id=mm_open_id};
 uint32_t rc;
 ub_original_aud_user_event = f_pue;
 CHECK(st_select(2,&f,&rc) == -1 && !gate_enters && !pue_calls);
 ub_original_aud_user_event = NULL;
}

/* The worker has put the units [from, to) of p's reserve in memory, and is through with it or not. */
static void stocked(struct ub_aud_plan *p,uint32_t from,uint32_t to,int owes) {
 static uint8_t ring[UB_RES_BYTES];
 p->res.mem=ring; p->res.from=p->res.hole=from; p->res.to=to; p->res.owes=(uint8_t)owes;
}
static void host_bind(void) {
 struct ub_aud_host *h = host_playing();
 struct ub_ac *c = &h->core;
 host_flat(0,0);
 host_sample(50000,32,2,0,1,0);
 c->a = (struct ub_ac_attempt){.id=2,.stage=AC_POSITION,.action=AC_PICK,.ticket=7,.from=c->life};
 h->waiting.size = plan_b.size;
 plan_b.media_gen = c->load.h.media;
 stocked(&plan_b,0,360000/AU_DUR,1);
 c->view.idle = 1;
 struct ub_ac_effect e = ub_ac_poll(c);
 CHECK(e.op == AC_BIND && e.stream == 4 && !ub_ah_bind(&aud,&e,&plan_b,7));
 h->selection = 1;
 CHECK(!ub_ah_bind(&aud,&e,&plan_b,6) && !aud.bind[1].plan);
 CHECK(ub_ah_bind(&aud,&e,&plan_b,7) && aud.bind[1].plan == &plan_b && h->binding_gen[1] == aud.bgen[1]);
 CHECK(aud.pending_target == 1 && h->native_attempt == aud.att.id && c->bound[1].eligible);
}
static struct ub_aud_host *positioning(void) {
 struct ub_aud_host *h=host_playing();
 host_flat(0,0);
 struct ub_ac *c=&h->core;
 c->a=(struct ub_ac_attempt){.id=2,.stage=AC_POSITION,.action=AC_PICK,.ticket=7,.from=c->life};
 h->selection=1;
 plan_b.ref=1;
 plan_b.media_gen=c->load.h.media;
 h->waiting.size=plan_b.size;
 h->candidate=&plan_b; /* the ticket has already cleared */
 return h;
}

/* A pick is bound when 4 s from the film on lie in memory, or all there is room for. */
static void moving_bind(void) {
 reset();
 tclk_tick=47; aud.host.film_known=1;
 load(1,2);
 CHECK(!aud.host.film_known && aud.host.old_clock==47);
 struct ub_aud_host *h=positioning();
 stocked(&plan_b,0,360000/AU_DUR,1);
 /* The previous episode ended beyond this file. A pass sampled 47 before the getter marked 48. */
 plan_b.end=400*90000;
 tclk_tick=48; start(2);
 uint32_t moved=h->moved;
 host_sample(25000,32,0,0,1,0);
 CHECK(h->candidate && !aud.bind[1].plan);
 host_sample(50000,32,47,500*45000,0,0);
 CHECK(h->candidate && !h->film_known && h->film==1);
 host_sample(75000,32,48,20*45000,1,0);
 CHECK(h->candidate && !h->film_known && h->moved==moved);
 /* Losing the whole run is conclusive even before a fresh position arrives. */
 plan_b.res.broken=1; plan_b.res.from=plan_b.res.to=UB_RES_NONE;
 CHECK(ub_aud_position(&plan_b,h)==-1);
 plan_b.res.broken=0; stocked(&plan_b,0,360000/AU_DUR,1);
 host_sample(100000,32,49,45000,1,0);
 CHECK(h->film_known && h->moved==moved+1); moved++;
 /* No intervening poll between the mark and the next record, at the same place. */
 start(2);
 host_sample(110000,32,50,45000,1,0);
 CHECK(h->moved==moved+1); moved++;
 host_sample(120000,32,50,301*45000,1,0);
 CHECK(h->moved==moved+1); moved++;
 host_sample(130000,32,51,45000,1,0);
 CHECK(h->moved==moved+1); moved++;
 /* Two seconds of normal play between records, with a poll just before the second one. */
 host_sample(2080000,32,51,45000,1,0);
 host_sample(2130000,32,52,3*45000,1,0);
 CHECK(h->moved==moved);
 CHECK(h->candidate && !aud.bind[1].plan && h->core.a.stage==AC_POSITION);
 plan_b.res.owes=0;
 host_sample(2180000,32,53,3*45000,1,0);
 CHECK(!h->candidate && aud.bind[1].plan==&plan_b);
}

static void late_failure(void) {
 for (int fail=0;fail<3;fail++) {   /* the end, a failure, and nothing more can be had from there */
  struct ub_aud_host *h=positioning();
  host_flat(1,1);
  CHECK(h->candidate && !h->ticket && !aud.bind[1].plan);
  if (fail==1) plan_b.failed=1;
  else if (fail) plan_b.res.broken=1;
  else plan_b.end=9000;
  host_flat(2,2);
  CHECK(!h->candidate && !aud.bind[1].plan && h->reason==(fail ? UB_AI_LOST : UB_AI_ENDED));
  CHECK(!plan_a.failed && aud.bind[0].plan==&plan_a);
 }
}

static void end_refresh(void) {
 struct ub_aud_host *h=positioning();
 stocked(&plan_b,0,2*360000/AU_DUR,1);
 host_flat(1,1);
 CHECK(!h->candidate && aud.bind[1].plan==&plan_b && !h->core.bound[1].end);
 h->selection=0;
 plan_b.end=4*90000;
 host_flat(2,2);
 CHECK(h->core.bound[1].end==plan_b.end && !h->core.bound[0].end);
 h->binding_gen[1]++;
 h->core.bound[1].end=1;
 host_flat(3,3);
 CHECK(h->core.bound[1].end==1);
}

/* Loader 1's feed limit follows the film. Three PlayItems: 2 s from in 100000, 2 s from 500000 joined to it, and after a
 * hole 2 s from 900000 with tag 2. The entry's limit is what stock's writer start or the decoder's last report left. */
static struct { uint32_t entry[8]; int sets, fail, restart; } feed;
static void feed_lock(void *p) { aud_not_held(); CHECK(p == feed.entry); if (feed.restart) aud.host.facts.getter++; }
static void feed_unlock(void *p) { aud_not_held(); CHECK(p == feed.entry); }
static int feed_set(uint32_t loader, uint32_t pts) { (void)pts; CHECK(loader == 1); feed.sets++; return feed.fail; }
static void feed_unbind(void) { ub_aud_bind_pts_entry1 = NULL; ub_aud_bind_set_pts_mode = NULL; ub_aud_bind_lock = ub_aud_bind_unlock = NULL; }
static struct ub_aud_host *feed_playing(uint8_t tag, uint32_t limit) {
 static struct ub_aud_seg seg[3];
 struct ub_aud_host *h = host_playing();
 seg[0] = (struct ub_aud_seg){.in=100000,.out=190000,.f=0};
 seg[1] = (struct ub_aud_seg){.in=500000,.out=590000,.f=90000};
 seg[2] = (struct ub_aud_seg){.in=900000,.out=990000,.f=200000};
 aud.load[aud.cur].seg = seg; aud.load[aud.cur].n_pi = 3;
 memset(&feed,0,sizeof feed); feed.entry[6] = 0xaaaaaa00u | tag; feed.entry[7] = limit;
 ub_aud_bind_pts_entry1 = (uint8_t *)feed.entry; ub_aud_bind_set_pts_mode = feed_set;
 ub_aud_bind_lock = feed_lock; ub_aud_bind_unlock = feed_unlock;
 h->facts.copied = 1;                                      /* this start has a block in stock's buffer */
 return h;
}
static int feed_at(uint8_t tag, uint32_t limit) { return feed.entry[6] == (0xaaaaaa00u | tag) && feed.entry[7] == limit; }
/* No report after the start's own limit: it goes with the film from the first normal second on. A late report, ahead of the
 * film as reports are, stays. */
static void feed_follows(void) {
 struct ub_aud_host *h = feed_playing(0,100000);
 host_flat(0,0); CHECK(!feed.sets);
 host_flat(1,20);
 CHECK(feed_at(0,145000) && feed.sets == (int)h->raises && h->raises > 10);
 feed.entry[7] = 160000; int sets = feed.sets;
 host_flat(21,26); CHECK(feed_at(0,160000) && feed.sets == sets);          /* never lowered */
 host_flat(27,28); CHECK(feed_at(0,163000));
 feed_unbind();
}
/* The film's own PlayItem, not the one Loader 1 reads already (facts.part): across a seamless cut, and none in a hole. */
static void feed_items(void) {
 struct ub_aud_host *h = feed_playing(0,100000);
 h->facts.part = 1;
 host_flat(0,39); CHECK(feed_at(0,187750));
 host_flat(40,42); CHECK(feed_at(0,187750));                               /* the limit is still the first item's */
 feed.entry[6] = 0xaaaaaa01u; feed.entry[7] = 500000; h->facts.part = 2;   /* at the cut the entry gets the next item's tag and start */
 host_flat(43,60); CHECK(feed_at(1,545000));
 feed.entry[6] = 0xaaaaaa02u; feed.entry[7] = 900000;
 host_flat(61,88); CHECK(feed_at(2,900000));                               /* 180000 to 200000: nobody's */
 host_flat(89,90); CHECK(feed_at(2,902500));
 feed_unbind();
}
/* Paused, off normal speed, right after a jump, when the writer starts anew between the clock and the raise, with a clock from before the start,
 * and before the start's first block is in stock's buffer (the limit is still the track's before): nothing. */
static void feed_quiet(void) {
 for (int v = 0; v < 7; v++) {
  struct ub_aud_host *h = feed_playing(0,100000);
  if (v < 3) host_flat(0,4);
  uint32_t was = feed.entry[7]; int sets = feed.sets;
  if (v == 0) for (int i=5; i<9; i++) host_sample(i*50000,32,6,11250,0,0);
  if (v == 1) { out.off_speed = 1; for (int i=5; i<9; i++) host_sample(i*50000,32,i+1,11250+(i-4)*2250,1,0); out.off_speed = 0; }
  if (v == 2) {
   tclk_tick=6; ub_aud_cancel(&aud,1);
   host_sample(250000,32,6,60000,1,0);
   host_sample(300000,32,6,60000,1,0);
  }
  if (v == 3) { feed.restart = 1; host_flat(0,8); CHECK(!h->raises); }
  if (v == 4) for (int i=0; i<9; i++) host_sample(i*50000,32,1,i*2250,1,0);
  if (v == 5) { h->facts.copied = 0; host_flat(0,8); }
  /* The getter marked a newer record after the pass sampled the clock, before it observed START. */
  if (v == 6) { h->old_clock=40; host_flat(0,0); CHECK(h->serving && h->old_clock==40); }
  CHECK(feed_at(0,was) && feed.sets == sets);
  feed_unbind();
 }
}
/* The hardware refuses: the entry says what is still in force. */
static void feed_refused(void) {
 struct ub_aud_host *h = feed_playing(0,100000);
 feed.fail = 4;
 host_flat(0,8); CHECK(feed_at(0,100000) && feed.sets && !h->raises);
 feed_unbind();
}
/* A recorded stall: stock's change at film 249.60 put the limit there, the decoder locked at
 * 251.0 and had data up to 2.0 s past the limit and our lead of 0.3 s, so to 251.90. (The model feeds again at once; stock only
 * when the limit is within 1.0 s of the data, 0x134058. With the raise it always is in time: 0.8 s of sound are left at the least.) No report ever came. When it ran dry the
 * film's clock stepped half a second in 0.32 s. */
static void stall_replay(void) {
 for (int follows = 1; follows >= 0; follows--) {
  struct ub_aud_host *h = feed_playing(0,249600*45);
  aud.load[aud.cur].seg[0] = (struct ub_aud_seg){.in=0,.out=7200*45000,.f=0}; aud.load[aud.cur].n_pi = 1;
  if (!follows) ub_aud_bind_set_pts_mode = NULL;           /* without the raise */
  /* film times in ms; the clock's records come every 22522 ticks, one of them stood at 248.540 when the file was picked */
  uint32_t film = 249600, heard_to = 0, record = 1, shown = 248540*45+2*22522, dry = 0;
  int64_t t = 0, silent_at = 0;
  for (; t <= 39000 && !silent_at; t += 50, film += 50) {
   if (film >= 251000 && film <= feed.entry[7]/45+2300) heard_to = film;
   else if (film > 251000 && !dry) dry = film;
   uint32_t hiccup = dry && film >= dry+320 ? 180 : 0;     /* the step that came early stays early */
   if ((film+hiccup)*45 >= shown+22522) { shown += 22522; record++; }
   host_sample(t*1000,heard_to*45u,record,shown,1,0);
   if (h->core.silent) silent_at = t;
  }
  if (follows) CHECK(!silent_at && !dry && h->raises && heard_to+100 > film);
  else CHECK(dry > 251850 && dry <= 251950 && silent_at && silent_at <= 6900 && h->rerun_x);   /* within 6.9 s, and the file is asked for again */
  feed_unbind();
 }
}
/* A recorded start: stock's change left the limit at 299.45, the decoder locked at 300.9, and the film's clock came early by a quarter
 * of a second on its way, which looks like trick play. The limit must not wait for that: without it the data end at 301.75. */
static void feed_start3(void) {
 struct ub_aud_host *h = feed_playing(0,299450*45);
 aud.load[aud.cur].seg[0] = (struct ub_aud_seg){.in=0,.out=7200*45000,.f=0}; aud.load[aud.cur].n_pi = 1;
 uint32_t record = 1, shown = 299000*45, heard_to = 0, first = 0, dry = 0;
 for (uint32_t t = 0; t <= 4000; t += 50) {
  uint32_t film = 299284+t;
  if (film >= 300900 && film <= feed.entry[7]/45+2300) heard_to = film; else if (film > 300900) dry = film;
  if ((film+(t >= 900 ? 250 : 0))*45 >= shown+22522) { shown = (film+(t >= 900 ? 250 : 0))*45; record++; }
  host_sample(t*1000,heard_to*45u,record,shown,1,0);
  if (!first && h->raises) first = t;
 }
 CHECK(!dry && first && first <= 1200);
 feed_unbind();
}
/* The start's and the gaps' lines. One pass each 50 ms; the film's clock has a record in each. IN is 100000, the limit 1 s. */
static struct { int64_t at; uint32_t pts, tick, title; } fd;
static struct ub_aud_feed *fd_begin(void) {
 feed_playing(0,145000);
 aud.load[aud.cur].seg[0] = (struct ub_aud_seg){.in=100000,.out=100000+7200*45000,.f=0}; aud.load[aud.cur].n_pi = 1;
 ub_aud_bind_set_pts_mode = NULL;
 memset(&fd,0,sizeof fd); fd.pts = 100000; feed_lines = 0;
 return &aud.host.feed;
}
static void fd_run(int n, int empty, int play, int fast) {
 while (n-- > 0) {
  clk += 50; fd.at += 50000; fd.tick++;
  if (play) fd.title += fast ? 22500 : 2250;
  if (play && !empty) fd.pts += 2256;
  avd.status = empty ? 0x100 : 0xfeff;
  out.off_speed = fast;
  host_sample(fd.at,fd.pts,fd.tick,fd.title,play,0);
 }
 out.off_speed = 0;
}
static void feed_one_gap(void) {
 struct ub_aud_feed *f = fd_begin();
 f->first = 812; aud.host.read_ms = 900;                                   /* a read of the preparation: not of the playing */
 fd_run(20,1,1,0); fd_run(179,0,1,0); CHECK(!feed_lines);                   /* silent at first: no gap */
 fd_run(1,0,1,0); CHECK(feed_lines == 1 && strstr(feed_line,"audio start binding=1 ms=812 ") && strstr(feed_line," limit=1000 film=10000 ") && strstr(feed_line," read=0 "));
 fd_run(100,0,1,0); fd_run(1,1,1,0); fd_run(1,0,1,0); CHECK(feed_lines == 1);   /* one empty sample is no gap */
 f->unit = 2000;
 uint32_t pts = fd.pts; aud.host.read_ms = 37;
 fd_run(20,1,1,0); CHECK(feed_lines == 1);
 feed.entry[7] = 190000; f->unit = 3000;
 aud.load[aud.cur].seg[0].in = 55000; fd_run(1,0,1,0); aud.load[aud.cur].seg[0].in = 100000;   /* as when the film enters another item in the gap */
 char want[200]; snprintf(want,sizeof want,"audio gap binding=1 ms=1000 pts=%u limit=1000 film=15150 fed=2406 least=0 read=37 cpu=-1 ready=-1 disk=-1 of=6150 rings=0 decoders=0",((pts & ~15u)-100000)/45);
 CHECK(feed_lines == 2 && !strcmp(feed_line,want));
 fd_run(100,0,1,0); CHECK(feed_lines == 2);
 fd_run(2,1,1,0); fd_run(1,0,1,0); CHECK(feed_lines == 3 && strstr(feed_line," read=0 "));   /* the read of the gap before is told once */
 /* a gap before 10 s of film: the start's line comes first */
 fd_begin(); fd_run(40,0,1,0); fd_run(4,1,1,0); CHECK(feed_lines == 1 && !strncmp(feed_line,"audio start ",12));
 fd_run(1,0,1,0); CHECK(feed_lines == 2 && strstr(feed_line,"audio gap binding=1 ms=200 "));
 feed_unbind();
}
/* An empty decoder that is no gap: paused, in fast play, after a jump's stop, also when a last bit still sounds after it. A gap the viewer
 * ends (3) and one whose times lie in two PlayItems (4) have no line. */
static void feed_no_gap(void) {
 for (int v = 0; v < 5; v++) {
  struct ub_aud_feed *f = fd_begin(); fd_run(204,0,1,0); CHECK(feed_lines == 1);
  if (v == 2) { aud.host.facts.discontinuity++; fd_run(2,0,1,0); }
  if (v == 4) f->item = 1;
  fd_run(10,1,v != 0,v == 1);
  if (v == 3) fd_run(1,1,0,0);
  fd_run(5,0,1,0);
  CHECK(feed_lines == 1);
  feed_unbind();
 }
}
/* A start left before it settled has no line, and the next one begins with counters of its own. */
static void feed_left(void) {
 struct ub_aud_feed *f = fd_begin();
 fd_run(40,0,1,0); f->first = 812;
 /* the worker (this thread stands in for it) was at work before the start: counting begins behind that */
 CHECK(!ub_aud_io_init(&aud,"/","/"));
 aud.io->tid = (uint32_t)syscall(SYS_gettid);
 for (clock_t t = clock(); clock()-t < CLOCKS_PER_SEC/10;) {}
 start(2); CHECK(start_el(0,0)); ub_ah_announce(3);
 CHECK(!f->first && !aud.io->cost[0]);
 fd_run(1,0,1,0); CHECK(aud.io->cost[0] >= 80);
 fd_run(179,0,1,0); CHECK(!feed_lines);
 fd_run(25,0,1,0); CHECK(feed_lines == 1 && strstr(feed_line,"audio start binding=1 ms=0 "));
 feed_unbind();
}
/* From the real reader: when the first request was answered, and how far the data are, in units from the clip's first. */
static void feed_reader(void) {
 struct ub_aud_feed *f = fd_begin();
 uint64_t ret;
 clk += 700; script = serve; cp.busy = 0;
 CHECK(!read_at(UB_AUD_HANDLE_BASE,0,UB_CLIP_UNIT_BYTES*32u,&ret) && f->unit == 32 && f->first >= 700 && f->first < 800);
 script = serve;
 CHECK(!read_at(UB_AUD_HANDLE_BASE,32u*32u,UB_CLIP_UNIT_BYTES*32u,&ret) && f->unit == 64 && f->first < 800);
 feed_unbind();
}
/* The least that lay ahead of the film, and the most reserves and decoders, since the line before. The last line comes when the track is
 * left: for another start, or for the disc. What the track's own end leaves is no lack. */
static void feed_least(void) {
 fd_begin();
 struct ub_aud_reserve *v = &plan_a.res;
 v->from = v->hole = v->at = 0; v->to = 20*90000/AU_DUR;
 aud.host.use = 1u << 8 | 1u;
 fd_run(200,0,1,0);
 CHECK(feed_lines == 1 && strstr(feed_line,"audio start ") && strstr(feed_line," least=10") && strstr(feed_line," rings=1 decoders=1"));
 aud.host.use = 2u << 8 | 2u; fd_run(1,0,1,0); aud.host.use = 1u << 8;
 fd_run(100,0,1,0); v->to = v->count = 16*90000/AU_DUR; fd_run(20,0,1,0); v->count = 62500;
 start(2); CHECK(start_el(0,0)); ub_ah_announce(3);
 fd_run(1,0,1,0);
 CHECK(feed_lines == 2 && !strncmp(feed_line,"audio end binding=1 least=49",28) && strstr(feed_line," rings=2 decoders=2"));
 v->to = 40*90000/AU_DUR;
 fd_run(210,0,1,0); CHECK(feed_lines == 3 && strstr(feed_line,"audio start "));
 start(1); ub_ah_announce(2);
 fd_run(3,0,1,0);
 CHECK(feed_lines == 4 && !strncmp(feed_line,"audio end ",10));
 fd_run(210,0,1,0); CHECK(feed_lines == 4);
 feed_unbind();
}
static void host_backstop(void) {
 struct ub_aud_host *h = host_playing();
 host_flat(0,70);
 h->core.progress.flat_us = 7950000; /* isolate the wall branch as in the pure replay */
 host_flat(71,71);
 CHECK(h->core.silent && strstr(last_log,"STALLED") && !strstr(last_log,"flat=135000"));
}

static void host_copy(void) {
 /* The same schedule trips the standalone copy timeout in aud_copy_busy_bound.
  * With the controller, only a published decoder stall stops retries. */
 uint64_t took;
 busy_reset();
 aud.host.running = AH_RUNNING;
 sched_every(1000,1000,5,45000);
 /* No file AU in this unit. The units are there at once: 20, 40, 80 and
  * 49 times 100 ms. */
 CHECK(!busy_read(52,&took) && took == 5040 && cp.n == 53 && sch_i == 5 && !plan_a.failed);
 struct ub_aud_host *h = host_playing();
 host_flat(0,0);
 uint64_t ret;
 script = serve_always;
 CHECK(!read_at(UB_AUD_HANDLE_BASE,400u*32u,32u*UB_CLIP_UNIT_BYTES,&ret));
 CHECK(h->facts.copied && h->facts.fed);
 host_flat(1,1);
 CHECK(h->core.progress.copies == 1 && h->core.fed);
 host_flat(2,130);
 int before = cp.n;
 CHECK(h->core.silent && !read_at(UB_AUD_HANDLE_BASE,432u*32u,32u*UB_CLIP_UNIT_BYTES,&ret) && ret && cp.n > before);   /* stalled: still fed */
 script = NULL;
}

static void stale_audio_report(void) {
 reset();
 struct ub_aud_host *h = &aud.host;
 h->reporting = 23;
 struct ub_bus_client_event answer = {.kind=UB_BUS_CEV_MUTATION,
  .u.mut={.ticket=23,.state=UB_BUS_M_REFUSED,.result=UB_BUS_E_CHANGED}};
 audio_receive(&aud,&answer,4,5,6);
 CHECK(!h->reporting && !h->dirty);
 h->reporting = 23;
 answer.u.mut.state = UB_BUS_M_LOST;
 audio_receive(&aud,&answer,4,5,6);
 CHECK(!h->reporting && h->dirty);
}

static void host_scope(void) {
 reset(); load(1,2);
 struct ub_ai_topic t = {.h={.boot=3,.media=1,.rev=1,.pid=4,.birth=5,.load=1,.disc={1},.edition={2}},
                         .action=UB_AI_OFF};
 memcpy(aud.disc_id,"01000000000000000000000000000000",33);
 audio_event(&aud,&t,6);
 CHECK(!aud.host.core.live && !aud.host.action);
 aud.edition[0] = 2;
 struct ub_bus_client_event link = {.kind=UB_BUS_CEV_LINK,.u.link={.state=UB_BUS_LINK_READY,.server={.birth=6}}};
 uint64_t server = audio_receive(&aud,&link,4,5,0);
 uint8_t bytes[4096];
 int n = ub_ai_body(&t,UB_AUD_TOPIC,bytes,NULL,sizeof bytes);
 CHECK(n==89);   /* the topic body with the decoder's fields (track list, route, settings) */
 struct ub_bus_client_event ev = {.kind=UB_BUS_CEV_EVENT,.u.event={.topic=UB_AUD_TOPIC,
    .body=bytes,.body_len=n}};
 audio_receive(&aud,&ev,3,5,server);
 CHECK(!aud.host.core.live && !aud.host.action);
 audio_receive(&aud,&ev,4,8,server);
 CHECK(!aud.host.core.live && !aud.host.action);
 audio_receive(&aud,&ev,4,5,server);
 CHECK(aud.host.core.live && aud.host.action == AC_OFF && aud.host.core.load.mm == mm_open_id);
 link.u.link.state = UB_BUS_LINK_DOWN;
 server = audio_receive(&aud,&link,4,5,server);
 CHECK(aud.host.core.link == AC_DETACHED && aud.host.action == AC_OFF);
 link.u.link.state = UB_BUS_LINK_READY;
 link.u.link.resumed = 1;
 server = audio_receive(&aud,&link,4,5,server);
 CHECK(aud.host.core.link == AC_CONNECTED && aud.host.action == AC_OFF);
 link.u.link.resumed = 0;
 link.u.link.server.birth = 7;
 server = audio_receive(&aud,&link,4,5,server);
 CHECK(aud.host.core.link == AC_GONE && !aud.host.action);
 load(1,2); aud.edition[0] = 2;
 t.h.load++; t.h.boot++;
 audio_event(&aud,&t,server);
 CHECK(server == 7 && aud.host.core.link == AC_CONNECTED && aud.host.core.load.engage_birth == 7);
}

/* Drive the integrated host with real file admission, the fake MMEX
 * boundary and the getter/START sequence used by the reader tests. */
/* The new file's index has started: two steps of the worker towards the film's place. */
static int indexing(void) {
 int on = ub_aud_io_pass(&aud) && ub_aud_io_pass(&aud);
 for (unsigned i=0; i<UB_AUD_PLANS; i++) if (on && aud.io->raw[i].published && aud.io->plan[i].res.waits > 1) return 1;
 return 0;
}
/* BDV has been told of a newer pick but not to begin it: it reports what plays. */
static int playing(struct ub_aud_host *h, uint32_t rev) {
 struct ub_ai_status s = ub_ah_status(h);
 return !s.pending && s.actual == UB_AI_EXTERNAL && s.active == rev && s.reason == UB_AI_OK;
}
/* The published state of a change in progress: Applying with the old revision, reason OK. */
static int applying(struct ub_aud_host *h, uint32_t old) {
 struct ub_ai_status s = ub_ah_status(h);
 return s.pending == UB_AI_PICK && s.actual == UB_AI_EXTERNAL && s.active == old && s.reason == UB_AI_OK;
}
/* A change while revision 1 plays: engage publishes revision 2 pending without an action and BDV reports it; then the PICK
 * arrives, and one select, which mutes the serving reserve in place, switches reserve to reserve.
 *   11 successful switch   12 media gone: LOST before disc   13 title change retires the mute
 *   14 Off during the change   15 the viewer's AUDIO leaves   16 a newer pick supersedes
 *   17 stock never starts the new file   18 selection disabled: nothing muted, nothing reported
 * The old child acknowledges the change by exiting. Reports cover only the adopted revision.
 *   23 the successor closes the old lane (decoded files)   24 an Off in flight   25 a successor before START
 *   26 the new binding fails before its first file AU   27 the stick goes before the queued pick's offer */
enum { RAW_TWO = 900 };   /* scan_real_child's raw AC-3 files: 900 frames, 28.8 s, each from another encoder */
static uint32_t mute_at_ = 400000, mute_tick = 8, mute_title = 18000, mute_pts = 128;
static void mute_play(struct ub_aud_host *h, int play) {
 mute_at_ += 50000; mute_tick++; mute_pts += 16;
 if (play) mute_title += 2250;
 select_at = mute_at_;
 host_sample(mute_at_,mute_pts,mute_tick,mute_title,play,0);
 (void)h;
}
/* A pick waits for its file's index and ours is lost meanwhile. The disc plays while it is scanned, the pick starts
 * by itself; 42 a newer pick while the select to the disc is in flight; 48 a jump while the disc plays; 50 a child whose raw index is
 * on the way; 51 the viewer's AUDIO as the select to the disc settles, 52 while Loader 1 still reads ours; 54 stock
 * goes to the asked disc track by itself before the select is sent, 55 to the other disc track */
static void scan_wait(struct ub_aud_host *h, int n) {   /* play goes on, the title time stays (a short fixture) */
 for (int i=0; i<n; i++) { mute_at_ += 50000; select_at = mute_at_; host_sample(mute_at_,mute_pts += 16,mute_tick,mute_title,1,0); }
 (void)h;
}
static void scan_flow(int v, struct ub_aud_host *h, struct ub_ai_topic *p2, uint32_t reader) {
 uint64_t ret;
 (void)reader;
 mute_title = 20000;
 p2->h.rev = 2; p2->keep = 1; p2->action = UB_AI_PICK; p2->state = (struct ub_ai_status){0};
 p2->path = (const uint8_t *)"Next.dts";
 audio_event(&aud,p2,6);
 mute_play(h,1);
 CHECK(applying(h,1) && h->ticket);
 for (int i=0; i<40 && aud.io->state != J_DONE; i++) ub_aud_io_pass(&aud);
 CHECK(aud.io->state == J_DONE);
 if (v==50) {
  for (int i=0; i<4; i++) mute_play(h,1);
  pthread_mutex_lock(&aud.mtx); h->candidate->decoded = 1; h->candidate->end = 0; h->candidate->res.from = h->candidate->res.to = UB_RES_NONE; h->candidate->res.waits = 1; pthread_mutex_unlock(&aud.mtx);
 }
 mute_play(h,1);
 CHECK(applying(h,1) && !aud.bind[0].plan->muted && pue_calls == 1);
 lose(aud.bind[0].plan);
 if (v==54 || v==55) {   /* the gate keeps the select out; stock starts a disc track: no select, the pick goes on */
  gate_refuse = 1;
  for (int i=0; i<6 && !h->core.a.bridge; i++) mute_play(h,1);
  int asked = gate_enters;
  for (int i=0; i<3; i++) mute_play(h,1);
  CHECK(gate_enters > asked && h->dispatch_attempt == h->core.a.id && aud.att.id != aud.att.settled);   /* refused, still open */
  CHECK(h->core.a.bridge && !h->core.a.claim && pue_calls == 1);
  gate_refuse = 0;
  start(v==54 ? 1 : 0); l1_state = 4;
  mute_play(h,1);
  ub_ah_announce(v==54 ? 2 : 1);
  for (int i=0; i<3; i++) mute_play(h,1);
  struct ub_ai_status w = ub_ah_status(h);
  CHECK(w.actual == UB_AI_DISC && w.pending == UB_AI_PICK && w.reason == UB_AI_OK && !h->mute && pue_calls == 1);
  CHECK(h->core.a.revision == 2 && !h->core.a.bridge && h->core.a.stage == AC_POSITION && h->candidate);
  while (ub_aud_io_pass(&aud)) {}
  for (int i=0; i<20 && pue_calls < 2; i++) mute_play(h,1);
  CHECK(pue_calls == 2 && pue_data[0] > 2);
  return;
 }
 for (int i=0; i<6 && pue_calls < 2; i++) mute_play(h,1);
 CHECK(pue_calls == 2 && pue_data[0] == 2 && h->core.a.claim && h->candidate);   /* one select, to the disc track */
 if (v==42) { p2->h.rev = 3; audio_event(&aud,p2,6); CHECK(h->core.a.claim && h->action == AC_PICK); }
 start(1); l1_state = v==52 ? UB_AUD_L1_READING : 4; ub_ah_announce(2);
 if (v==51 || v==52) __atomic_store_n(&h->mark,h->core.load.epoch,__ATOMIC_SEQ_CST);
 mute_play(h,1);
 struct ub_ai_status s = ub_ah_status(h);
 if (v==51 || v==52) {
  if (v==52) CHECK(s.actual == UB_AI_DISC && h->core.a.claim);
  l1_state = 4;
  for (int i=0; i<6; i++) mute_play(h,1);
  s = ub_ah_status(h);
  CHECK(s.reason == UB_AI_DEPARTED && !s.pending && !h->candidate && pue_calls == 2);
  return;
 }
 CHECK(s.actual == UB_AI_DISC && s.pending == UB_AI_PICK && s.reason == UB_AI_OK && !h->mute);
 if (v==42) { mute_play(h,1); CHECK(h->core.a.id && h->core.a.revision == 3 && !h->core.a.bridge && h->ticket); return; }
 CHECK(h->core.a.revision == 2 && h->candidate);
 if (v==50) return;
 scan_wait(h,400);   /* 20 s: no deadline, no other select */
 s = ub_ah_status(h);
 CHECK(s.actual == UB_AI_DISC && s.pending == UB_AI_PICK && s.reason == UB_AI_OK && pue_calls == 2 && h->candidate);
 if (v==48) { start(1); ub_ah_announce(2); mute_play(h,1); CHECK(h->candidate && h->core.a.id); }
 while (ub_aud_io_pass(&aud)) {}
 for (int i=0; i<20 && pue_calls < 3; i++) mute_play(h,1);
 CHECK(pue_calls == 3 && pue_data[0] > 2);
 unsigned r = (unsigned)pue_data[0]-3u;
 start(2+r);
 uint32_t rd = open_r(r,0);
 CHECK(start_el(r,0));
 ub_ah_announce(3+r);
 mute_play(h,1);
 io_auto = 1; CHECK(!read_at(rd,400u*32u,32u*UB_CLIP_UNIT_BYTES,&ret)); io_auto = 0;
 mute_play(h,1);
 s = ub_ah_status(h);
 CHECK(s.actual == UB_AI_EXTERNAL && s.active == 2 && !s.pending && s.reason == UB_AI_OK);
}
/* The playing sound goes on while another raw file is scanned (keep), then one silent change. v: 70 the whole way, with a
 * jump and a pause; 71 AUDIO while engage still reads the new file, 73 during the scan; 72 ours fails: the disc, then the
 * new file; 74 Off; 76 a newer pick of the same sort, 77 one that silences ours; 78 the new file fails, 79 engage ends the
 * pick before it is read, 82 the viewer takes it back: ours goes on; 80 the stick goes */
static int sounds(struct ub_aud_host *h) {
 return h->core.life.binding && !h->mute && aud.bind[0].plan && !aud.bind[0].plan->muted && !aud.bind[0].plan->failed;
}
static void to_disc(struct ub_aud_host *h, unsigned reason) {
 for (int i=0; i<8 && ub_ah_status(h).actual != UB_AI_DISC; i++) { mute_play(h,1); if (pue_calls == 2) { start(1); l1_state = 4; ub_ah_announce(2); } }
 for (int i=0; i<3; i++) mute_play(h,1);
 struct ub_ai_status s = ub_ah_status(h);
 CHECK(s.actual == UB_AI_DISC && !s.pending && s.reason == reason && !h->candidate && pue_calls == 2);
}
/* engage's topic also says which revision it last heard playing: 1, until a case lets a later report through */
static uint32_t engage_heard;
static void keep_state(struct ub_ai_topic *p2, uint32_t rev, int keep, unsigned action, struct ub_ai_status s) {
 s.actual = UB_AI_EXTERNAL; s.active = engage_heard;
 p2->h.rev = rev; p2->keep = (uint8_t)keep; p2->action = (uint8_t)action; p2->state = s;
 audio_event(&aud,p2,6);
}
/* the pick ended and ours never stopped: it plays under the pick's revision with the reason; then its own end, or Off */
static void stays(struct ub_aud_host *h, struct ub_ai_topic *p2, unsigned reason, int end) {
 for (int i=0; i<40; i++) { mute_play(h,1); if (!sounds(h)) break; }
 struct ub_ai_status s = ub_ah_status(h);
 struct ub_ai_topic rep = report_body(h,p2->h);
 CHECK(sounds(h) && s.actual == UB_AI_EXTERNAL && s.active == h->last_rev && !s.pending && s.reason == reason && pue_calls == 1);
 CHECK(rep.keep && !rep.scan && !rep.route && !h->candidate && !h->core.a.id);
 CHECK(start_el(0,0));                                     /* a jump: nothing is "playing" for a moment, and the track is still kept */
 host_sample(mute_at_ += 50000,mute_pts,mute_tick,mute_title,1,0);
 rep = report_body(h,p2->h);
 CHECK(rep.state.actual == UB_AI_UNKNOWN && rep.keep && rep.state.reason == reason);
 for (int i=0; i<4; i++) mute_play(h,1);
 CHECK(report_body(h,p2->h).keep && sounds(h));
 if (end) { pthread_mutex_lock(&aud.mtx); aud.bind[0].plan->failed = 1; ub_ah_changed(h); pthread_mutex_unlock(&aud.mtx); }
 else keep_state(p2,h->last_rev+1,0,UB_AI_OFF,(struct ub_ai_status){.pending=UB_AI_OFF});
 to_disc(h,end ? UB_AI_LOST : UB_AI_OK);
 CHECK(!report_body(h,p2->h).keep);
}
/* The new file has begun or plays, and engage does not know it yet: its next words still mean the track before. Yellow for that file
 * (83) ends it, and engage starts the track before it anew. A third file lets it play until that one is ready, but it cannot go on in
 * its place: when the third is refused or taken back it ends as well. */
static void overtaken(int v, struct ub_aud_host *h, struct ub_ai_topic *p2) {
 if (v==83) p2->pick = 2;                                  /* Yellow for the file that plays already */
 else {
  p2->path = (const uint8_t *)"Film.dts";                  /* a third file: read (86, 87, 88), or seen first when its head was read (90) */
  keep_state(p2,3,1,v==90 ? UB_AI_PICK : UB_AI_NONE,(struct ub_ai_status){.pending=v==90 ? 0 : UB_AI_PICK});
  CHECK(!aud.bind[1].plan->muted && h->unnamed);
  mute_play(h,1);
 }
 if (v==83 || v==87) keep_state(p2,h->ack == 3 ? 4 : 3,1,UB_AI_CANCEL,(struct ub_ai_status){0});
 else if (v!=90) keep_state(p2,3,1,UB_AI_NONE,(struct ub_ai_status){.reason=UB_AI_FORMAT});
 mute_play(h,1);
 CHECK(!h->stays && !report_body(h,p2->h).keep && aud.bind[1].plan->muted == (v!=90));
 if (v==83) {
  /* No survivor. While engage decides whether to restart A, neither the
   * cancelled file's end nor its decoder going away may call the disc. */
  CHECK(h->mute && h->ack==3 && !ub_ah_status(h).pending);
  struct ub_aud_plan *p=aud.bind[1].plan;
  p->end=1;
  for (int i=0;i<5;i++) mute_play(h,1);
  CHECK(!h->core.a.id && pue_calls==2 && !h->core.bound[1].end);
  p->failed=1;
  mute_play(h,1);
  CHECK(!h->core.a.id && pue_calls==2 && !h->core.bound[1].cause);
  keep_state(p2,3,0,UB_AI_NONE,(struct ub_ai_status){0});
  for (int i=0;i<8 && pue_calls==2;i++) mute_play(h,1);
  CHECK(!h->mute && !h->ack && pue_calls==3 && pue_data[0]==2 && h->core.bound[1].end);
  start(1); l1_state=4; ub_ah_announce(2); mute_play(h,1);
  CHECK(ub_ah_status(h).actual==UB_AI_DISC);
  return;
 }
 if (v==90) CHECK(!h->mute && h->core.a.id);
 else CHECK(ub_ah_status(h).actual != UB_AI_EXTERNAL);
}
static void keep_flow(int v, struct ub_aud_host *h, struct ub_ai_topic *p2, uint32_t reader) {
 uint64_t ret;
 engage_heard = 1;
 struct ub_ai_status s;
 mute_title = 100000;
 p2->path = (const uint8_t *)"Next.dts";
 keep_state(p2,2,1,UB_AI_NONE,(struct ub_ai_status){.pending=UB_AI_PICK});   /* engage reads the new file's head */
 for (int i=0; i<4; i++) mute_play(h,1);
 CHECK(sounds(h) && h->ack == 2);
 if (v==79) { keep_state(p2,2,1,UB_AI_NONE,(struct ub_ai_status){.reason=UB_AI_SETTING}); stays(h,p2,UB_AI_SETTING,1); return; }
 if (v==71) { CHECK(!viewer_change(1) && h->mark); start(0); ub_ah_announce(1); mute_play(h,1); mute_play(h,1); }
 keep_state(p2,2,1,UB_AI_PICK,(struct ub_ai_status){0});
 mute_play(h,1);
 if (v!=71) {
  for (int i=0; i<40 && aud.io->state != J_DONE; i++) ub_aud_io_pass(&aud);
  CHECK(aud.io->state == J_DONE && indexing());
  for (int i=0; i<160; i++) {                              /* 8 s of the scan, paused for a while: nothing changes for the ear */
   mute_at_ += 50000; select_at = mute_at_; mute_tick++; mute_pts += 16;
   if (i<40) mute_title += 2250;
   host_sample(mute_at_,mute_pts,mute_tick,mute_title,i<60 || i>100,0);
   if (!sounds(h) || !applying(h,1) || pue_calls != 1) { CHECK(0); break; }
  }
  CHECK(h->candidate && h->scan > 1 && h->scan < 100 && report_body(h,p2->h).scan == h->scan);
 }
 if (v==73) { CHECK(!viewer_change(1) && h->mark); start(0); ub_ah_announce(1); }
 if (v==71 || v==73) {                                     /* the press went to stock, and no pick follows it */
  unsigned calls = pue_calls;
  for (int i=0; i<60; i++) { mute_play(h,1); while (ub_aud_io_pass(&aud)) {} }
  s = ub_ah_status(h);
  CHECK(s.actual == UB_AI_DISC && s.reason == UB_AI_DEPARTED && !s.pending && !h->candidate && h->last_rev == 2 && pue_calls == calls);
  return;
 }
 if (v==72) {
  pthread_mutex_lock(&aud.mtx); aud.bind[0].plan->failed = 1; ub_ah_changed(h); pthread_mutex_unlock(&aud.mtx);
  for (int i=0; i<8 && pue_calls < 2; i++) mute_play(h,1);
  CHECK(pue_calls == 2 && pue_data[0] == 2 && h->candidate);
  start(1); l1_state = 4; ub_ah_announce(2);
  scan_wait(h,400);                                        /* no deadline and no other select while the disc plays */
  s = ub_ah_status(h);
  CHECK(s.actual == UB_AI_DISC && s.pending == UB_AI_PICK && s.reason == UB_AI_OK && h->candidate && h->scan && pue_calls == 2);
  while (ub_aud_io_pass(&aud)) {}
  for (int i=0; i<20 && pue_calls < 3; i++) mute_play(h,1);
  CHECK(pue_calls == 3 && pue_data[0] > 2);
  return;
 }
 if (v==74) { keep_state(p2,3,0,UB_AI_OFF,(struct ub_ai_status){.pending=UB_AI_OFF}); to_disc(h,UB_AI_OK); return; }
 if (v==76 || v==77) {
  keep_state(p2,3,v==76,UB_AI_NONE,(struct ub_ai_status){.pending=UB_AI_PICK});
  mute_play(h,1);
  CHECK(!h->candidate && h->ack == 3 && !h->core.a.id && ub_ah_status(h).reason == UB_AI_OK);
  CHECK(sounds(h));
  return;
 }
 if (v==78 || v==89 || v==91) {
  pthread_mutex_lock(&aud.mtx); h->candidate->failed = 1; pthread_mutex_unlock(&aud.mtx);
  if (v!=78) {                                             /* its report is on the way when Yellow comes (89), or a third file and then Yellow (91) */
   mute_play(h,1);
   CHECK(h->stays && h->last_rev == 2);
   if (v==91) { keep_state(p2,3,1,UB_AI_NONE,(struct ub_ai_status){.pending=UB_AI_PICK}); mute_play(h,1); }
   keep_state(p2,v==91 ? 4 : 3,1,UB_AI_CANCEL,(struct ub_ai_status){0});
  }
  stays(h,p2,v==78 ? UB_AI_LOST : UB_AI_OK,0);
  return;
 }
 if (v==82) { keep_state(p2,3,1,UB_AI_CANCEL,(struct ub_ai_status){0}); stays(h,p2,UB_AI_OK,0); return; }
 if (v==80) { p2->h.media++; keep_state(p2,3,1,UB_AI_NONE,(struct ub_ai_status){.reason=UB_AI_LOST}); CHECK(!h->stays); to_disc(h,UB_AI_LOST); return; }
 CHECK(start_el(0,0));                                     /* a jump: ours follows, the pick keeps waiting */
 for (int i=0; i<10; i++) mute_play(h,1);
 CHECK(sounds(h) && h->core.a.id && h->candidate && pue_calls == 1);
 while (ub_aud_io_pass(&aud)) {}
 for (int i=0; i<30 && pue_calls < 2; i++) { CHECK(sounds(h)); mute_play(h,1); }
 CHECK(pue_calls == 2 && pue_data[0] == 4 && !h->scan);    /* one select, reserve to reserve: the change itself */
 CHECK(h->mute && aud.bind[0].plan->muted);
 start(3);
 uint32_t rd = open_r(1,0);
 CHECK(start_el(1,0));
 ub_ah_announce(4);
 mute_play(h,1);
 if (v==88) { CHECK(h->mute && h->core.life.binding != h->mute); overtaken(v,h,p2); return; }   /* started, not a sound yet */
 io_auto = 1; CHECK(!read_at(rd,400u*32u,32u*UB_CLIP_UNIT_BYTES,&ret)); io_auto = 0;
 mute_play(h,1);
 s = ub_ah_status(h);
 CHECK(s.actual == UB_AI_EXTERNAL && s.active == 2 && !s.pending && s.reason == UB_AI_OK && !h->scan);
 if (v==83 || v>=86) { overtaken(v,h,p2); return; }
 engage_heard = 2;
 pthread_mutex_lock(&aud.mtx); aud.bind[1].plan->end = 0; aud.bind[1].plan->res.waits = 30; pthread_mutex_unlock(&aud.mtx);
 for (int i=0; i<25; i++) mute_play(h,1);                  /* a jump past what is scanned: silent, and the report says how far */
 CHECK(h->scan && h->scan < 100 && !h->mute);
 if (v!=84) return;                                        /* the search continues under a new pick */
 ub_aud_close(&aud,reader);   /* release the first reserve for the third selection */
 struct ub_aud_plan *old = aud.bind[1].plan;
 struct raw_index *x = ((struct ub_aud_raw *)old->ctx)->index;
 x->scan = (struct cursor){.at=*anchor(old->ctx,0,0)}; x->known = x->stop = 0;   /* its scan really stands at the start */
 p2->path = (const uint8_t *)"Film.dts";
 keep_state(p2,3,1,UB_AI_PICK,(struct ub_ai_status){0});
 mute_play(h,1);
 for (int i=0; i<40 && aud.io->state != J_DONE; i++) ub_aud_io_pass(&aud);
 CHECK(aud.io->state == J_DONE && aud.io->done_plan);
 pthread_mutex_lock(&aud.mtx); old->res.waits = 30; aud.io->done_plan->end = 0; aud.io->done_plan->res.waits = 30; pthread_mutex_unlock(&aud.mtx);
 for (int i=0; i<20 && pue_calls < 3; i++) mute_play(h,1);
 CHECK(pue_calls==2 && h->candidate && !old->failed && !old->muted && old->res.waits);
 for (int i=0;i<30 && pue_calls==2;i++) { while (ub_aud_io_pass(&aud)) {} mute_play(h,1); }
 CHECK(pue_calls==3 && pue_data[0]>2);
}
/* A change made in a pause: the report says so only when nothing but the film is missing, and takes it back when the film
 * runs; again when the film is paused in the middle, off normal speed, and for an Off. Never in a pause without a change. */
static unsigned film_said(struct ub_aud_host *h) { return report_body(h,h->core.load.h).film; }
static void film_flow(struct ub_aud_host *h, struct ub_ai_topic *p2) {
 uint64_t ret;
 engage_heard = 1;
 mute_title = 100000;
 p2->path = (const uint8_t *)"Next.dts";
 mute_play(h,0);
 CHECK(!film_said(h));
 keep_state(p2,2,1,UB_AI_NONE,(struct ub_ai_status){.pending=UB_AI_PICK});
 mute_play(h,0);
 CHECK(h->ack == 2 && !film_said(h));                           /* engage still reads the file */
 keep_state(p2,2,1,UB_AI_PICK,(struct ub_ai_status){0});
 mute_play(h,0);
 CHECK(h->ticket && !film_said(h));
 for (int i=0; i<40 && aud.io->state != J_DONE; i++) ub_aud_io_pass(&aud);
 CHECK(indexing());
 for (int i=0; i<25 && !h->scan; i++) mute_play(h,0);
 CHECK(h->candidate && h->scan && !film_said(h));               /* its index is on the way: that goes on in a pause */
 while (ub_aud_io_pass(&aud)) {}
 mute_play(h,0);
 struct ub_ai_topic r = report_body(h,h->core.load.h), q;
 CHECK(r.film == 1 && r.state.pending == UB_AI_PICK && !r.scan && pue_calls == 1);
 out.off_speed = 1; mute_play(h,1);
 q = report_body(h,h->core.load.h);
 CHECK(q.film == 2 && !report_same(&r,&q) && pue_calls == 1);
 out.off_speed = 0; mute_play(h,1);
 CHECK(!film_said(h));
 for (int i=0; i<30 && pue_calls < 2; i++) mute_play(h,1);
 CHECK(pue_calls == 2 && pue_data[0] == 4);
 start(3);
 uint32_t rd = open_r(1,0);
 CHECK(start_el(1,0));
 ub_ah_announce(4);
 mute_play(h,0);
 CHECK(film_said(h) == 1);                                      /* paused before its first sound */
 mute_play(h,1);
 CHECK(!film_said(h));
 io_auto = 1; CHECK(!read_at(rd,2592u*32u,32u*UB_CLIP_UNIT_BYTES,&ret)); io_auto = 0;
 mute_play(h,1); mute_play(h,0);
 CHECK(!ub_ah_status(h).pending && !film_said(h));
 engage_heard = 2;
 keep_state(p2,3,0,UB_AI_OFF,(struct ub_ai_status){.pending=UB_AI_OFF});
 mute_play(h,0);
 CHECK(ub_ah_status(h).pending == UB_AI_OFF && film_said(h) == 1 && pue_calls == 2);
 p2->path = (const uint8_t *)"Film.dts";                   /* another pick instead: not a word before its file is ready */
 keep_state(p2,4,0,UB_AI_PICK,(struct ub_ai_status){0});
 for (int i=0; i<3; i++) { mute_play(h,0); CHECK(ub_ah_status(h).pending == UB_AI_PICK && !film_said(h)); }
}
#ifdef UB_FLAC_SUITE
static struct { uint32_t size; uint8_t digest[32]; } raw_next;
static uint32_t two_raw_files(void) {
 raw_next.size = raw_cut("real.50dvb.ac3",RAW_TWO);
 sha_of(content,65536,raw_next.digest);
 stick_file("Next.ac3",content,raw_next.size,0);
 stick_file("Third.ac3",content,raw_next.size,0);
 uint32_t n = raw_cut("real.50.ac3",RAW_TWO);
 stick_file("Film.ac3",content,n,0);
 return n;
}
/* A change to another raw file as PCM deep in the film, with the real child: the worker itself states that the index is
 * on the way, the first file, an original, plays on, and the new one starts by itself once its index and 4 s of it are there. */
static void scan_real(struct ub_aud_host *h, struct ub_ai_topic *p2) {
 uint64_t ret;
 mute_title = 15*45000;
 p2->h.rev = 2; p2->keep = 1; p2->action = UB_AI_PICK; p2->state = (struct ub_ai_status){0};
 p2->path = (const uint8_t *)"Next.ac3"; p2->length = 8; p2->size = raw_next.size; p2->pcm = p2->edit.v[7] = 1;
 memcpy(p2->digest,raw_next.digest,32);
 audio_event(&aud,p2,6);
 mute_play(h,1);
 for (int i=0; i<200 && !aud.io->wait; i++) ub_aud_io_pass(&aud);
 mute_play(h,1);
 const struct ub_aud_raw *first = aud.bind[0].plan->ctx;
 CHECK(h->ticket && aud.io->wait && aud.io->r && !aud.io->r->lane && applying(h,1));   /* no decoder before the index is there */
 for (int i=0; i<60 && pue_calls < 2; i++) { CHECK(sounds(h)); while (ub_aud_io_pass(&aud)) {} mute_play(h,1); }
 CHECK(pue_calls == 2 && pue_data[0] > 2 && h->mute && aud.io->lane[0].r && first->fd >= 0);
 while (ub_aud_io_pass(&aud)) {}
 CHECK(!aud.bind[0].plan->res.mem && !h->core.bound[0].cause);   /* and the first gives its memory back */
 unsigned r = (unsigned)pue_data[0]-3u;
 start(2+r);
 uint32_t rd = open_r(r,0);
 CHECK(start_el(r,0));
 ub_ah_announce(3+r);
 mute_play(h,1);
 io_auto = 1; CHECK(!read_at(rd,(((mute_title*9u>>9)+63u)&~31u)*32u,32u*UB_CLIP_UNIT_BYTES,&ret)); io_auto = 0;
 mute_play(h,1);
 struct ub_ai_status s = ub_ah_status(h);
 CHECK(s.actual == UB_AI_EXTERNAL && s.active == 2 && !s.pending && s.reason == UB_AI_OK);
}
/* The playing sound is a real decoder's and the next file needs one too: the first plays on with its own settings, its decoder at work,
 * while the index and the reserve of the next grow: two decoders, until the change leaves the first. end: the first ends during the wait, and its decoder goes. */
static void keep_real(struct ub_aud_host *h, struct ub_ai_topic *p2, uint32_t reader, int end) {
 scan_real(h,p2);
 ub_aud_close(&aud,reader);                               /* stock closed the first reserve when it left it */
 unsigned r = h->core.life.stream-3u, calls = pue_calls, waited = 0, two = 0;
 struct ub_aud_plan *old = aud.bind[r].plan;
 struct ub_aud_raw *track = old ? old->ctx : NULL;
 CHECK(old && old->decoded && track->lane && !old->muted);
 uint64_t place = input_time(track,900000);
 engage_heard = 2;
 p2->path = (const uint8_t *)"Third.ac3"; p2->length = 9; ub_bus_put32(p2->edit.v,5000);
 keep_state(p2,3,1,UB_AI_PICK,(struct ub_ai_status){0});
 mute_play(h,1);
 CHECK(h->ticket && !h->mute);
 for (int i=0; i<400 && pue_calls == calls; i++) {
  ub_aud_io_pass(&aud);
  if (aud.io->wait) waited++;
  two |= aud.io->lane[0].r && aud.io->lane[1].r;
  scan_wait(h,1);
  if (pue_calls != calls) break;
  CHECK(!h->mute && !old->muted && track->lane && !old->failed && applying(h,2) && input_time(track,900000) == place);
  if (end && waited > 1) break;
 }
 CHECK(waited && two == !end);
 if (end) {   /* the disc, then the new file by itself: the ended track's decoder goes too */
  pthread_mutex_lock(&aud.mtx); old->end = 1; ub_ah_changed(h); pthread_mutex_unlock(&aud.mtx);
  for (int i=0; i<20 && pue_calls == calls; i++) mute_play(h,1);
  CHECK(pue_calls == calls+1 && pue_data[0] == 2);
  start(1); l1_state = 4; ub_ah_announce(2);
  calls++;
  for (int i=0; i<60 && pue_calls == calls; i++) { while (ub_aud_io_pass(&aud)) {} mute_play(h,1); }
 }
 CHECK(pue_calls == calls+1 && pue_data[0] > 2);
 while (ub_aud_io_pass(&aud)) {}
 CHECK((aud.io->lane[0].r != NULL)+(aud.io->lane[1].r != NULL) == 1 && !track->lane);
}
#endif
static void mute_flow(int v, struct ub_aud_host *h, struct ub_ai_topic *t, uint32_t reader) {
 struct ub_ai_topic p2 = *t;
 uint64_t ret;
 mute_at_ = 400000; mute_tick = 8; mute_title = 18000; mute_pts = 128;
 if (v==56 || v==57) {
  part_counts(0,2);
  if (v==56) aud.bind[0].plan->end = 1;
  else { p2.h.media++; audio_event(&aud,&p2,6); }
  for (int i=0; i<6; i++) mute_play(h,1);
  struct ub_ai_status s = ub_ah_status(h);
  CHECK(pue_calls==1 && s.pending==UB_AI_OFF && s.actual==UB_AI_UNKNOWN);
  if (v==57) {
   CHECK(s.reason==UB_AI_LOST);
   part_index=1;
   for (int i=0; i<6 && pue_calls==1; i++) mute_play(h,1);
   CHECK(pue_calls==2 && pue_data[0]==2);
   return;
  }
  CHECK(s.reason==UB_AI_ENDED);
  p2.h.rev=2; p2.action=UB_AI_PICK; p2.path=(const uint8_t *)"Next.dts";
  audio_event(&aud,&p2,6);
  for (int i=0; i<8; i++) mute_play(h,1);
  CHECK(!h->core.a.bridge && pue_calls==1 && h->ticket);
  for (int i=0; i<30 && pue_calls==1; i++) {
   while (ub_aud_io_pass(&aud)) {}
   mute_play(h,1);
  }
  CHECK(pue_calls==2 && pue_data[0]==4 && h->core.a.claim);
  return;
 }
 if (v==30) {   /* revision 1's file simply ends: reason ENDED, then the disc, nothing pending */
  pthread_mutex_lock(&aud.mtx); aud.bind[0].plan->end = 1; pthread_mutex_unlock(&aud.mtx);   /* reached at once */
  for (int i=0; i<8 && ub_ah_status(h).actual != UB_AI_DISC; i++) {
   mute_play(h,1);
   if (pue_calls == 2) { start(1); l1_state = 4; ub_ah_announce(2); }
  }
  for (int i=0; i<3 && h->core.a.id; i++) mute_play(h,1);
  struct ub_ai_status s = ub_ah_status(h);
  CHECK(s.actual == UB_AI_DISC && !s.pending && s.reason == UB_AI_ENDED && pue_calls == 2 && pue_data[0] == 2);
  return;
 }
#ifdef UB_FLAC_SUITE
 if (v==53) { scan_real(h,&p2); return; }
 if (v==62 || v==63) { keep_real(h,&p2,reader,v==63); return; }
#endif
 if (v==85) { film_flow(h,&p2); return; }
 if (v>=70) { keep_flow(v,h,&p2,reader); return; }
 if (v>=40) { scan_flow(v,h,&p2,reader); return; }
 if (v==18) h->selection = 0;
#ifdef UB_FLAC_SUITE
 if (v==28) { h->waiting.tracks.n = 2; v = 23; }   /* revision 1 came from a file with a list */
#endif
 p2.h.rev = 2; p2.action = UB_AI_NONE; p2.state = (struct ub_ai_status){.pending=UB_AI_PICK};
 audio_event(&aud,&p2,6);
 CHECK(h->ack == 2 && !h->mute && !aud.bind[0].plan->muted);      /* ours plays until the new file is selected */
 if (v==18) {   /* nothing of ours: nothing to report and nothing to silence */
  CHECK(!ub_ah_status(h).pending);
  ub_ah_mute(&aud,1);
  CHECK(!h->mute && !aud.bind[0].plan->muted);
  h->selection = 1;
  return;
 }
 CHECK(playing(h,1));
 if (v==31) {   /* another change muted A, B waits on its index and then on a choice */
  engage_heard=1;
  ub_ah_mute(&aud,1);
  p2.action=UB_AI_PICK;
  audio_event(&aud,&p2,6); mute_play(h,1);
  CHECK(h->ticket && h->mute);
  h->mute_us=14900000; aud.io->wait=25;
  scan_wait(h,320);
  CHECK(h->mute && h->mute_us==14900000 && !h->scan);
  /* A pause and slow motion do not charge the silence. A wait that has read nothing does. The silenced file may end or fail: no disc. */
  unsigned calls=pue_calls;
  aud.io->wait=0;
  for (int i=0;i<10;i++) mute_play(h,0);
  out.off_speed=1;
  for (int i=0;i<10;i++) mute_play(h,1);
  out.off_speed=0;
  CHECK(h->mute_us==14900000);
  h->mute_us=0;
  for (int i=0;i<4;i++) mute_play(h,1);
  CHECK(h->mute_us>=150000 && h->mute);
  pthread_mutex_lock(&aud.mtx); aud.bind[0].plan->failed=1; ub_ah_changed(h); pthread_mutex_unlock(&aud.mtx);
  for (int i=0;i<4;i++) mute_play(h,1);
  CHECK(pue_calls==calls && !h->core.a.bridge && !h->core.bound[0].cause);
  h->mute_us=14900000;
  aud.io->state=J_CHOICE; aud.io->wait=0;
  scan_wait(h,320);
  CHECK(h->mute && h->choosing && h->mute_us==14900000);
  aud.io->state=J_RUN; aud.io->wait=25; mute_play(h,1);   /* its percentage ends with the pick, below */
  keep_state(&p2,3,1,UB_AI_NONE,(struct ub_ai_status){.pending=UB_AI_PICK});
  h->scan=70;   /* a displayed percentage does not extend the budget */
  mute_play(h,1);CHECK(h->mute && !h->choosing);
  mute_play(h,1);CHECK(!h->mute && !h->ack && h->reason==UB_AI_STALLED);
  to_disc(h,UB_AI_STALLED);
  return;
 }
 if (v==24) {   /* an Off claimed in apl_bdv when a newer pick appears: the report names the Off's revision */
  p2.h.rev = 3; p2.action = UB_AI_OFF; p2.state = (struct ub_ai_status){.pending=UB_AI_OFF};
  audio_event(&aud,&p2,6);
  mute_play(h,1);
  p2.h.rev = 4; p2.action = UB_AI_NONE; p2.state = (struct ub_ai_status){.pending=UB_AI_PICK};
  audio_event(&aud,&p2,6);
  CHECK(h->ack == 4 && report_body(h,t->h).h.rev == 3);
  return;
 }
 if (v==27) {   /* the stick goes after the pick was queued, before its offer: LOST, then disc; no silent wait */
  p2.action = UB_AI_PICK; p2.state = (struct ub_ai_status){0};
  audio_event(&aud,&p2,6);
  CHECK(h->action == AC_PICK);
  p2.h.media++;
  audio_event(&aud,&p2,6);
  CHECK(!h->action && !h->mute && ub_ah_status(h).reason == UB_AI_LOST);
  return;
 }
 if (v==12) {   /* engage ended the change: its reason first, then disc (no LOST overwrite) */
  p2.h.rev = 2; p2.state = (struct ub_ai_status){.reason=UB_AI_FORMAT};
  audio_event(&aud,&p2,6);
  for (int i=0; i<4 && ub_ah_status(h).actual != UB_AI_DISC; i++) {
   CHECK(ub_ah_status(h).reason == UB_AI_FORMAT);
   mute_play(h,1);
   if (pue_calls == 2) { start(1); l1_state = 4; ub_ah_announce(2); }
  }
  for (int i=0; i<3 && h->core.a.id; i++) mute_play(h,1);   /* the restore settles, its receipt keeps the reason */
  CHECK(!h->mute && !h->core.a.id && ub_ah_status(h).reason == UB_AI_FORMAT && pue_calls == 2 && pue_data[0] == 2);
  CHECK(!ub_ah_status(h).pending && !h->ack);   /* engage ended revision 2 and the disc plays: nothing pending */
  return;
 }
 if (v==13) {
  ub_aud_load_none(&aud); mute_play(h,1);
  CHECK(!h->mute && !h->ack && !ub_ah_status(h).pending);
  return;
 }
 if (v==14) {
  p2.h.rev = 3; p2.action = UB_AI_OFF;
  audio_event(&aud,&p2,6);
  CHECK(!h->mute && h->action == AC_OFF);
  return;
 }
 if (v==16) {   /* a newer pick: still one pending intent */
  p2.h.rev = 3; p2.action = UB_AI_NONE;
  audio_event(&aud,&p2,6);
  CHECK(!h->mute && h->ack == 3 && playing(h,1));
  return;
 }
#ifdef UB_FLAC_SUITE
 if (v==21) {   /* the new file lists several tracks and the viewer is still choosing */
  h->waiting.tracks.n = 2; h->choosing = 1;   /* the io worker waits for the viewer's track (J_CHOICE) */
  for (int i=0; i<320; i++) mute_play(h,1);   /* 16 s of normal play while the list is on screen */
  CHECK(!h->mute && !aud.bind[0].plan->muted && ub_ah_status(h).reason != UB_AI_STALLED);   /* ours plays on: a choice is not a stall */
  return;
 }
#endif
 if (v==15) {   /* the viewer's AUDIO leaves during the change: DEPARTED, nothing picked after it */
  p2.action = UB_AI_PICK; p2.state = (struct ub_ai_status){0};
  audio_event(&aud,&p2,6);   /* the pick is queued when the viewer presses AUDIO */
  CHECK(h->action == AC_PICK);
  CHECK(!viewer_change(1) && h->mark);
  start(0); ub_ah_announce(1);
  mute_play(h,1);
  CHECK(ub_ah_status(h).actual == UB_AI_DISC && ub_ah_status(h).reason == UB_AI_DEPARTED && !ub_ah_status(h).pending);
  CHECK(!h->mute && !h->action && !h->ack && h->last_rev == 2);
  unsigned calls = pue_calls;
  audio_event(&aud,&p2,6);   /* engage's later topics of revision 2 start nothing */
  for (int i=0; i<60; i++) { mute_play(h,1); while (ub_aud_io_pass(&aud)) {} }
  CHECK(!h->action && !h->core.a.id && !ub_ah_status(h).pending && pue_calls == calls);
  return;
 }
 p2.action = UB_AI_PICK; p2.state = (struct ub_ai_status){0};
 audio_event(&aud,&p2,6);
 CHECK(h->action == AC_PICK && applying(h,1));
 for (int i=0; i<200 && pue_calls < 2; i++) {
  mute_play(h,1);
  while (ub_aud_io_pass(&aud)) {}
  if (pue_calls<2) CHECK(applying(h,1));
 }
 CHECK(pue_calls == 2 && pue_data[0] == 4);   /* one select, reserve to reserve: the change itself */
 CHECK(ub_ah_status(h).active==2 && ub_ah_status(h).actual==UB_AI_UNKNOWN && ub_ah_status(h).pending==UB_AI_PICK);
 CHECK(h->mute && aud.bind[0].plan->muted);
 uint64_t fed = h->facts.fed;
 io_auto = 1;
 CHECK(!read_at(reader,432u*32u,32u*UB_CLIP_UNIT_BYTES,&ret));   /* the muted reserve: FILL in place */
 io_auto = 0;
 CHECK(h->facts.fed == fed);
 if (v==29) {   /* Off inside the change: from the silenced track itself */
  p2.h.rev = 3; p2.action = UB_AI_OFF;
  audio_event(&aud,&p2,6);
  CHECK(!h->mute && h->action == AC_OFF);
  return;
 }
#ifdef UB_FLAC_SUITE
 if (v==23) {   /* the change closes the old file's lane: its child exits on EOF; no cause, no disc */
  const struct ub_aud_raw *was = aud.bind[0].plan->ctx;
  while (ub_aud_io_pass(&aud)) {}
  CHECK(!was->lane && !aud.bind[0].plan->res.mem && !h->core.bound[0].cause && pue_calls == 2 && ub_ah_status(h).active==2 && ub_ah_status(h).actual==UB_AI_UNKNOWN);
  return;
 }
#endif
 if (v==17) {   /* stock never starts it: silence has an end, the disc */
  int n = 0;
  while (n<400 && pue_calls == 2) { mute_play(h,1); n++; }
  CHECK(n < 320 && pue_calls == 3 && pue_data[0] == 2 && ub_ah_status(h).reason == UB_AI_REFUSED);
  return;
 }
 if (v==25) {   /* a successor between the select and its START: that file starts and is heard until the successor is ready */
  struct ub_ai_topic p3 = p2;
  p3.h.rev = 3; p3.keep = 1; p3.action = UB_AI_NONE; p3.state = (struct ub_ai_status){.pending=UB_AI_PICK};
  audio_event(&aud,&p3,6);
  CHECK(aud.bind[1].plan && !aud.bind[1].plan->muted && aud.bind[0].plan->muted && h->unnamed);
  start(3);
  uint32_t r3 = open_r(1,0);
  CHECK(start_el(1,0));
  ub_ah_announce(4);
  mute_play(h,1);
  uint64_t f0 = h->facts.fed;
  io_auto = 1;
  CHECK(!read_at(r3,400u*32u,32u*UB_CLIP_UNIT_BYTES,&ret));
  io_auto = 0;
  for (int i=0; i<4; i++) mute_play(h,1);
  CHECK(h->facts.fed != f0 && !h->mute && !h->core.bound[1].cause && pue_calls == 2 && playing(h,2));
  return;
 }
 if (v==32) {   /* taken back between the select and its START, and engage cannot read the previous file again: silence has an end */
  struct ub_ai_topic p3 = p2;
  p3.h.rev = 3; p3.keep = 1; p3.action = UB_AI_CANCEL; p3.state = (struct ub_ai_status){0};
  audio_event(&aud,&p3,6);
  p3.h.rev = 4; p3.action = UB_AI_NONE; p3.state = (struct ub_ai_status){.pending=UB_AI_PICK};
  audio_event(&aud,&p3,6);
  CHECK(h->mute && h->ack==4 && aud.bind[1].plan->muted);
  start(3); (void)open_r(1,0);
  CHECK(start_el(1,0));
  ub_ah_announce(4);
  int n = 0;
  while (n<400 && h->mute) { mute_play(h,1); n++; }
  CHECK(n>290 && n<320 && !h->ack && h->reason==UB_AI_STALLED);
  for (int i=0; i<60 && pue_calls==2; i++) mute_play(h,1);
  CHECK(pue_calls==3 && pue_data[0]==2);
  start(1); l1_state=4; ub_ah_announce(2); mute_play(h,1);
  CHECK(ub_ah_status(h).actual==UB_AI_DISC && ub_ah_status(h).reason==UB_AI_STALLED);
  return;
 }
 start(3);
 uint32_t r2 = open_r(1,0);
 CHECK(start_el(1,0));
 ub_ah_announce(4);
 mute_play(h,1);
 CHECK(ub_ah_status(h).active==2 && ub_ah_status(h).actual==UB_AI_UNKNOWN && ub_ah_status(h).pending==UB_AI_PICK && h->mute);   /* serving, but no file AU of revision 2 yet */
 if (v==26) {   /* revision 2's binding fails before its first file AU: the disc returns, nothing stays pending */
  pthread_mutex_lock(&aud.mtx); aud.bind[1].plan->failed = 1; ub_ah_changed(h); pthread_mutex_unlock(&aud.mtx);
  for (int i=0; i<8 && ub_ah_status(h).actual != UB_AI_DISC; i++) {
   mute_play(h,1);
   if (pue_calls == 3) { start(1); l1_state = 4; ub_ah_announce(2); }
  }
  for (int i=0; i<3 && h->core.a.id; i++) mute_play(h,1);
  struct ub_ai_status s = ub_ah_status(h);
  CHECK(s.actual == UB_AI_DISC && !s.pending && s.reason == UB_AI_LOST && !h->mute && pue_calls == 3);
  return;
 }
 if (v==20) {   /* a newer change while revision 2's binding serves but has no file AU yet */
  struct ub_ai_topic p3 = p2;
  p3.h.rev = 3; p3.keep = 1; p3.action = UB_AI_NONE; p3.state = (struct ub_ai_status){.pending=UB_AI_PICK};
  audio_event(&aud,&p3,6);
  CHECK(h->ack == 3 && h->unnamed && aud.bind[1].plan && !aud.bind[1].plan->muted);
  uint64_t f0 = h->facts.fed;
  io_auto = 1;
  CHECK(!read_at(r2,400u*32u,32u*UB_CLIP_UNIT_BYTES,&ret));
  io_auto = 0;
  mute_play(h,1);
  CHECK(h->facts.fed != f0 && !h->mute && playing(h,2));   /* it is heard until revision 3 is ready */
  return;
 }
 if (v==21) {   /* and that one is selected before revision 2's first file AU: the new mute follows the new binding */
  ub_ah_mute(&aud,0);
  CHECK(h->mute == h->core.life.binding && ub_ah_status(h).active == 2 && aud.bind[1].plan->muted);
  return;
 }
 io_auto = 1;
 CHECK(!read_at(r2,400u*32u,32u*UB_CLIP_UNIT_BYTES,&ret));
 io_auto = 0;
 mute_play(h,1);
 struct ub_ai_status s = ub_ah_status(h);
 CHECK(!h->mute && s.actual == UB_AI_EXTERNAL && s.active == 2 && !s.pending && s.reason == UB_AI_OK);
}
static int off_mark;
/* The link dropped a pick's own message: only its refusal arrives, and nothing is to be kept. What played ends. */
static void lost_message(struct ub_aud_host *h, struct ub_ai_topic p2) {
 mute_at_ = 400000; mute_tick = 8; mute_title = 18000; mute_pts = 128;
 p2.path = (const uint8_t *)"Next.dts"; p2.h.rev = 2; p2.action = UB_AI_NONE; p2.state = (struct ub_ai_status){.actual=UB_AI_EXTERNAL,.active=1,.reason=UB_AI_FORMAT};
 audio_event(&aud,&p2,6);
 CHECK(aud.bind[0].plan->muted && !h->stays);
 to_disc(h,UB_AI_FORMAT);
}
/* A file whose audio dies while the film goes on. */
static void dead(struct ub_aud_host *h, int n) {
 for (int i = 0; i < n; i++) { mute_at_ += 50000; mute_tick++; mute_title += 2250; select_at = mute_at_; host_sample(mute_at_,mute_pts,mute_tick,mute_title,1,0); }
 (void)h;
}
static int asks(struct ub_aud_host *h) {   /* the report asks engage for the same file once more */
 struct ub_ai_topic r = report_body(h,h->core.load.h);
 return r.again && r.state.actual == UB_AI_EXTERNAL && r.state.active == h->last_rev && r.state.reason == UB_AI_STALLED && !r.state.pending;
}
/* engage's audio_rerun: the notice, then the EDIT, bound to the other reserve at the film's place. */
static void rerun(struct ub_aud_host *h, struct ub_ai_topic *p2, unsigned r) {
 uint64_t ret;
 unsigned calls = pue_calls;
 p2->h.rev++; p2->action = UB_AI_NONE; p2->state = (struct ub_ai_status){.pending=UB_AI_PICK,.reason=UB_AI_STALLED};
 audio_event(&aud,p2,6);
 dead(h,45);                                               /* engage reads the file again, longer than 2 s of film: no return cuts in */
 CHECK(pue_calls == calls && !h->core.bound[1-r].cause);
 p2->action = UB_AI_EDIT; audio_event(&aud,p2,6);
 for (int i = 0; i < 40 && pue_calls == calls; i++) {
  while (ub_aud_io_pass(&aud)) {}
  dead(h,1);
  struct ub_ai_status s = ub_ah_status(h);
  CHECK(s.pending == UB_AI_PICK && s.reason == UB_AI_STALLED);   /* "Restarting", from the notice to the first sound */
 }
 CHECK(pue_calls == calls+1 && pue_data[0] == 3+r && h->rerun_x);
 start(2+r);
 uint32_t rd = open_r(r,0);
 CHECK(start_el(r,0));
 ub_ah_announce(3+r);
 mute_play(h,1);
 io_auto = 1; CHECK(!read_at(rd,400u*32u,32u*UB_CLIP_UNIT_BYTES,&ret)); io_auto = 0;
 mute_play(h,1); mute_play(h,1);
 struct ub_ai_status s = ub_ah_status(h);
 CHECK(s.actual == UB_AI_EXTERNAL && s.active == p2->h.rev && !s.pending && s.reason == UB_AI_OK && !h->core.silent);
}
static void out_to_disc(struct ub_aud_host *h, unsigned calls) {
 for (int i = 0; i < 8 && pue_calls == calls; i++) dead(h,1);
 CHECK(pue_calls == calls+1 && pue_data[0] == 2);
 start(1); l1_state = 4; ub_ah_announce(2);
 for (int i = 0; i < 4; i++) dead(h,1);
 struct ub_ai_status s = ub_ah_status(h);
 CHECK(s.actual == UB_AI_DISC && !s.pending && s.reason == UB_AI_STALLED);
}
static void stall_flow(int v, struct ub_aud_host *h, struct ub_ai_topic p2) {
 mute_at_ = 400000; mute_tick = 8; mute_title = 18000; mute_pts = 128;
 for (int i = 0; i < 4; i++) mute_play(h,1);
 if (v == 103) {                                           /* another file is on the way: it goes on, and the disc plays meanwhile */
  p2.path = (const uint8_t *)"Next.dts"; p2.h.rev = 2; p2.keep = 1; p2.action = UB_AI_PICK; p2.state = (struct ub_ai_status){.actual=UB_AI_EXTERNAL,.active=1};
  audio_event(&aud,&p2,6); mute_play(h,1);
  for (int i = 0; i < 40 && aud.io->state != J_DONE; i++) ub_aud_io_pass(&aud);
  CHECK(aud.io->state == J_DONE);
  for (int i = 0; i < 70 && !h->core.silent; i++) dead(h,1);
  CHECK(h->core.silent && !h->rerun_x && !h->core.bound[0].cause && h->candidate && h->core.a.action == AC_PICK && !h->reason);
  dead(h,1);
  CHECK(pue_calls == 2 && pue_data[0] == 2);
  start(1); l1_state = 4; ub_ah_announce(2); dead(h,3);
  struct ub_ai_status s = ub_ah_status(h);
  CHECK(s.actual == UB_AI_DISC && s.pending == UB_AI_PICK && h->candidate && !s.reason);
  return;
 }
 if (v == 109) {                                           /* the file is lost in the very pass that finds the stall */
  for (int i = 0; i < 80 && h->core.progress.flat_ticks < 132750; i++) dead(h,1);
  CHECK(!h->core.silent);
  pthread_mutex_lock(&aud.mtx); aud.bind[0].plan->failed = 1; ub_ah_changed(h); pthread_mutex_unlock(&aud.mtx);
  dead(h,1);
  CHECK(h->core.silent && h->core.bound[0].cause == AC_SOURCE && !h->rerun_x && strstr(last_log,"STALLED") && strstr(last_log,"restart=0"));
  to_disc(h,UB_AI_LOST);
  return;
 }
 if (v >= 107) {                                           /* a restart (107) or a pick (108) that starts and never gives a sound of its own */
  if (v == 107) { dead(h,66); CHECK(asks(h)); }
  else p2.path = (const uint8_t *)"Next.dts";
  p2.h.rev = 2; p2.action = v == 107 ? UB_AI_EDIT : UB_AI_PICK; p2.state = (struct ub_ai_status){.pending=UB_AI_PICK,.reason=v == 107 ? UB_AI_STALLED : UB_AI_OK};
  audio_event(&aud,&p2,6);
  for (int i = 0; i < 40 && pue_calls < 2; i++) { while (ub_aud_io_pass(&aud)) {} if (v == 107) dead(h,1); else mute_play(h,1); }
  CHECK(pue_calls == 2 && pue_data[0] == 4);
  pthread_mutex_lock(&aud.mtx); aud.bind[1].plan->end = INT64_C(1)<<40; pthread_mutex_unlock(&aud.mtx);   /* not its end that brings the disc back */
  start(3); (void)open_r(1,0); CHECK(start_el(1,0)); ub_ah_announce(4);
  uint32_t b = h->core.bound[1].binding;
  for (int i = 0; i < 160 && h->core.silent != b; i++) dead(h,1);
  CHECK(h->core.silent == b && h->mute && h->core.bound[1].cause == AC_STALL && !asks(h));
  out_to_disc(h,2); dead(h,40); CHECK(pue_calls == 3);
  return;
 }
 if (v == 102) ub_ac_link(&h->core,AC_GONE);
 if (v == 104) { dead(h,55); pthread_mutex_lock(&aud.mtx); aud.bind[0].plan->failed = 1; ub_ah_changed(h); pthread_mutex_unlock(&aud.mtx); }
 dead(h,v == 104 ? 12 : 66);
 if (v == 104) { CHECK(!h->rerun_x && h->core.bound[0].cause == AC_SOURCE && !asks(h)); return; }   /* the stick is gone: no restart */
 CHECK(h->core.silent && !!h->rerun_x == (v != 102));
 if (v == 102) { CHECK(!asks(h)); out_to_disc(h,1); return; }
 CHECK(asks(h) && pue_calls == 1);
 if (v == 101) {                                           /* engage says nothing: 2 s of film, then the disc */
  dead(h,30); CHECK(asks(h) && pue_calls == 1);
  dead(h,10); out_to_disc(h,1); return;
 }
 if (v == 105) {                                           /* the viewer picks another file instead */
  p2.path = (const uint8_t *)"Next.dts"; p2.h.rev = 2; p2.action = UB_AI_PICK; p2.state = (struct ub_ai_status){.actual=UB_AI_EXTERNAL,.active=1};
  audio_event(&aud,&p2,6); dead(h,1);
  CHECK(!h->rerun_x && !ub_ah_status(h).reason && ub_ah_status(h).pending == UB_AI_PICK && !asks(h));
  return;
 }
 rerun(h,&p2,1);
 if (v == 106) h->rerun_x -= 60*90000;                     /* that was a minute of film ago */
 dead(h,70);
 CHECK(h->core.silent && asks(h) == (v == 106) && !!strstr(last_log,"restart=1") == (v == 106));
 if (v == 100) out_to_disc(h,2);
}
/* The first file started from the disc sounds, or has begun without a sound, and engage does not know it. It says "nothing
 * to keep" with the second, raw one: when that is refused the disc returns. */
static void disc_start(struct ub_aud_host *h, struct ub_ai_topic p2, int sounded) {
 mute_at_ = sounded ? 400000 : 200000; mute_tick = sounded ? 8 : 5; mute_title = sounded ? 18000 : 9000; mute_pts = sounded ? 128 : 96;
 p2.path = (const uint8_t *)"Next.dts"; p2.h.rev = 2; p2.action = UB_AI_NONE;
 p2.state = (struct ub_ai_status){.actual=sounded ? UB_AI_DISC : UB_AI_UNKNOWN,.pending=UB_AI_PICK};
 audio_event(&aud,&p2,6);
 CHECK(!h->mute && !aud.bind[0].plan->muted);
 p2.state = (struct ub_ai_status){.actual=p2.state.actual,.reason=UB_AI_SETTING};
 audio_event(&aud,&p2,6);
 to_disc(h,UB_AI_SETTING);
 CHECK(!h->stays && !report_body(h,p2.h).keep && pue_data[0] == 2);
}
/* The disc plays while a raw file is indexed: nothing of the disc's sound or of what the page says depends on keep. */
static void disc_wait(struct ub_aud_host *h, const struct ub_ai_topic *t) {
 for (int i=0; i<40 && aud.io->state != J_DONE; i++) ub_aud_io_pass(&aud);
 CHECK(aud.io->state == J_DONE);
 mute_at_ = 25000; mute_tick = 2; mute_title = 100000; mute_pts = 32;
 mute_play(h,1);
 CHECK(indexing());
 for (int i=0; i<60; i++) mute_play(h,i<40);
 struct ub_ai_topic r = report_body(h,t->h);
 CHECK(r.state.actual == UB_AI_DISC && r.state.pending == UB_AI_PICK && !r.state.reason && r.scan > 1 && r.scan < 100 && !r.film);
 CHECK(!h->mute && h->candidate && !pue_calls);
}
static void audio_return(int lost, int format) {
 reset();
 decoder_setup();
 mm_open_id = 7;
 CHECK(!ub_hook_avl_avd_open(0));
 stick_begin();
 const char *path = format==7 ? "Film.ac3" : format==4 ? "Film.dts" : format==3 ? "Film.ec3" : format==2 ? "Film.dts" : format ? "Film.ac3" : "Film.wav";
 uint32_t size = 0;
#ifdef UB_FLAC_SUITE
 if (format==7) size=two_raw_files();
 else if (format==6) {
  path="Film.mka";
  size=fixture(path,6);
 } else if (format==5) {
  path="Film.flac";
  size=fixture(path,16);
 } else
#endif
 if (format==4) {
  for (int i=0; i<900; i++) size+=xg_frame(content+size,4*(i%4));
  stick_file(path,content,size,0);
 } else if (format==3) {
  for (int i=0; i<300; i++) size += eac3(content+size,0,0,1280,3,7,1);
  stick_file(path,content,size,0);
 } else if (format==2) {
  for (int i=0; i<(lost>=40 ? 1000 : 900); i++,size+=2012) memcpy(content+size,ld_header,13);
  stick_file(path,content,size,0);
  if (lost>=40) stick_file("Next.dts",content,size,0);   /* the other raw file a scan case changes to */
 } else if (format) {
  for (int i=0; i<300; i++) size += ac3(content+size,30,0,3,1);
  stick_file(path,content,size,1);
 } else size = stick_wav(path,1920,1,1);
 stick_end();
 load(1,2);
 ub_aud_alloc_avbuf(&aud,1,1);
 struct ub_aud_host *h = &aud.host;
 h->running = AH_RUNNING;
 struct ub_aud_stock stock_test = fake;
 stock_test.select = st_select;
 aud.stock = &stock_test;
 ub_original_aud_user_event = f_pue;
 pue_rc = pue_calls = 0;
 struct ub_ai_topic t = {.h={.boot=3,.media=3,.rev=1,.pid=4,.birth=5,.load=1,.disc={1},.edition={2}},
                         .action=UB_AI_PICK,.size=size,.path=(const uint8_t *)path,.length=(uint16_t)strlen(path)};
 memcpy(aud.disc_id,"01000000000000000000000000000000",33);
 aud.edition[0] = 2;
 ub_ufs_media_put(t.volume,&tmedia);
 sha_of(content,65536,t.digest);
#ifdef UB_FLAC_SUITE
 if (format==1) { t.edit.v[4]=4; ub_bus_put32(t.edit.v,1); }
#endif
 if (lost==3) t.size++;
#ifdef UB_FLAC_SUITE
 if (lost==7) { t.route=2; t.action=UB_AI_RECALL; }   /* a recall remembered on the coded route */
 if (lost==60 || lost==61) {   /* an original remembered on a receiver, whose sync file now needs PCM; 61: remembered as PCM */
  t.route=lost==60 ? 2 : 1; t.action=UB_AI_RECALL; t.edit.v[9]=1; t.edit.map[1]=2;
  ub_bus_put32(t.edit.map+10,60000); ub_bus_put32(t.edit.map+14,2000);
 }
 if (lost==22) t.route=2;   /* a PICK's route byte is no expectation: only a RECALL's is */
#endif
 if (lost==4) t.digest[0] ^= 1;
 start(1);
 ub_ah_announce(2);
 audio_event(&aud,&t,6);
 host_sample(0,32,1,0,1,0);
 CHECK(h->ticket && !pue_calls);
#ifdef UB_FLAC_SUITE
 if (format==5 && lost==5) {
  struct ub_aud_stock slow = *aud.stock;               /* its decoder never answers */
  slow.now_ms = slow_now; aud.stock = &slow; look_ms = 1000; fault = SILENT;
  while (ub_aud_io_pass(&aud)) {}
  aud.stock = &stock_test; look_ms = 0; fault = 0;
  host_sample(50000,48,2,2250,1,0);
  CHECK(ub_ah_status(h).reason==UB_AI_LOST && !h->ticket && !pue_calls);
  goto done;
 }
#endif
 if (lost==94) { disc_wait(h,&t); goto done; }
 while (ub_aud_io_pass(&aud)) {}
#ifdef UB_FLAC_SUITE
 if (format==6) {
  host_sample(25000,32,1,0,1,0);
  CHECK(h->ticket && h->waiting.tracks.n==2 && h->choosing && !pue_calls);   /* J_CHOICE, stated */
  if (lost==30 || lost==31) {
   CHECK(report_body(h,t.h).choosing);
   t.h.rev=2; t.action=lost==30?UB_AI_CANCEL:UB_AI_NONE;
   t.state.pending=lost==30?UB_AI_NONE:UB_AI_PICK;
   audio_event(&aud,&t,6);
   host_sample(50000,48,2,2250,1,0);
   while (ub_aud_io_pass(&aud)) {}
   CHECK(!h->ticket && !h->choosing && !pue_calls && !h->reason);
   CHECK(lost==30 ? h->last_rev==2 && !ub_ah_status(h).pending : h->ack==2);
   goto done;
  }
  t.token=ub_ai_token(h->waiting.tracks.row[1]); t.h.rev=2; t.action=UB_AI_CHOOSE;
  t.pick=9;
  audio_event(&aud,&t,6);
  CHECK(h->last_rev==1);
  t.pick=1;
  audio_event(&aud,&t,6);
  CHECK(h->last_rev==2 && h->ticket && !pue_calls);
  while (ub_aud_io_pass(&aud)) {}
 }
#endif
 for (int i=1; i<=3; i++) {
  select_at = i*50000;
  host_sample(select_at,32+i*16,i+1,i*2250,1,0);
 }
 if (lost==60 || lost==61) {
  if (lost==61) CHECK(!pue_calls && ub_ah_status(h).reason==UB_AI_SETTING && !ub_ah_status(h).pending);
  else CHECK(pue_calls==1 && pue_data[0]==3 && !ub_ah_status(h).reason && h->waiting.route==1 && h->waiting.channels==6 &&
             h->waiting.objects==(UB_AI_PCM|UB_AI_AUTO_PCM|UB_AI_AUTO_FILE));
  goto done;
 }
 if (lost==7) {
  CHECK(!pue_calls && ub_ah_status(h).reason==UB_AI_SETTING && !ub_ah_status(h).pending && !aud.bind[0].plan);
  goto done;
 }
 if (lost==22) {
  CHECK(pue_calls==1 && pue_data[0]==3 && !ub_ah_status(h).reason);
  goto done;
 }
 if (lost>=3 && lost<=5) {
  CHECK(!pue_calls && ub_ah_status(h).actual==UB_AI_DISC && !ub_ah_status(h).pending);
  CHECK(ub_ah_status(h).reason==UB_AI_LOST && !aud.bind[0].plan);
  goto done;
 }
 CHECK(pue_calls==1 && pue_data[0]==3 && pue_held && h->core.a.claim);
 if (!h->core.a.claim) goto done;
 CHECK(ub_ah_status(h).active==t.h.rev && ub_ah_status(h).actual==UB_AI_UNKNOWN);
#ifdef UB_FLAC_SUITE
 if (format==5 || format==6) {
  const struct ub_aud_plan *p=aud.bind[0].plan;
  CHECK(p && p->decoded && p->coding==0x80 && p->st.priv[3]==0xc0);
 } else
#endif
 if (format==4) {
  const struct ub_aud_plan *p=aud.bind[0].plan;
  CHECK(p && p->coding==0x86 && p->ref_desc.gen==6 && p->end==900*960 && p->objects==UB_AI_DTS_HD);
  CHECK(p && p->st.sid==0xfd && p->st.ext==0x71 && p->st.ext2==0x72 && p->st.split==2012);
 } else if (format==3) {
  const struct ub_aud_plan *p = aud.bind[0].plan;
  CHECK(p && p->coding==0x84 && p->presentation==6 && p->fs==1 && p->ref_desc.gen==3 && p->fmt->desc && p->objects==UB_AI_OBJECTS_KNOWN);
  CHECK(p && p->st.sid==0xfd && p->st.ext==0x72 && !p->st.split && p->end==300*2880);
 } else if (format==2) {
  const struct ub_aud_plan *p = aud.bind[0].plan;
  CHECK(p && p->coding==0x82 && p->presentation==6 && p->fs==1 && p->ref_desc.gen==5 && !p->objects);
  CHECK(p && p->st.sid==0xfd && p->st.ext==0x71 && p->end==(lost>=40 ? 1000 : 900)*960);
 } else if (format) {
  const struct ub_aud_plan *p = aud.bind[0].plan;
  CHECK(p && p->coding==0x81 && p->presentation==6 && p->fs==1 && p->fmt->desc);
  CHECK(p && p->st.sid==0xfd && p->st.ext==0x71 && p->end==(format==7 ? RAW_TWO : 300)*2880);
 }
 start(2);
 uint32_t reader = open_r(0,0);
 CHECK(start_el(0,0));
 ub_ah_announce(3);
 host_sample(200000,96,5,9000,1,0);
 CHECK(ub_ah_status(h).actual==UB_AI_UNKNOWN);
 if (lost==93) { disc_start(h,t,0); goto done; }
 uint64_t ret;
 io_auto = 1;
 CHECK(!read_at(reader,400u*32u,32u*UB_CLIP_UNIT_BYTES,&ret));
 io_auto = 0;
 host_sample(250000,112,6,11250,1,0);
 CHECK(ub_ah_status(h).actual==UB_AI_EXTERNAL && ub_ah_status(h).active==t.h.rev);
#ifdef UB_FLAC_SUITE
 if (format==1) CHECK(ub_ah_status(h).reason==UB_AI_SETTING && aud.bind[0].plan->d90==90);
#endif
 if (lost==92) { disc_start(h,t,1); goto done; }
 if (lost==110) { lost_message(h,t); goto done; }
 if (lost>=100) { stall_flow(lost,h,t); goto done; }
 if (lost>=11) { mute_flow(lost,h,&t,reader); goto done; }
 if (lost>=8) {
  /* Leaving the confirmed external track for disc track 1: the viewer's AUDIO press (marked by the
   * hook) or a disc program's own change (no mark). */
  CHECK(!h->mark && h->external == t.h.rev);
  if (lost==8) CHECK(!viewer_change(1) && h->mark);
  start(0); ub_ah_announce(1);
  host_sample(300000,128,7,13500,1,0);
  CHECK(ub_ah_status(h).actual==UB_AI_DISC && !ub_ah_status(h).pending && !h->mark && !h->external);
  CHECK(ub_ah_status(h).reason==(lost==8 ? UB_AI_DEPARTED : UB_AI_OK));
  goto done;
 }
 host_sample(300000,112,6,11250,0,0);
 if (lost==6) {
  /* An accepted rebind: the old source ends while the newer pick waits. */
  lose(aud.bind[0].plan);
  host_sample(320000,112,6,11250,0,0);
  CHECK(h->core.a.action==AC_RESTORE && !h->core.a.claim);
  t.h.rev++;
  audio_event(&aud,&t,6);
  host_sample(340000,112,6,11250,0,0);
  CHECK(ub_ah_status(h).pending==UB_AI_PICK && ub_ah_status(h).reason==UB_AI_OK);
  goto done;
 }
 t.action = lost ? UB_AI_NONE : UB_AI_OFF;
 if (!lost) t.h.rev++;
 else if (lost==1) t.h.media = 0;
 else {
#ifdef UB_FLAC_SUITE
  if (format==5) {   /* what is asked for next is not in memory: silence, and the controller finds the track at its end */
   struct ub_aud_plan *p=aud.bind[0].plan;
   source_failure(phase-1); forget(p); io_auto=1;
   CHECK(!read_at(reader,432u*32u,32u*UB_CLIP_UNIT_BYTES,&ret) && p->res.broken && !p->failed);
   io_auto=0;
   host_sample(340000,112,6,11250,0,0);
  } else
#endif
  lose(aud.bind[0].plan);
  CHECK(aud.bind[0].plan->failed);
 }
 audio_event(&aud,&t,6);
#ifdef UB_FLAC_SUITE
 if (format==5 && lost) check_fill(reader);
#endif
 host_sample(350000,112,6,11250,0,0);
 CHECK(ub_ah_status(h).pending==UB_AI_OFF && pue_calls==1);
 ub_ac_link(&h->core,AC_DETACHED);
 CHECK(start_el(0,0));
 host_sample(10900000,112,6,11250,0,0);
 CHECK(h->core.a.id && pue_calls==1);
 for (int i=0; i<=10; i++) {
  select_at = 11000000+i*50000;
  host_sample(select_at,112+i*16,7+i/10,13500+(i/10)*22522,1,0);
 }
 CHECK(pue_calls==2 && pue_data[0]==2 && h->core.a.claim);
 if (off_mark) h->mark = aud.cur_epoch;   /* Helper's own return is no departure */
 start(1);
 l1_state = 4;
 ub_ah_announce(2);
 host_sample(11600000,320,9,40522,1,0);
 CHECK(ub_ah_status(h).actual==UB_AI_DISC && !ub_ah_status(h).pending);
 CHECK(ub_ah_status(h).reason==(lost ? UB_AI_LOST : UB_AI_OK));
 if (off_mark) CHECK(!h->mark);
done:
 aud.stock = &fake;
 ub_original_aud_user_event = NULL;
 pue_rc = 0x91000001u;
}
#ifdef UB_FLAC_SUITE
/* Recall from disc, including a raw file whose scan finishes during pause. */
static int64_t rs_at;
static uint32_t rs_first, rs_seen, rs_why, rs_f3;   /* the first select's stream and the reason then; selects applied;
                                                     * rs_f3: the title clock's record count, it stands in pause */
/* n passes (play: the title clock runs); the io worker answers between them; stock applies a select to a disc stream
 * (its START), the evidence a return needs */
static void rs_pass(int n, int play) {
 for (int i=0; i<n; i++) {
  rs_at += 50000; select_at = rs_at;
  if (play) rs_f3++;
  host_sample(rs_at,32+(uint32_t)(rs_at/3125),rs_f3,(uint32_t)(rs_at/22),play,0);
  while (!worker_stands && ub_aud_io_pass(&aud)) {}
  if (pue_calls > rs_seen) {
   if (!rs_seen) { rs_first = pue_data[0]; rs_why = ub_ah_status(&aud.host).reason; }
   rs_seen = pue_calls;
   if (pue_data[0] <= 2) { start(pue_data[0]-1); l1_state = 4; ub_ah_announce(pue_data[0]); }
  }
 }
}
static void resume_flow(int v) {
 reset();
 decoder_setup();
 mm_open_id = 7;
 CHECK(!ub_hook_avl_avd_open(0));
 stick_begin();
 /* Both the decoded FLAC and native WAV need a known place before binding. */
 const char *path = v==2 ? "Film.flac" : "Film.wav";
 uint32_t size = v==2 ? fixture(path,16) : stick_wav(path,1920,1,1);
 stick_end();
 load(1,2);
 ub_aud_alloc_avbuf(&aud,1,1);
 struct ub_aud_host *h = &aud.host;
 h->running = AH_RUNNING;
 struct ub_aud_stock stock_test = fake;
 stock_test.select = st_select;
 aud.stock = &stock_test;
 ub_original_aud_user_event = f_pue;
 pue_rc = pue_calls = 0;
 rs_at = 0; rs_first = rs_seen = rs_why = rs_f3 = 0;
 struct ub_ai_topic t = {.h={.boot=3,.media=3,.rev=1,.pid=4,.birth=5,.load=1,.disc={1},.edition={2}},
                         .action=UB_AI_RECALL,.size=size,.path=(const uint8_t *)path,.length=(uint16_t)strlen(path),
                         .route=(uint8_t)(v==2 ? 1 : 2)};
 memcpy(aud.disc_id,"01000000000000000000000000000000",33);
 aud.edition[0] = 2;
 ub_ufs_media_put(t.volume,&tmedia);
 sha_of(content,65536,t.digest);
 struct ub_ai_topic none = t;   /* engage's word without a pick: rev 0, or an ended revision */
 none.action = UB_AI_NONE; none.h.rev = 0;
 audio_event(&aud,&none,6);
 start(0); ub_ah_announce(1); rs_pass(2,1);
 audio_event(&aud,&t,6);
 rs_pass(4,0);
 if (v==2) {
  CHECK(h->core.a.id && h->core.a.action==AC_PICK && h->core.a.from.stream==1 && !pue_calls &&
        !aud.bind[0].plan && !aud.bind[1].plan && rs_f3);
  rs_pass(4,0);
 }
 if (v==15 || v==16) {
  for (int i=0; i<40 && !h->candidate; i++) rs_pass(1,0);
  CHECK(h->candidate && !pue_calls);
  pthread_mutex_lock(&aud.mtx);
  h->candidate->res.from = h->candidate->res.to = UB_RES_NONE;
  h->candidate->res.waits = 1;
  pthread_mutex_unlock(&aud.mtx);
  worker_stands = 1;
  rs_pass(10,v==15);
  CHECK(!h->core.a.bridge && h->candidate && !pue_calls && ub_ah_status(h).pending==UB_AI_PICK);
  worker_stands = 0;
  rs_pass(4,0);
  CHECK(!pue_calls && h->candidate);
 }
 rs_pass(10,1);
 CHECK(rs_seen && rs_first==3 && !rs_why);
 aud.stock = &fake;
 ub_original_aud_user_event = NULL;
 pue_rc = 0x91000001u;
}
static void reap_source(void);   /* the decoded plan's child (flac_test.c) */
static void resume_bdj_paused_clock(void) { resume_flow(2); reap_source(); }
static void scan_resumed(void) { resume_flow(15); }
static void scan_resumed_paused(void) { resume_flow(16); }
/* Replay a recorded BD-J title with Helper. The stock stub starts disc stream 1 briefly, advancing
 * the title clock. BD-J pauses and engage sends RECALL. Play follows after 54 s in pause. There is no
 * PSR restore (Proc_ResumePlay runs for HDMV titles only). The stub models the following stock
 * 1.82 and 1.85 behavior. A select while paused is taken and deferred (PSR1 written,
 * PCE pending); Play with a deferred change is a full restart that opens and starts the reserve before its getter
 * START (0xf5898, 0x1142fc); a select while playing is the live change, getter START first (0x115ebc).
 * In this sequence AUDIO during pause only opens the stock banner (no _AUDIO_CNG).
 * Cases by v: 1 normal resume, 2 stock pauses again between Helper's poll and its claim at the gate.
 * Both happen on one thread in one pass. The request never reaches stock. The pick ends in a stated
 * refusal on the disc, as for a bound origin in host_dispatch. Case 4 binds before pause, 6 loses the
 * native start, 7 follows the viewer to a new disc source before selecting. */
static uint32_t bj_def, bj_live, bj_f3, bj_x, bj_moved;
static int64_t bj_at;
static char bj_dec[256];
static uint32_t bj_pue(uint32_t id, uint32_t ev, uint32_t key, uint32_t *data) {
 uint32_t rc = f_pue(id,ev,key,data);
 if (!rc && data) {
  if (pce != 6) { bj_def = data[0]; avl(UB_BDV_AVL_PCE_PENDING); ub_ah_announce(data[0]); }   /* taken, deferred */
  else bj_live = data[0];
 }
 return rc;
}
static void bj_pass(int n, int play) {
 for (int i=0; i<n; i++) {
  bj_at += 50000; clk += 50; select_at = bj_at;
  if (play) { bj_f3++; bj_x += 2250; }
  last_log[0] = 0;
  host_sample(bj_at,32+(uint32_t)(bj_at/3125),bj_f3,bj_x,play,0);
  if (!strncmp(last_log,"audio decision=",15) && strncmp(last_log,"audio decision=NONE",19))
   snprintf(bj_dec,sizeof bj_dec,"%.200s",last_log);
  while (ub_aud_io_pass(&aud)) {}
  if (bj_live && bj_moved) {                      /* a change to disc stream 1 reaches stock first */
   bj_live = 0;
   start(0);
   avl(UB_BDV_AVL_IDLE);
   ub_ah_announce(1);
  }
  if (bj_live) {                                  /* the live change: getter START, then Loader 1's open and START */
   uint32_t s = bj_live, r = s-aud.load[aud.cur].n_d-1u;
   uint64_t ret;
   bj_live = 0;
   start(s-1);
   if (r < 2) {
    uint32_t h = open_r(r,0);
    start_el(r,0);
    l1_state = 0x10;
    avl(UB_BDV_AVL_IDLE);
    ub_ah_announce(s);
    io_auto = 1;
    CHECK(!read_at(h,1696u*32u,32u*UB_CLIP_UNIT_BYTES,&ret));
    io_auto = 0;
   } else { avl(UB_BDV_AVL_IDLE); ub_ah_announce(s); }
  }
 }
}
static void disc_to_five(void) { start(4); ub_ah_announce(5); }
static void bdj_flow(int v) {
 reset();
 decoder_setup();
 mm_open_id = 7;
 CHECK(!ub_hook_avl_avd_open(0));
 stick_begin();
 uint32_t size = stick_wav("Film.wav",1920,1,1);
 stick_end();
 load(1,7);                                       /* 00415: seven disc streams, reserves 8 and 9 */
 ub_aud_alloc_avbuf(&aud,1,1);
 struct ub_aud_host *h = &aud.host;
 h->running = AH_RUNNING;
 struct ub_aud_stock stock_test = fake;
 stock_test.select = st_select;
 aud.stock = &stock_test;
 ub_original_aud_user_event = bj_pue;
 pue_rc = pue_calls = 0;
 bj_def = bj_live = bj_f3 = 0; bj_x = 4500; bj_at = 0; bj_dec[0] = 0; select_lines = 0; native_log[0] = 0;
 bj_moved = v == 6;
 struct ub_ai_topic t = {.h={.boot=3,.media=3,.rev=1,.pid=4,.birth=5,.load=1,.disc={1},.edition={2}},
                         .action=UB_AI_RECALL,.size=size,.path=(const uint8_t *)"Film.wav",.length=8,.route=2};
 memcpy(aud.disc_id,"01000000000000000000000000000000",33);
 aud.edition[0] = 2;
 ub_ufs_media_put(t.volume,&tmedia);
 sha_of(content,65536,t.digest);
 struct ub_ai_topic none = t;
 none.action = UB_AI_NONE; none.h.rev = 0;
 audio_event(&aud,&none,6);
 start(0); ub_ah_announce(1);                     /* 849.9: stock starts disc stream 1 */
 bj_pass(2,1);                                    /* 850.255: it plays briefly: the title clock runs */
 if (v == 11 || v == 12) {
  part_counts(v == 11 ? 7 : 0,v == 11 ? 0 : 7);
  audio_event(&aud,&t,6);
  if (v == 11) {
   ub_original_aud_user_event = deferred_pue;
   for (int i=0; i<12 && !pue_calls; i++) bj_pass(1,1);
   CHECK(pue_calls == 1 && aud.att.refused && !h->core.a.claim);
   part_index = 1;
   ub_original_aud_user_event = bj_pue;
  }
  bj_pass(60,1);
  CHECK(!h->reason && !select_lines && ub_ah_status(h).pending == UB_AI_PICK);
  if (v == 12) CHECK(!h->core.a.id && !aud.bind[0].plan && !pue_calls);
  else CHECK(pue_calls == 1 && !aud.att.refused);
  part_index ^= 1;
  bj_pass(20,1);
  CHECK(select_lines == 1 && ub_ah_status(h).actual == UB_AI_EXTERNAL);
  aud.stock=&fake;
  ub_original_aud_user_event=NULL;
  pue_rc=0x91000001u;
  return;
 }
 if (v == 9 || v == 10) {
  audio_event(&aud,&t,6);
  for (int i=0; i<10 && !aud.bind[0].plan; i++) bj_pass(1,1);
  CHECK(aud.bind[0].plan && !pue_calls);
  if (v == 9) {
   struct ub_ac_effect e = ub_ac_poll(&h->core);
   CHECK(e.op == AC_SELECT);
   disc_to_five();
   CHECK(!ub_ah_dispatch(&aud,&e) && h->core.a.id && !pue_calls);
  } else gate_script = disc_to_five;
  bj_pass(20,1);
  CHECK(!gate_script && pue_calls==1 && h->core.bound[0].back==5 && ub_ah_status(h).actual==UB_AI_EXTERNAL);
  aud.stock=&fake;
  ub_original_aud_user_event=NULL;
  pue_rc=0x91000001u;
  return;
 }
 if (v == 4 || v == 7) {
  audio_event(&aud,&t,6);
  for (int i=0; i<10 && !aud.bind[0].plan; i++) bj_pass(1,1);
  CHECK(aud.bind[0].plan && !pue_calls);
  if (v == 7) { start(1); ub_ah_announce(2); }
 }
 bj_pass(2,0);                                    /* 850.26: BD-J pauses; the clock's record count stays */
 if (v != 4 && v != 7) audio_event(&aud,&t,6);    /* 850.3: engage's RECALL */
 bj_pass(6,0);
 CHECK(!pue_calls && !select_lines && (v == 4 || v == 7 || (!aud.bind[0].plan && !aud.bind[1].plan)) &&
       h->core.view.announced == (v == 7 ? 2u : 1u));
                                                  /* nothing bound or selected in pause */
 CHECK(ub_ah_status(h).pending == UB_AI_PICK && !ub_ah_status(h).reason);
 clk += 54000; bj_at += 54000000;                 /* 54 s paused */
 bj_pass(2,0);
 CHECK(!pue_calls);
 if (bj_def) {                                    /* Play with a deferred change: the full restart (0xf5898, 0x1142fc) */
  uint32_t r = bj_def-aud.load[aud.cur].n_d-1u;
  bj_def = 0;
  open_r(r,0);
  start_el(r,0);
  start(aud.load[aud.cur].n_d+r);
  avl(UB_BDV_AVL_IDLE);
 }
 if (v == 2) {                                    /* the claim sees stock paused: no select */
  gate_script = pause_at_fence;
  bj_pass(8,1);
  struct ub_ai_status r = ub_ah_status(h);
  CHECK(!gate_script && !pue_calls && !select_lines && !bj_def && r.actual == UB_AI_DISC && !r.pending &&
        r.reason == UB_AI_REFUSED);
  CHECK(!strcmp(bj_dec,"audio decision=3 action=1 attempt=1 cause=0"));
 } else if (v == 6) {
  bj_pass(8,1);
  struct ub_ai_status r = ub_ah_status(h);
  CHECK(pue_calls == 1 && select_lines == 1 && !strcmp(native_log,"audio native attempt=1 outcome=3 reason=0 announced=1"));
  CHECK(r.actual == UB_AI_DISC && !r.pending && !strcmp(bj_dec,"audio decision=3 action=1 attempt=1 cause=0"));
 } else {
  bj_pass(8,1);                                    /* 904.5: Play */
  CHECK(pue_calls == 1 && pue_data[0] == 8 && select_lines == 1);
  CHECK(!strcmp(select_log,v == 7 ? "audio select stream=8 attempt=1 from=2 binding=0 play=1"
                                   : "audio select stream=8 attempt=1 from=1 binding=0 play=1"));
  CHECK(!strcmp(native_log,"audio native attempt=1 outcome=1 reason=0 announced=8"));
  if (strcmp(bj_dec,"audio decision=1 action=1 attempt=1 cause=0")) {   /* expect a successful selection */
   fprintf(stderr,"bdj_flow %d: %s%c",v,bj_dec,10);
   CHECK(0);
  }
  struct ub_ai_status s = ub_ah_status(h);
  CHECK(s.actual == UB_AI_EXTERNAL && !s.pending && !s.reason);

 }
 aud.stock = &fake;
 ub_original_aud_user_event = NULL;
 pue_rc = 0x91000001u;
}
static void pick_waits(void) { bdj_flow(11); }
static void wait_intro(void) { bdj_flow(12); }
static void disc_before_dispatch(void) { bdj_flow(9); }
static void disc_before_claim(void) { bdj_flow(10); }
static void resume_bdj_run4_replay(void) { bdj_flow(1); }
static void resume_bdj_paused_at_claim(void) { bdj_flow(2); }
static void resume_bdj_bound_then_paused(void) { bdj_flow(4); }
static void resume_bdj_program_during_switch(void) { bdj_flow(6); }
static void resume_bdj_viewer_audio_preparing(void) { bdj_flow(7); }
#endif
static void wav_paused_off(void) { audio_return(0,0); }
static void wav_source_lost(void) { audio_return(1,0); }
static void wav_rebind_status(void) { audio_return(6,0); }
static void audio_departure(void) { audio_return(8,0); }
static void program_departure(void) { audio_return(9,0); }
static void helper_return(void) { off_mark = 1; audio_return(0,0); off_mark = 0; }
static void mute_change(void) { audio_return(11,0); }
static void silent_replace(void) { audio_return(56,2); }
static void silent_loss(void) { audio_return(57,2); }
static void scan_newer(void) { audio_return(42,2); }
static void scan_child_index(void) { audio_return(50,2); }
static void scan_disc_jump(void) { audio_return(48,2); }
#ifdef UB_FLAC_SUITE
static void scan_real_child(void) {
 if (!getenv("UB820_AUDIO_CORPUS")) { printf("scan_real_child skipped: set UB820_AUDIO_CORPUS\n"); return; }
 audio_return(53,7); reap_source();
}
#endif
#ifdef UB_FLAC_SUITE
/* PCM that Helper chose for the original is the remembered original; a remembered PCM is another route. */
static void recall_auto_pcm(void) {
 if (!getenv("UB820_AUDIO_CORPUS")) { printf("recall_auto_pcm skipped: set UB820_AUDIO_CORPUS\n"); return; }
 audio_return(60,7); reap_source(); audio_return(61,7); reap_source();
}
#endif
static void keep_sounds(void) { audio_return(70,2); }
static void keep_fails(void) { audio_return(72,2); }
static void keep_audio(void) { audio_return(73,2); }
static void keep_audio_early(void) { audio_return(71,2); }
static void keep_off(void) { audio_return(74,2); }
static void keep_newer(void) { audio_return(76,2); audio_return(77,2); }
static void keep_refused(void) { audio_return(78,2); audio_return(79,2); }
static void keep_cancel(void) { audio_return(82,2); }
static void keep_late(void) { for (int v=86; v<=88; v++) audio_return(v,2); audio_return(83,2); audio_return(90,2); }
static void keep_refused_yellow(void) { audio_return(89,2); audio_return(91,2); }
static void stall_restart(void) { audio_return(100,2); audio_return(106,2); }
static void stall_never_sounded(void) { audio_return(107,2); audio_return(108,2); }
static void stall_no_engage(void) { audio_return(101,2); audio_return(102,2); }
static void stall_other_pick(void) { audio_return(103,2); audio_return(105,2); }
static void keep_lost_message(void) { audio_return(110,2); }
static void stall_lost_stick(void) { audio_return(104,2); audio_return(109,2); }
static void keep_disc_start(void) { audio_return(92,2); audio_return(93,2); }
static void keep_disc_wait(void) { audio_return(94,2); }
static void keep_silent(void) { audio_return(84,2); }
static void film_paused(void) { audio_return(85,2); }
static void keep_stick(void) { audio_return(80,2); }
#ifdef UB_FLAC_SUITE
static void keep_real_child(void) { if (!getenv("UB820_AUDIO_CORPUS")) { printf("keep_real_child skipped: set UB820_AUDIO_CORPUS\n"); return; } audio_return(62,7); reap_source(); }
static void keep_real_ends(void) { if (!getenv("UB820_AUDIO_CORPUS")) { printf("keep_real_ends skipped: set UB820_AUDIO_CORPUS\n"); return; } audio_return(63,7); reap_source(); }
#endif
static void scan_audio_settled(void) { audio_return(51,2); }
static void scan_audio_in_select(void) { audio_return(52,2); }
static void scan_stock_leaves(void) { audio_return(54,2); audio_return(55,2); }
static void ended_change_not_pending(void) { audio_return(12,0); }
static void off_in_flight_keeps_pick(void) { audio_return(24,0); }
static void second_change_before_start(void) { audio_return(25,0); }
static void mute_ends_with_restore(void) { audio_return(26,0); }
static void media_gone_before_offer(void) { audio_return(27,0); }
static void mute_scope_retire(void) { audio_return(13,0); }
static void off_during_pending(void) { audio_return(14,0); audio_return(29,0); }
static void audio_departure_during_mute(void) { audio_return(15,0); }
static void mute_superseded_pick(void) { audio_return(16,0); }
static void mute_deadline(void) { audio_return(17,0); audio_return(31,0); audio_return(32,0); }
static void mute_selection_off(void) { audio_return(18,0); }
static void mute_second_change(void) { audio_return(20,0); audio_return(21,0); }
static void wav_read_error(void) { audio_return(2,0); }
static void wav_bad_size(void) { audio_return(3,0); }
static void wav_bad_digest(void) { audio_return(4,0); }
static void xg_return(void) { audio_return(0,4); audio_return(1,4); audio_return(2,4); }
static void ec3_return(void) { audio_return(0,3); audio_return(1,3); audio_return(2,3); }
static void dts_return(void) { audio_return(0,2); audio_return(1,2); audio_return(2,2); }
static void ac3_paused_off(void) { audio_return(0,1); }
static void ac3_read_error(void) { audio_return(2,1); }

static void host_run_a(void) {
 FILE *file = host_trace ? fopen(host_trace,"r") : NULL;
 CHECK(file);
 if (!file) return;
 unsigned healthy = 0, stalled = 0;
 for (int w=0; w<14; w++) {
  char name[8];
  int part, play, n;
  if (fscanf(file,"%7s%d%d%d",name,&part,&play,&n) != 4 || n <= 0 || n > 5000) { CHECK(0); break; }
  struct ub_aud_host *h = host_playing();
  long long clock = 0;
  unsigned tick = 0, title = 0;
  for (int i=0; i<n; i++) {
   long long at, pts, tm;
   if (fscanf(file,"%lld%lld%lld",&at,&pts,&tm) != 3) { CHECK(0); break; }
   if (play && pts < 0) { clock = 0; continue; }
   /* Use the recorded title position in place of the missing title clock samples. */
   if (tm >= 0 && (!clock || at-clock >= 1000000)) { clock = at; title = tm; tick++; }
   host_sample(at,(uint32_t)pts,tick,title,play,0);
  }
  CHECK(tick >= 2 && !sels && !gate_enters);
  /* L4–L6 are the starved legs. L1C and L1A include healthy playback and pause. */
  CHECK(!!h->core.silent == (name[1] >= '4'));
  if (h->core.silent) stalled++; else healthy++;
 }
 CHECK(healthy == 8 && stalled == 6);
 printf("Run A wired: %u healthy or paused, %u stalled, 14 windows (tm surrogate)\n",healthy,stalled);
 fclose(file);
}
