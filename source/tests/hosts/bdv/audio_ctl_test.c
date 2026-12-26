/* Replay the serialized owner, without a clock, locks or a player. */
#define UB_CASE_TEST "audio_ctl_test"
#include "tests/ub_test_case.h"
#include "hosts/bdv/audio_ctl.h"

static int failures;
#define CHECK(test) do { if (!(test)) { printf("FAIL audio_ctl_test: case %s: line %d: %s\n", \
 ub_case_now,__LINE__,#test); failures++; if (getenv("UB820_TEST_FAILFAST")) exit(1); } } while (0)
#define SEC INT64_C(1000000)
static struct ub_ac c;
static struct ub_ac_view view;
static struct ub_ac_load load;
static const char *trace;

static void tick(int64_t now) {
 view.now = now;
 ub_ac_observe(&c,&view);
}
static void advance(int64_t us) { tick(view.now+us); }
static void disc(void) {
 view = (struct ub_ac_view){.epoch=load.epoch,.mm=load.mm,.announced=1,.last=1,.start=1,
                            .gate=1,.play=1,.clock_valid=1,.idle=1,.serving=1};
 tick(c.view.now);
 ub_ac_getter(&c,load.epoch,1,0,1);
}
static void setup(void) {
 c = (struct ub_ac){0};
 load = (struct ub_ac_load){.h={.boot=11,.media=17,.pid=41,.birth=33,.load=1,.disc={1},.edition={2}},
                           .engage_birth=42,.epoch=1,.mm=4,.discs=8};
 CHECK(ub_ac_load(&c,&load));
 disc();
}

static void offer(enum ub_ac_action action) {
 CHECK(ub_ac_offer(&c,action,1,++c.revision));
}
static struct ub_ac_effect expect(enum ub_ac_op op) {
 struct ub_ac_effect e = ub_ac_poll(&c);
 if (e.op != op) printf("wanted %d got %d stage %d outcome %d now %lld\n",op,e.op,c.a.stage,
                        c.terminal.outcome,(long long)view.now);
 CHECK(e.op == op);
 return e;
}
static struct ub_ac_receipt take(enum ub_ac_outcome verdict) {
 struct ub_ac_receipt r = {0};
 CHECK(ub_ac_take(&c,&r) && r.outcome == verdict);
 return r;
}
static void dispatch(void) {
 struct ub_ac_effect e = expect(AC_SELECT);
 CHECK(ub_ac_claim(&c,&e.grant,&c.life,view.now,1));
}

static void playing(int unused) {
 (void)unused;
 c.bound[0] = (struct ub_ac_plan){.binding=1,.back=1,.eligible=1,.revision=1,.end=900000};
 view.start = 2;
 view.last = view.announced = 9;
 tick(view.now);
 ub_ac_getter(&c,load.epoch,9,1,2);
 struct ub_ac_life life = {load.epoch,4,9,1,2,1,1,1,1};
 ub_ac_start(&c,&life,0,1);
 CHECK(c.life.binding == 1);
}
static void sample(int64_t t, uint32_t pts, uint32_t seq, uint32_t title) {
 tick(t);
 struct ub_ac_sample s = {.life=c.life,.at=t,.pts=pts,.record=seq,.title=title,.play=view.play,.valid=1};
 ub_ac_sample(&c,&s);
}
static void steady(void) {
 for (int i = 0; i <= 20; i++) sample(3500000+i*50000,16+i*16,1+i/20,(i/20)*45000);
}
static void flat(int n) {
 for (int i = 0; i <= n; i++) sample(3500000+i*50000,16,1+i/20,(i/20)*45000);
}
/* The controller's key word as audio_host.c publishes it for this live load. */
static uint64_t word(void) {
 return c.live ? (uint64_t)load.mm<<32 | load.discs<<8 | (c.silent ? 2u : 0u) | 1u : 0;
}
static enum ub_ac_key key(uint32_t stream) {
 return ub_ac_key(word(),load.mm,0x10,1,stream,view.announced,10);
}

static void end_no_next_copy(void) {
 setup(); playing(1);
 c.bound[0].end=899999;
 view.x = 899999; tick(0); expect(AC_NONE); CHECK(c.a.action == AC_END);
 for (int i = 1; i < 54; i++) { advance(100000); expect(AC_NONE); CHECK(c.a.id); }
 advance(100000); expect(AC_NONE);
 CHECK(c.a.id && !c.silent && !c.terminal.outcome);
 setup(); playing(0); view.wedged = 1; tick(0); offer(AC_OFF);
 expect(AC_NONE); take(AC_WEDGED);
}

static void expired_at_mmex(void) {
 for (int i = 0; i < 3; i++) {
  setup(); playing(0); steady(); offer(AC_OFF);
  expect(AC_NONE);
  sample(4550000,400,2,45000);
  struct ub_ac_effect e = expect(AC_SELECT);
  CHECK(!ub_ac_claim(&c,&e.grant,&c.life,view.now,0));
  int64_t now = view.now+249999+i;
  int ok = ub_ac_claim(&c,&e.grant,&c.life,now,1);
  CHECK(ok == (i <= 1));
  CHECK(!ub_ac_claim(&c,&e.grant,&c.life,now,1));
 }
 setup(); playing(0); steady(); offer(AC_OFF);
 sample(4550000,400,2,45000);
 struct ub_ac_effect e = expect(AC_SELECT);
 tick(view.now);
 CHECK(!ub_ac_claim(&c,&e.grant,&c.life,view.now,1));
 e = expect(AC_SELECT);
 ub_ac_getter(&c,1,9,1,view.start);
 CHECK(!ub_ac_claim(&c,&e.grant,&c.life,view.now,1));
}

static void gate_interleavings(void) {
 for (int action = AC_OFF; action <= AC_RESTORE; action++) {
  setup(); playing(0); steady();
  if (action == AC_OFF) offer(AC_OFF);
  if (action == AC_END) { view.x = 900000; tick(view.now); }
  if (action == AC_RESTORE) ub_ac_failure(&c,1,1,AC_SOURCE);
  expect(AC_NONE);
  sample(4550000,400,2,45000);
  struct ub_ac_effect e = expect(AC_SELECT);
  for (int k = 0; k < 9; k++) {
   struct ub_ac_life changed = c.life;
   switch (k) {
   case 0: changed.epoch++; break;
   case 1: changed.mm++; break;
   case 2: changed.stream++; break;
   case 3: changed.binding++; break;
   case 4: changed.start++; break;
   case 5: changed.serving++; break;
   case 6: changed.allocation++; break;
   case 7: changed.gate++; break;
   case 8: changed.observation++; break;
   }
   CHECK(!ub_ac_claim(&c,&e.grant,&changed,view.now,1));
  }
  struct ub_ac_grant stale = e.grant;
  stale.revision++; CHECK(!ub_ac_claim(&c,&stale,&c.life,view.now,1));
  stale = e.grant; stale.binding++; CHECK(!ub_ac_claim(&c,&stale,&c.life,view.now,1));
  CHECK(ub_ac_claim(&c,&e.grant,&c.life,view.now,1));
 }
}

static void old_reader_after_reload(void) {
 setup(); playing(0); steady();
 struct ub_ac_life old = c.life;
 struct ub_ac_view stale = view;
 load.epoch++; load.h.load++;
 CHECK(ub_ac_load(&c,&load));
 disc(); playing(0);
 stale.now++; ub_ac_observe(&c,&stale); CHECK(c.view.epoch == load.epoch);
 struct ub_ac_sample s = {.life=old,.at=view.now,.pts=800,.valid=1,.play=1,.record=3,.copied=1};
 ub_ac_sample(&c,&s);
 ub_ac_failure(&c,old.epoch,old.binding,AC_DAMAGE);
 CHECK(!c.progress.copies && !c.progress.moves && !c.bound[0].cause && !c.silent);
}
static void report_exactly_once(void) {
 setup(); playing(0);
 ub_ac_failure(&c,1,1,AC_SOURCE); ub_ac_failure(&c,1,1,AC_DAMAGE);
 flat(60);
 CHECK(c.silent && c.bound[0].cause == AC_SOURCE);
 CHECK(key(1) == AC_MARK && key(9) == AC_FORWARD && key(0) == AC_FORWARD && key(10) == AC_STEP);   /* as without a stall */
 CHECK(ub_ac_key(word(),5,0x10,1,1,9,10) == AC_FORWARD && ub_ac_key(word(),4,0x10,0,1,9,10) == AC_FORWARD);
 CHECK(ub_ac_key(word(),4,0x11,1,1,9,10) == AC_FORWARD);
 ub_ac_restart(&c,2,1);
 for (int i = 0; i < 3; i++) {
  advance(50000);
  struct ub_ac_sample s = {.life=c.life,.at=view.now,.pts=640+i*16,.play=1,.valid=1,.copied=1,.record=9};
  ub_ac_sample(&c,&s);
 }
 CHECK(c.progress.copies == 3 && key(1) == AC_MARK);
 load.epoch++; load.h.load++;
 CHECK(ub_ac_load(&c,&load));
 struct ub_ac_receipt r = take(AC_STALLED);
 CHECK(r.epoch == 1 && r.binding == 1 && r.cause == AC_SOURCE && !ub_ac_take(&c,&r));
 CHECK(!c.silent && key(1) == AC_MARK);
}

static void cue_hold(void) {
 setup(); playing(0); steady();
 CHECK(!ub_ac_normal_rate(22523,367000) && !ub_ac_normal_rate(22522,380000));
 CHECK(ub_ac_normal_rate(54000,1000000) && !ub_ac_normal_rate(54000,999999));
 uint32_t seq=2, title=45000;
 for (int i=0; i<10; i++) {
  for (int j=0; j<7; j++) sample(view.now+50000,336,seq,title);
  title += 22522+(i&1);
  sample(view.now+25000,336,++seq,title);
 }
 CHECK(!c.silent && !c.progress.confirmed && key(1)==AC_MARK);
 for (int i=0; i<46; i++) sample(view.now+50000,336,seq,title);
 sample(view.now+50000,336,++seq,title+=22522);
 for (int pass=0; pass<3; pass++) {
  for (int j=0; j<9; j++) sample(view.now+50000,336+16*pass,seq,title);
  sample(view.now+50000,352+16*pass,++seq,title+=22522);
  CHECK(c.progress.confirmed == (pass==2));
  if (!pass) sample(view.now+250001,352,++seq,title+=22522);
 }
 CHECK(!c.progress.arm);   /* it had sounded: the end of fast play gives no new grace */
}

static void paused_return(void) {
 for (int cause=0; cause<2; cause++) {
  setup(); playing(0); steady();
  view.play=0; advance(50000);
  if (cause) ub_ac_failure(&c,1,1,AC_SOURCE);
  else offer(AC_OFF);
  expect(AC_NONE);
  uint32_t id=c.a.id;
  advance(10550000); expect(AC_NONE);
  CHECK(id && id==c.a.id && !c.terminal.outcome);
  ub_ac_link(&c,AC_DETACHED);
  c.load.h.media = 18; /* attachment turnover is delivered by the host */
  view.seek=1; advance(50000); view.seek=0;
  ub_ac_restart(&c,2,1);
  expect(AC_NONE);
  CHECK(id==c.a.id && !c.terminal.outcome);
  view.play=1;
  for (int j=0; j<=10; j++)
   sample(view.now+50000,6120704+j*16,10+j/10,45000+(j/10)*22522);
  CHECK(!c.progress.arm && !c.progress.flat_ticks);
  dispatch();
 }
 setup(); offer(AC_OFF); expect(AC_NONE);
 CHECK(take(AC_OK).action==AC_OFF);
}

static void threshold_edges(void) {
 setup(); playing(0); flat(59);
 CHECK(!c.silent && key(1) == AC_MARK);
 sample(6500000,31,4,135000); CHECK(c.silent && !c.bound[0].cause);   /* the host decides what follows */
 setup(); playing(0); flat(20);
 CHECK(!c.silent && c.progress.flat_ticks == 45000);
 sample(4550000,32,2,45000); CHECK(!c.progress.flat_ticks && !c.progress.flat_us);
 sample(4800001,48,2,45000); CHECK(!c.progress.signal && !c.progress.confirmed);
 setup(); playing(0); steady(); offer(AC_OFF);
 sample(4550000,400,2,45000); expect(AC_SELECT);
 struct ub_ac_sample missing = {.at=view.now,.life=c.life,.play=1};
 ub_ac_sample(&c,&missing);
 CHECK(!c.progress.signal && !c.silent && key(9) == AC_FORWARD);
 expect(AC_NONE);
 setup(); playing(0); steady(); offer(AC_OFF);
 for (int i = 1; i <= 40; i++) sample(4500000+i*50000,336+i*16,2,45000);
 struct ub_ac_effect e = expect(AC_SELECT);
 struct ub_ac edge = c;
 CHECK(!ub_ac_claim(&c,&e.grant,&c.life,view.now+1,1));
 CHECK(ub_ac_claim(&edge,&e.grant,&edge.life,view.now,1));
}

static void backstop(void) {
 /* Isolate the independent wall limit by seeding its already-confirmed debt.
  * At normal rates the title limit would otherwise fire first. */
 for (int i = 0; i < 2; i++) {
  setup(); playing(0); flat(19);
  c.progress.flat_us = 6999000 + i*1000;
  sample(4500000,16,2,36000);
  CHECK(!!c.silent == i);
 }
}

static void format_change_restart(void) {
 setup(); playing(0);
 sample(3450000,16,7,45000); sample(3500000,16,7,45000);
 CHECK(c.progress.baseline && !c.progress.confirmed);
 sample(3550000,16,8,49500);
 CHECK(c.progress.baseline && c.progress.clock_at == 3550000);
 setup(); playing(0); flat(40);
 ub_ac_restart(&c,2,1);
 CHECK(!c.progress.flat_us && !c.progress.signal);
 for (int i = 0; i <= 130; i++) {
  sample(5500000+i*50000,16,1+i/10,(i/10)*22500);
  if (i < 70) CHECK(!c.progress.flat_ticks);
  CHECK(!!c.silent == (i == 130));
 }
}

/* The input holds all windows in order. Each post-skip window is a separate
 * run, never an assumption that a seek can clear a latched episode. */
static void replay(int mode) {
 FILE *f = fopen(trace,"r");
 CHECK(f != NULL);
 if (!f) return;
 static struct { int64_t t, pts, tm; } rows[5000];
 unsigned windows = 0, grants = 0, trips = 0;
 for (int w = 0; w < 14; w++) {
  char name[8]; int part, play, n;
  if (fscanf(f,"%7s%d%d%d",name,&part,&play,&n) != 4 || n <= 0 || n > 5000) { failures++; break; }
  for (int i = 0; i < n; i++) {
   long long t, pts, tm;
   CHECK(fscanf(f,"%lld%lld%lld",&t,&pts,&tm) == 3);
   rows[i].t = t; rows[i].pts = pts; rows[i].tm = tm;
  }
  int bad = name[1] >= '4';
  if ((mode == 0 && (bad || !play)) || (mode == 1 && !bad) || (mode == 2 && play) ||
      (mode == 3 && (bad || part != 3))) continue;
  for (int spacing = 0; spacing <= 50000; spacing += 50000) {
   setup(); playing(0);
   int records = 0, queued = 0, sent = 0, first = 1;
   int64_t last = 0, clock = 0;
   uint32_t title = 0;
   view.play = play;
   for (int i = 0; i < n; i++) {
    int64_t now = rows[i].t;
    if (play && rows[i].pts < 0) { first = 1; last = clock = 0; continue; }
    if (last && now-last < spacing) continue;
    if (first) {
     tick(now); ub_ac_restart(&c,1,1);
     first = 0; clock = 0;
    } else if (now-last > 250000) clock = 0; /* rebaseline the next fresh record */
    last = now;
    if (rows[i].tm >= 0 && (!clock || now-clock >= SEC)) { clock = now; title = rows[i].tm; records++; }
    if (mode == 0 && !strcmp(name,"L1A") && part == 3 && !queued && now >= 494*SEC) {
     tick(now); offer(AC_OFF); queued = 1;
    }
    sample(now,(uint32_t)rows[i].pts,records,title);
    if (queued && !sent) {
     struct ub_ac_effect e = ub_ac_poll(&c);
     if (e.op == AC_SELECT) { CHECK(ub_ac_claim(&c,&e.grant,&c.life,now,1)); sent = 1; grants++; }
    }
   }
   CHECK(records >= 2 && last);
   if (bad) {
    CHECK(c.silent && take(AC_STALLED).epoch == 1);
    struct ub_ac_receipt r;
    CHECK(!ub_ac_take(&c,&r));
    offer(AC_OFF); (void)ub_ac_poll(&c); CHECK(c.a.id && !ub_ac_take(&c,&r));   /* the way out is open */
    if (c.silent) trips++;
   } else CHECK(!c.silent && (!queued || sent));
   windows++;
  }
 }
 CHECK(fgetc(f) == '\n' && fgetc(f) == EOF);
 fclose(f);
 CHECK(windows == (mode < 2 ? 12u : 4u) && grants == (mode == 0 ? 2u : 0u) && trips == (mode == 1 ? 12u : 0u));
 printf("Run A %s windows=%u trips=%u grants=%u\n",ub_case_now,windows,trips,grants);
}
static void healthy_ac3_tail(void) { replay(0); }
static void run_a_starved_legs(void) { replay(1); }
static void pause_no_stall(void) {
 replay(2);
 for (int i = 0; i < 5; i++) {
  setup(); playing(0); view.play = i != 0;
  unsigned rate[] = {45000,0,90000,11250,45000};
  for (int j = 0; j < 220; j++)
   sample(3500000+j*50000,640,i == 4 ? 1 : 1+j/20,(j/20)*rate[i]);
  CHECK(!c.silent && key(1) == AC_MARK);   /* forwarded, leaving the reserve */
 }
}

static void seek_restart_no_stall(void) {
 replay(3);
 setup(); playing(0); flat(40);
 struct ub_ac_life old = c.life;
 view.seek = 1; advance(1); view.seek = 0;
 CHECK(!c.progress.flat_ticks && !c.progress.flat_us);
 struct ub_ac_sample s = {.life=old,.at=view.now,.play=1,.valid=1,.record=4,.pts=640,.copied=1};
 ub_ac_sample(&c,&s); CHECK(!c.progress.copies);
 for (int i = 0; i <= 20; i++) sample(9100000+i*50000,0xfffffff0u,11,0xffffff00u);
 sample(10150000,16,12,0xffffff00u+45000u);
 CHECK(c.progress.signal && c.progress.confirmed);
 sample(10200000,0xff000000,13,5);
 CHECK(!c.progress.signal && !c.silent);
}
static void stall_once_while_flat(void) {
 setup(); playing(0); flat(60);
 take(AC_STALLED);
 for (int i = 61; i <= 200; i++) {
  sample(3500000+i*50000,16,1+i/20,(i/20)*45000);
  (void)ub_ac_poll(&c);
  struct ub_ac_receipt r;
  CHECK(!ub_ac_take(&c,&r));
 }
}

/* The stall belongs to the track that stalled: the disc's start ends it, and so does a new start of the same track. */
static void stall_ends_with_track(void) {
 setup(); playing(0); flat(60); take(AC_STALLED);
 ub_ac_getter(&c,1,2,0,3);
 view.last = view.announced = 2; view.start = 3; tick(view.now);
 CHECK(!c.silent && key(1) == AC_FORWARD && key(3) == AC_FORWARD);
 setup(); playing(0); flat(60); take(AC_STALLED);
 struct ub_ac_life again = c.life;
 again.serving++; ub_ac_start(&c,&again,0,1);
 CHECK(!c.silent && c.progress.arm == view.now+3500000);
}
/* After a stall the select really goes out, without a movement of the audio to wait for, but only at confirmed normal
 * speed. A stall is charged once for each start. */
static void stall_way_out(void) {
 for (int v = 0; v < 3; v++) {
  setup(); playing(0); flat(60); take(AC_STALLED);
  ub_ac_failure(&c,1,1,AC_STALL); ub_ac_link(&c,AC_GONE);  /* the disc, also when engage is gone */
  if (v == 1) { view.play = 0; advance(50000); }
  if (v == 2) sample(view.now+50000,16,9,1000000);        /* the film runs fast */
  struct ub_ac_effect e = ub_ac_poll(&c);
  CHECK(c.a.action == AC_RESTORE && (e.op == AC_SELECT) == !v);
  if (!v) CHECK(e.stream == c.bound[0].back && ub_ac_claim(&c,&e.grant,&c.life,view.now,1));
 }
}
/* Audio that moved and died with a hiccup of the film's clock, half a second in 0.32 s: 3.0 s of film, not a second grace.
 * One that never moved has the full grace after it. */
static void grace_ends_with_sound(void) {
 for (int moved = 0; moved < 2; moved++) {
  setup(); playing(0);
  uint32_t pts = 16, seq = 1, title = 0; int64_t t = 50000, dead = 0;
  for (int i = 0; i < 20; i++, t += 50000) { if (moved) pts += 16; if (!(i%10)) { seq++; title += 22500; } sample(t,pts,seq,title); }
  dead = t;
  for (int i = 0; i < 7; i++, t += 50000) sample(t,pts,seq,title);
  sample(t,pts,++seq,title += 22522);
  for (int i = 1; i < 400 && !c.silent; i++) { t += 50000; if (!(i%10)) { seq++; title += 22500; } sample(t,pts,seq,title); }
  int64_t took = t-dead;
  CHECK(c.silent && (moved ? took < 5200000 : took > 6500000));
 }
}
/* Stock dropped the change to the disc: its number is current there, and still no disc plays, so no Off is done. */
static void refused_is_no_disc(void) {
 for (int refused = 0; refused < 2; refused++) {
  setup(); playing(0); steady(); offer(AC_OFF);
  uint32_t disc_stream = c.a.stream;
  ub_ac_getter(&c,1,disc_stream,0,3);
  view.last = view.announced = disc_stream; view.start = 3; view.refused = (uint8_t)refused; tick(view.now);
  (void)ub_ac_poll(&c);
  CHECK((c.terminal.outcome == AC_OK) == !refused);
 }
 view.refused = 0;
}

static void trick_samples(int count) {
 setup(); playing(0);
 for (int i = 0; i < count; i++) {
  tick(3500000+i*50000);
  struct ub_ac_sample s = {.life=c.life,.at=view.now,.pts=16,.record=1+i/20,.title=(i/20)*45000,
                           .play=1,.valid=1,.trick=1};
  ub_ac_sample(&c,&s);
 }
}
static void trick_excluded(void) {
 trick_samples(141);
 CHECK(!c.silent && !c.progress.confirmed);
}

/* With one title clock record per second, the first fresh record after 3.5 s
 * arrives at 4 s. Three complete flat intervals then end at 7 s. */
static void flat_after_resume(int64_t at) {
 for (int i = 0; i <= 140; i++) {
  sample(at+i*50000,16,10+i/20,(10+i/20)*45000);
  if (c.silent) {
   CHECK(i == 140);
   break;
  }
 }
 CHECK(c.silent && c.progress.arm == at+3500000);
}
static void seek_grace(void) {
 setup(); playing(0); steady();
 view.seek = 1; advance(50000); view.seek = 0;
 flat_after_resume(view.now);
}
static void rebaseline_new_record(void) {
 setup(); playing(0); steady();
 sample(4800000,352,2,45000);
 CHECK(!c.progress.baseline && !c.progress.signal);
 sample(4850000,368,3,90000);
 CHECK(c.progress.baseline && c.progress.clock_at == 4850000 && !c.progress.confirmed);
}
static void trick_exit(void) {
 for (int hole = 0; hole <= 1; hole++) {
  trick_samples(60);
  if (hole) {
   advance(50000);
   ub_ac_sample(&c,&(struct ub_ac_sample){.life=c.life,.at=view.now});
  }
  for (int j=0; j<40; j++) sample(view.now+50000,16,8+j/20,(8+j/20)*45000);
  CHECK(c.progress.in_trick && !c.progress.confirmed);
  flat_after_resume(view.now+50000);
 }
}
static void sampled_resume(void) {
 setup(); playing(0); steady();
 /* Sampled pause between two observations whose play bit stays high. */
 advance(50000);
 ub_ac_sample(&c,&(struct ub_ac_sample){.life=c.life,.at=view.now,.valid=1});
 flat_after_resume(view.now+50000);
}

static void hole_rebaselines(void) {
 setup(); playing(0); steady();
 struct ub_ac_sample missing = {.at=view.now,.life=c.life};
 ub_ac_sample(&c,&missing);
 sample(4550000,352,3,47250);
 CHECK(c.progress.baseline && !c.progress.signal && !c.progress.confirmed);
 setup(); playing(0); steady();
 sample(4800000,640,3,90000);
 CHECK(c.progress.baseline && !c.progress.signal && !c.progress.confirmed);
 for (int i = 1; i <= 60; i++) sample(4800000+i*50000,640,3+i/20,90000+(i/20)*45000);
 CHECK(c.silent);
 setup(); playing(0); steady();
 for (int i = 1; i <= 41; i++) sample(4500000+i*50000,336+i*16,2,45000);
 CHECK(!c.progress.signal && !c.progress.confirmed);
 setup(); playing(0); steady(); sample(4550000,90352,2,45000);
 CHECK(!c.progress.signal);
 setup(); playing(0); steady(); advance(250001);
 CHECK(!c.progress.signal && !c.progress.confirmed);
 setup(); playing(0); steady(); view.announced = 0; advance(1);
 view.announced = 9; sample(4600000,352,3,49500);
 CHECK(c.progress.baseline && !c.progress.signal);
 setup(); playing(0); steady(); view.clock_valid = 0; advance(1);
 view.clock_valid = 1; sample(4600000,352,3,49500);
 CHECK(c.progress.baseline && !c.progress.signal);
 setup(); playing(0); steady(); sample(4550000,352,3,45000);
 sample(4600000,368,4,49500);
 CHECK(c.progress.baseline && !c.progress.signal);
 setup(); playing(0); steady(); view.play = 0; advance(1);
 view.play = 1; sample(4600000,352,3,49500);
 CHECK(c.progress.baseline && !c.progress.confirmed && c.progress.arm == 8100000);
}

static void departure_outcomes(void) {
 setup(); playing(0); flat(40); offer(AC_OFF);
 for (int i = 41; i <= 60; i++) sample(3500000+i*50000,16,1+i/20,(i/20)*45000);
 take(AC_STALLED);
 CHECK(c.a.id && c.a.action == AC_OFF && !c.terminal.outcome);   /* what was on the way goes on */
 setup(); playing(0); steady(); offer(AC_OFF);
 view.seek = 1; advance(1);
 expect(AC_NONE); CHECK(c.a.id && c.a.from.observation == c.life.observation);
}

static void motion_inside_interval(void) {
 setup(); playing(0); flat(20);
 /* Motion early in a title clock interval cancels its entire charge, even if the
  * last two APTS samples happen to agree at the next title record. */
 for (int i = 21; i <= 80; i++) sample(3500000+i*50000,32,1+i/20,(i/20)*45000);
 CHECK(!c.silent && c.progress.flat_ticks == 90000 && c.progress.flat_us == 2*SEC);
}

/* A pick on its way to the disc lands on a disc stream only: no stream known yet is none. */
static void land_needs_disc(void) {
 setup(); offer(AC_PICK);
 c.a.stage = AC_SELECT; c.a.bridge = 1;
 c.life.stream = 0; CHECK(!ub_ac_land(&c) && c.a.bridge);
 c.life.stream = load.discs+1; CHECK(!ub_ac_land(&c) && c.a.bridge);
 c.life.stream = 1; CHECK(ub_ac_land(&c) && !c.a.bridge && c.a.stage == AC_POSITION);
}
int main(int argc, char **argv) {
 if (argc != 2) return 2;
 trace = argv[1];

 UB_CASE(0,land_needs_disc); UB_CASE(0,gate_interleavings); UB_CASE(0,expired_at_mmex); UB_CASE(0,old_reader_after_reload);
 UB_CASE(0,report_exactly_once); UB_CASE(0,threshold_edges); UB_CASE(0,backstop);
 UB_CASE(0,cue_hold); UB_CASE(0,paused_return); UB_CASE(0,end_no_next_copy);
 UB_CASE(0,stall_once_while_flat); UB_CASE(0,stall_ends_with_track); UB_CASE(0,stall_way_out); UB_CASE(0,refused_is_no_disc); UB_CASE(0,grace_ends_with_sound);
 UB_CASE(0,trick_excluded); UB_CASE(0,hole_rebaselines);
 UB_CASE(0,departure_outcomes); UB_CASE(0,motion_inside_interval);
 UB_CASE(0,format_change_restart); UB_CASE(0,healthy_ac3_tail); UB_CASE(0,run_a_starved_legs);
 UB_CASE(0,pause_no_stall); UB_CASE(0,seek_restart_no_stall);
 UB_CASE(0,seek_grace); UB_CASE(0,rebaseline_new_record);
 UB_CASE(0,trick_exit); UB_CASE(0,sampled_resume);
 if (ub_case_finish() || failures) return 1;
 puts("audio_ctl_test passed");
 return 0;
}
