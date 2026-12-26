/* Fake ids and HCM address translation only. The reader, original-call
 * wrappers, controller input and progress reducer are production code. */
enum drain_step { APTS_NONE, APTS_WORD, APTS_ANNOUNCED, APTS_PROBE_SECTION, APTS_NO_TIME, APTS_SHORTER };
static struct {
 uint32_t id, word, status, pce, title, tick, rc;
 uintptr_t address, status_address;
 int reads, calls, channel, nested, tear, waited, clock_error, clock_calls;
 enum drain_step drain;
 int concurrent, times, drops, before, reopen, announce;
 sem_t start, waiting, done;
} avd;

int ub_bdv_title_clock(uint32_t *lo, uint32_t *tick) {
 if (!avd.tick && !avd.clock_error) return -1;
 CHECK(!__atomic_load_n(&aud.decoder.inflight, __ATOMIC_SEQ_CST));
 avd.clock_calls++;
 *lo = avd.title;
 *tick = avd.tick;
 return avd.clock_error;
}

static struct ub_ac_life decoder_life(uint32_t serial) {
 return (struct ub_ac_life){.epoch=1,.mm=4,.stream=9,.binding=2,.start=3,.serving=5,
                            .allocation=7,.gate=serial,.observation=8};
}
static struct ub_ac_sample decoder_read(uint32_t serial) {
 return ub_bdv_apts_read(decoder_life(serial), 1000000, 0);
}
static uint32_t decoder_original(int channel) {
 int saved = errno;
 struct ub_apts_status status;
 CHECK(!ub_bdv_apts_gate() && !ub_bdv_apts_status(&status));
 CHECK(!__atomic_load_n(&aud.decoder.inflight, __ATOMIC_SEQ_CST));
 if (channel && !avd.drain) {
  int before = avd.reads;
  CHECK(!decoder_read(aud.decoder.generation).valid && avd.reads == before && !aud.decoder.inflight);
 }
 if (avd.drain && !avd.waited) sem_post(&avd.waiting); /* missing drain must fail without hanging */
 avd.calls++;
 avd.channel = channel;
 if (avd.nested) {
  avd.nested = 0;
  ub_hook_avl_avd_close(1);
 }
 errno = saved + 1;
 return avd.rc;
}
static void decoder_setup(void) {
 aud.decoder = (struct ub_aud_decoder){0};
 memset(&avd, 0, sizeof avd);
 avd.id = 0x41564400;
 avd.word = 0xfedcba9f;
 avd.pce = 6;
 avd.tick = 11;
 avd.title = 91000;
 ub_aud_bind_avd_ids = &avd.id;
 ub_precision_pce_state = &avd.pce;
 ub_original_avl_avd_open = ub_original_avl_avd_close = decoder_original;
}
static void decoder_interleave(void);
static uintptr_t decoder_word(uintptr_t addr) {
 CHECK(__atomic_load_n(&aud.decoder.inflight, __ATOMIC_SEQ_CST) == 1);
 if (addr >> 8 != 0x400234u && (addr & 0xffu) == 0x70u) { avd.status_address = addr; return (uintptr_t)&avd.status; }
 avd.address = addr;
 avd.reads++;
 if (avd.announce) {
  avd.announce = 0;
  sem_post(&avd.start);
  sem_wait(&avd.done);
 }
 if (avd.tear) avd.id ^= 1;
 if (avd.drain == APTS_WORD || avd.drain == APTS_NO_TIME || avd.drain == APTS_SHORTER) decoder_interleave();
 return (uintptr_t)&avd.word;
}
static void decoder_interleave(void) {
 sem_post(&avd.start);
 sem_wait(&avd.waiting);
 CHECK(avd.waited && avd.calls == 1 && !ub_bdv_apts_gate());
 CHECK(__atomic_load_n(&aud.decoder.generation, __ATOMIC_SEQ_CST) == 2);
}
static void decoder_announced(void) {
 if (avd.drain == APTS_ANNOUNCED) decoder_interleave();
}
static int decoder_time(uint64_t *us) {
 if (avd.drain == APTS_NO_TIME) return -1;
 *us = avd.times++ ? 1483 : 1000;
 return 0;
}
static void decoder_wait(void) {
 CHECK(avd.drain && !avd.waited);
 avd.waited = 1;
 sem_post(&avd.waiting);
 sem_wait(&avd.done);
 errno = EIO;
}
static void *decoder_close_thread(void *arg) {
 (void)arg;
 sem_wait(&avd.start);
 errno = EDOM;
 uint32_t rc = ub_hook_avl_avd_close(avd.drain == APTS_ANNOUNCED);
 CHECK(!rc && errno == EDOM + 1);
 return NULL;
}
static void decoder_race(enum drain_step mode) {
 decoder_setup();
 if (mode == APTS_SHORTER) aud.decoder.max_wait_us = 600;
 CHECK(!ub_hook_avl_avd_open(0));
 avd.drain = mode;
 pthread_t thread;
 CHECK(!sem_init(&avd.start, 0, 0) && !sem_init(&avd.waiting, 0, 0) && !sem_init(&avd.done, 0, 0));
 CHECK(!pthread_create(&thread, NULL, decoder_close_thread, NULL));
 CHECK(!decoder_read(1).valid);
 sem_post(&avd.done);
 CHECK(!pthread_join(thread, NULL));
 struct ub_apts_status st;
 uint32_t expected = mode == APTS_NO_TIME ? UINT32_MAX : mode == APTS_SHORTER ? 600 : 483;
 CHECK(ub_bdv_apts_status(&st) && st.max_wait_us == expected && st.generation == 2 && !st.overlaps);
 CHECK(avd.waited && avd.calls == 2 && !aud.decoder.inflight && !aud.decoder.busy);
 CHECK(ub_bdv_apts_gate() == (mode == APTS_ANNOUNCED ? 2u : 0u));
 CHECK(avd.reads == (mode != APTS_ANNOUNCED));
 CHECK(!sem_destroy(&avd.start) && !sem_destroy(&avd.waiting) && !sem_destroy(&avd.done));
 avd.drain = APTS_NONE;
}
static void apts_drain(void) {
 decoder_race(APTS_WORD);
 decoder_race(APTS_NO_TIME); /* clock error */
 decoder_race(APTS_SHORTER); /* shorter wait than the recorded maximum */
}
static void apts_reader_order(void) { decoder_race(APTS_ANNOUNCED); }

static void decoder_busy(void) {
 if (avd.concurrent && __atomic_load_n(&aud.decoder.busy, __ATOMIC_SEQ_CST) == 1) {
  sem_post(&avd.start);
  sem_wait(&avd.done);
 }
}
static void *decoder_secondary(void *arg) {
 (void)arg;
 sem_wait(&avd.start);
 CHECK(!ub_hook_avl_avd_close(1));
 sem_post(&avd.done);
 return NULL;
}
static void apts_concurrent(void) {
 decoder_setup();
 avd.concurrent = 1;
 pthread_t thread;
 CHECK(!sem_init(&avd.start, 0, 0) && !sem_init(&avd.done, 0, 0));
 CHECK(!pthread_create(&thread, NULL, decoder_secondary, NULL));
 CHECK(!ub_hook_avl_avd_open(0));
 CHECK(!pthread_join(thread, NULL));
 avd.concurrent = 0;
 CHECK(!sem_destroy(&avd.start) && !sem_destroy(&avd.done));
 struct ub_apts_status st;
 CHECK(ub_bdv_apts_status(&st) && st.generation == 2 && !st.primary && !st.primary_epoch &&
       st.overlaps == 1 && !st.disabled && !ub_bdv_apts_gate());
 CHECK(!ub_hook_avl_avd_open(0) && decoder_read(3).valid);
}

static void decoder_status_loaded(void) {
 if (!avd.reopen) return;
 avd.reopen = 0;
 CHECK(!ub_hook_avl_avd_close(0));
 CHECK(!ub_hook_avl_avd_open(0));
}

static void apts_epoch(void) {
 decoder_setup();
 CHECK(!ub_hook_avl_avd_open(0));
 static struct ub_ac c;
 c = (struct ub_ac){.live=1,.load={.epoch=1,.mm=4},.life=decoder_life(1),.fed=1,
                    .view={.epoch=1,.mm=4,.announced=9,.last=9,.start=3,.gate=1,.clock_valid=1,.play=1,.now=1000000},
                    .progress={.arm=500000,.signal=1,.baseline=1}};
 struct ub_ac_view v = c.view;
 ub_bdv_apts_view(&v);
 CHECK(v.gate == 1 && v.primary_epoch == 1);
 CHECK(!ub_hook_avl_avd_open(1) && !ub_hook_avl_avd_close(1));
 ub_bdv_apts_view(&v);
 CHECK(v.gate == 3 && v.primary_epoch == 1);
 ub_ac_observe(&c, &v);
 CHECK(c.life.gate == 3 && c.progress.arm == 500000 && c.fed && !c.progress.signal && !c.progress.baseline);
 CHECK(!ub_hook_avl_avd_close(0));
 ub_bdv_apts_view(&v);
 CHECK(!v.gate);
 ub_ac_observe(&c, &v);
 CHECK(!ub_hook_avl_avd_open(0) && !ub_hook_avl_avd_open(1));
 ub_bdv_apts_view(&v);
 CHECK(v.gate == 6 && v.primary_epoch == 5);
 v.now += 50000;
 ub_ac_observe(&c, &v);
 CHECK(c.life.gate == 6 && c.progress.arm == 4550000 && !c.fed && c.life.observation == 9);
 CHECK(!ub_hook_avl_avd_close(1));
 ub_bdv_apts_view(&v);
 v.now += 50000;
 ub_ac_observe(&c, &v);
 CHECK(c.life.gate == 7 && c.progress.arm == 4550000 && c.life.observation == 9);
 CHECK(!ub_hook_avl_avd_open(0));
 ub_bdv_apts_view(&v);
 v.now += 50000;
 ub_ac_observe(&c, &v);
 CHECK(c.life.gate == 8 && c.progress.arm == 4650000 && c.life.observation == 10);
 /* Same handle and idle again before validation. The serial must expose the reopen. */
 struct ub_apts_status st;
 avd.reopen = 1;
 CHECK(!ub_bdv_apts_status(&st) && !avd.reopen);
 ub_bdv_apts_view(&v);
 CHECK(v.gate == 10 && v.primary_epoch == 10);
 /* Independently inject the torn pair a missing bracket could expose. */
 v.now += 50000;
 v.gate = 9;
 ub_ac_observe(&c, &v);
 CHECK(c.life.gate == 8 && c.progress.arm == 4650000 && c.life.observation == 10);
 ub_bdv_apts_view(&v);
 ub_ac_observe(&c, &v);
 CHECK(c.life.gate == 10 && c.progress.arm == 4700000 && c.life.observation == 11);
}


static void apts_lifecycle(void) {
 decoder_setup();
 CHECK(!decoder_read(1).valid);
 CHECK(!ub_hook_avl_avd_open(1) && avd.channel == 1);
 CHECK(!decoder_read(1).valid && !avd.reads);
 errno = EDOM;
 uint32_t rc = ub_hook_avl_avd_open(0);
 CHECK(!rc && errno == EDOM + 1 && avd.channel == 0);
 struct ub_ac_life absent = decoder_life(2);
 absent.binding = 0;
 CHECK(!ub_bdv_apts_read(absent, 1000000, 0).valid && !avd.reads);
 CHECK(decoder_read(2).valid);
 avd.rc = 4;
 CHECK(ub_hook_avl_avd_open(0) == 4 && !decoder_read(3).valid);
 avd.rc = 0;
 CHECK(!ub_hook_avl_avd_open(0) && decoder_read(4).valid);
 avd.rc = 4;
 CHECK(ub_hook_avl_avd_close(0) == 4 && !decoder_read(5).valid);
 CHECK(avd.reads == 2 && !aud.decoder.inflight && avd.calls == 5);
}
static void apts_ids(void) {
 static const uintptr_t words[] = {0x40023400u,0x40024a00u,0x40026000u,0x40027600u};
 decoder_setup();
 for (unsigned i = 0; i < 256; i++) {
  avd.id = 0x41564400u | i;
  CHECK(!ub_hook_avl_avd_open(0));
  int ok = i < 4 || (i >= 32 && i < 36);
  int before = avd.reads;
  struct ub_ac_sample s = decoder_read(i + 1);
  CHECK(s.valid == ok && avd.reads == before + ok);
  if (ok) CHECK(avd.address == words[i % 4] && avd.status_address == 0x40022070u + i % 4 * 0x1600u && s.pts == 0xfedcba90);
 }
 avd.id = 0x40564400;
 CHECK(!ub_hook_avl_avd_open(0) && !decoder_read(257).valid);
 ub_aud_bind_avd_ids = NULL;
 CHECK(!ub_hook_avl_avd_open(0) && !decoder_read(258).valid);
 ub_aud_bind_avd_ids = &avd.id;
 avd.id = 0x41564400;
 ub_original_avl_avd_close = NULL;
 CHECK(!ub_hook_avl_avd_open(0) && !decoder_read(259).valid);
 CHECK(ub_hook_avl_avd_close(0) == 4 && avd.reads == 8);
}
static void apts_reopen(void) {
 decoder_setup();
 CHECK(!ub_hook_avl_avd_open(0) && decoder_read(1).valid);
 CHECK(!ub_hook_avl_avd_close(1) && !decoder_read(1).valid && decoder_read(2).valid);
 CHECK(!ub_hook_avl_avd_open(1) && decoder_read(3).valid);
 CHECK(!ub_hook_avl_avd_close(0) && !decoder_read(4).valid);
 CHECK(!ub_hook_avl_avd_open(0) && !decoder_read(1).valid && decoder_read(5).valid);
 avd.id++;
 CHECK(!ub_hook_avl_avd_close(1));
 avd.id--;
 CHECK(!decoder_read(6).valid && avd.reads == 4);
}
static void apts_overlap(void) {
 decoder_setup();
 avd.nested = 1;
 CHECK(!ub_hook_avl_avd_open(0) && avd.calls == 2 && !decoder_read(2).valid);
 struct ub_apts_status st;
 CHECK(ub_bdv_apts_status(&st) && !st.primary && !st.disabled && st.overlaps == 1 && !st.primary_epoch);
 CHECK(!ub_hook_avl_avd_open(0) && decoder_read(3).valid && avd.reads == 1);
 CHECK(ub_bdv_apts_status(&st) && st.primary == avd.id && st.primary_epoch == 3 && st.overlaps == 1);
 avd.nested = 1;
 CHECK(!ub_hook_avl_avd_open(1) && !ub_bdv_apts_gate());
 CHECK(ub_bdv_apts_status(&st) && !st.primary && st.primary_epoch == 3 && st.overlaps == 2);
 decoder_setup();
 aud.decoder.generation = UINT32_MAX;
 CHECK(!ub_hook_avl_avd_open(0) && !decoder_read(0).valid);
 CHECK(!ub_hook_avl_avd_open(0) && !decoder_read(1).valid && !avd.reads);
 CHECK(ub_bdv_apts_status(&st) && st.disabled && !st.primary);
}
static void apts_torn(void) {
 decoder_setup();
 CHECK(!ub_hook_avl_avd_open(0));
 avd.id++;
 CHECK(!decoder_read(1).valid && !avd.reads);
 avd.id--;
 avd.tear = 1;
 CHECK(!decoder_read(1).valid && avd.reads == 1 && !aud.decoder.inflight);
}
static void apts_clock(void) {
 decoder_setup();
 CHECK(!ub_hook_avl_avd_open(0));
 int mm = gate_enters;
 struct ub_ac_sample s = ub_bdv_apts_read(decoder_life(1), 123456, 1);
 CHECK(s.valid && s.play && s.trick && s.at == 123456 && s.title == 91000 && s.record == 11);
 avd.pce = 7;
 s = decoder_read(1);
 CHECK(s.valid && !s.play && !s.trick);
 avd.clock_error = -1;
 CHECK(!decoder_read(1).valid && avd.clock_calls == 3 && mm == gate_enters);
 ub_precision_pce_state = NULL;
 avd.clock_error = 0;
 CHECK(!decoder_read(1).valid);
}
static void apts_publish(void) {
 decoder_setup();
 CHECK(!ub_hook_avl_avd_open(0));
 static struct ub_ac c;
 c = (struct ub_ac){.live=1,.life=decoder_life(1),.bound={{.binding=2,.eligible=1}},
                    .view={.epoch=1,.mm=4,.announced=9,.last=9,.start=3,.gate=1,.clock_valid=1,.play=1,.now=1000000}};
 struct ub_ac_sample s = decoder_read(1);
 ub_bdv_apts_publish(&c, s);
 CHECK(c.progress.baseline && c.progress.pts == 0xfedcba90 && c.progress.record == 11);
 avd.word += 32;
 c.view.now += 50000;
 s = ub_bdv_apts_read(c.life, c.view.now, 0);
 c.life.observation++;
 ub_bdv_apts_publish(&c, s);
 CHECK(!c.progress.moves && c.progress.baseline);
 s = ub_bdv_apts_read(c.life, c.view.now, 0);
 c.view.announced++;
 ub_bdv_apts_publish(&c, s);
 CHECK(!c.progress.moves && c.progress.baseline);
 c.view.announced--;
 ub_bdv_apts_publish(&c, s);
 CHECK(c.progress.moves == 1 && c.progress.signal);
 CHECK(!ub_hook_avl_avd_close(0) && !ub_hook_avl_avd_open(0));
 ub_bdv_apts_publish(&c, s);
 CHECK(!c.progress.signal && !c.progress.baseline && !c.silent);
 c.view.gate = ub_bdv_apts_gate();
 ub_ac_restart(&c, 7, c.view.gate);
 CHECK(c.life.gate == 3 && c.progress.arm == c.view.now + 3500000);
 for (int i = 0; i <= 130; i++) {
  c.view.now += 50000;
  avd.tick++;
  avd.title += 2250;
  ub_bdv_apts_publish(&c, ub_bdv_apts_read(c.life, c.view.now, 0));
  if (i < 129) CHECK(!c.silent);
 }
 CHECK(c.silent == 2 && c.stalled.outcome == AC_STALLED);
}
