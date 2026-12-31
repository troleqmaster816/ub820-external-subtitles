#define _GNU_SOURCE
#include "platform/bus/audio_stream.h"
#include <sys/wait.h>
static int test_connect(uint64_t);
static int test_recv(struct ub_stream *);
static unsigned fixture(const char *,unsigned);
static void source_failure(int);
static uint32_t raw_cut(const char *,unsigned);
static void reap_source(void);
static int phase,drop_kind;
static struct lane *lane_on(void);
static uint64_t look_ms,slow_now(void);   /* the worker's clock: every look at it takes so many ms */
static int fault;
enum { BAD_TIME=10, BAD_RATE, BAD_PACKET, BAD_COUNT, BAD_TOTAL, BAD_FRAME };
enum { SILENT=8, LOOP=9 };   /* a decoder that never says a word, and one that asks for the same bytes for ever */
static struct ub_aud_plan *mute_plan;
static void check_fill(uint32_t);
uint64_t flac_mono_ms(void);
#define as_connect test_connect
#define as_receive test_recv
#define bind(...) test_bind(__VA_ARGS__)
#define main audio_suite_main
#define UB_FLAC_SUITE   /* audio_test.c's cases that need this suite's decoder fixtures */
#define ub_bus_mono_ms flac_mono_ms
#include "tests/hosts/bdv/audio_test.c"
#undef ub_bus_mono_ms
#undef main
#undef bind
#undef as_connect
#undef as_receive
#include <sys/mman.h>
#include <libavcodec/avcodec.h>
#include <math.h>
uint64_t flac_mono_ms(void) { return ub_bus_mono_ms(); }
static uint64_t slow_now(void) { return clk+=look_ms; }
extern uint64_t *ub_test_packets;
extern int test_source(int);
extern int test_setup_fails(int);
static const char *base;
static pid_t child,elder;   /* the newest decoder, and the one of the track before it */
static uint64_t seek_input;
static int test_bad_source(int fd,int loop) {
 static struct ub_stream s;
 s.fd=fd;
 while (!loop) if (recv(fd,s.bytes,sizeof s.bytes,0)<=0) return 0;
 if (ub_bus_send_frame(fd,s.bytes,as_ack(s.bytes))<=0 || recv(fd,s.bytes,sizeof s.bytes,0)<=0) return 0;
 for (;;) {
  s.input++;
  as_put(s.bytes+24,0); ub_bus_put32(s.bytes+32,AS_PART);
  if (ub_bus_send_frame(fd,s.bytes,as_pack(&s,AS_INPUT,12))<=0 || recv(fd,s.bytes,sizeof s.bytes,0)<=0) return 0;
 }
}
static int test_connect(uint64_t owner) {
 int fd[2];
 /* engage starts at most two: a third waits until one is reaped */
 if (elder>0) { int st; CHECK(waitpid(elder,&st,0)==elder && WIFEXITED(st) && !WEXITSTATUS(st)); elder=0; }
 if (child>0 && lane_on()) elder=child;
 else if (child>0) { int st; CHECK(waitpid(child,&st,0)==child && WIFEXITED(st) && !WEXITSTATUS(st)); }
 child=0;
 CHECK(owner && !socketpair(AF_UNIX,SOCK_SEQPACKET,0,fd));
 child=fork();
 if (!child) {
  close(fd[0]);
  for (unsigned i=0;aud.io && i<UB_AUD_LANES;i++) if (aud.io->lane[i].r) close(aud.io->lane[i].bus.fd);   /* the other one's end */
  uint8_t hello[49];
  if (recv(fd[1],hello,sizeof hello,0)!=48 || hello[6]!=9 || ub_bus_get32(hello+24)!=ub_bus_build_id()) _exit(92);
  _exit(fault==SILENT || fault==LOOP ? test_bad_source(fd[1],fault==LOOP) : test_source(fd[1]));
 }
 CHECK(child>0);
 close(fd[1]);
 CHECK(!fcntl(fd[0],F_SETFL,O_NONBLOCK));
 return fd[0];
}
static int test_recv(struct ub_stream *s) {
 int n=as_receive(s);
 if (fault>=BAD_TIME && n>=24+AS_CODED_HEADER && s->bytes[6]==AS_CODED+1) {
  uint8_t *b=s->bytes+24;
  if (fault==BAD_TIME) { as_put(b+4,as_u64(b+4)+2880); fault=0; }
  else if (fault==BAD_RATE) { b[AS_CODED_HEADER+768+4]|=64; fault=0; }   /* second packet of a continuous run */
  else if (b[12]&AS_GAP) {
   uint8_t *sizes=b+AS_CODED_HEADER+ub_bus_get16(b+14);
   if (fault==BAD_PACKET && b[13]>=3) {   /* same total, wrong boundaries */
    ub_bus_put16(sizes+2,ub_bus_get16(sizes+2)+1); ub_bus_put16(sizes+4,ub_bus_get16(sizes+4)-1);
   }
   if (fault==BAD_COUNT) n=as_pack(s,AS_CODED+1,n-24+1);
   if (fault==BAD_TOTAL) { b[13]--; n=as_pack(s,AS_CODED+1,n-24-2); }
   if (fault==BAD_FRAME) b[AS_CODED_HEADER+100]^=1;
   fault=0;
  }
 }
 if (n==36 && s->bytes[6]==AS_INPUT && seek_input==UINT64_MAX) seek_input=as_u64(s->bytes+24);
 if (n==36 && mute_plan && s->bytes[6]==AS_INPUT) {
  /* A newer pick mutes the plan inside this call. */
  mute_plan->muted=1;
  mute_plan=NULL;
 }
 if (n>24 && drop_kind && s->bytes[6]==drop_kind) {
  /* Revoke during the received record before the worker can publish. */
  drop_kind=0;
  ub_aud_plan_take(&aud,aud.io->run_ticket,NULL,NULL,NULL);
 }
 if (n>24 && (fault==3 || fault==4) && s->bytes[6]==AS_PCM+1) {
  /* A different volume when the child's warm answer arrives, including a refusal. */
  lane_on()->r->vol.digest^=1;
  if (fault==4) { n=as_pack(s,AS_PCM+1,0); ub_bus_put32(s->bytes+16,(uint32_t)-EIO); }
  fault=0;
 }
 if (n>24 && fault==2 && s->bytes[6]==AS_PCM+1) { s->bytes[28]^=1; fault=0; }   /* wrong echoed offset */
 return n;
}
static struct lane *lane_on(void) {
 for (unsigned i=0;aud.io && i<UB_AUD_LANES;i++) if (aud.io->lane[i].r) return aud.io->lane+i;
 return NULL;
}
static void lanes_close(void) { while (lane_on()) stream_close(lane_on()->r); }
static uint64_t bytes_in(void) { return lane_on() ? lane_on()->input_bytes : 0; }
static void reap_source(void) {
 lanes_close();
 for (int i=0;i<2;i++) {
  pid_t *p=i ? &elder : &child;
  int status=0;
  if (*p>0) CHECK(waitpid(*p,&status,0)==*p && WIFEXITED(status) && WEXITSTATUS(status)==0);
  *p=0;
 }
}
/* ---- a track's reserve while no film runs: the worker supplies it for the place the film is said to be at */
static int64_t run_lo(const struct ub_aud_plan *p) { return p->res.from==UB_RES_NONE ? 0 : (int64_t)p->res.from*p->ticks; }
static int64_t run_hi(const struct ub_aud_plan *p) { return p->res.to==UB_RES_NONE ? 0 : (int64_t)p->res.to*p->ticks; }
/* one step of the worker for the film at plan time t; jump: stock's sound was cut, so the run may be anywhere. 0: nothing is owed there */
static int turn(struct ub_aud_plan *p,int64_t t,int jump) {
 aud.host.core.view.clock_valid=0;
 aud.host.film_known=0; aud.host.moved+=jump;
 aud.io->run.position=t+p->d90+UB_RES_BEHIND;
 return supply_turn(&aud,4);
}
/* the second from plan time t on lies in memory */
static int covers(const struct ub_aud_plan *p,int64_t t) {
 return p->res.from!=UB_RES_NONE && run_lo(p)<=t && (run_hi(p)>=t+90000 || p->res.to>=p->res.count);
}
static int warm(struct ub_aud_plan *p,int64_t t) {
 for (int i=0;i<400 && !covers(p,t) && !p->res.broken;i++) if (!turn(p,t,!i)) break;
 return covers(p,t);
}
/* n bytes of a decoded track from off on, out of its reserve */
static int pcm_at(struct ub_aud_plan *p,uint64_t off,unsigned n,uint8_t *out) {
 unsigned au=((struct ub_aud_raw *)p->ctx)->cbr.au_bytes;
 uint32_t u=(uint32_t)(off/au);
 if (p->res.from==UB_RES_NONE || u<p->res.from || (off+n+au-1)/au>p->res.to) return 0;
 gather(p,p->res.unit[u&(UB_RES_UNITS-1)].pos+off%au,n,out);
 return 1;
}
static unsigned read_file(const char *suffix,unsigned bits,uint8_t *dst) {
 char path[512];
 snprintf(path,sizeof path,"%s%u.%s",base,bits,suffix);
 FILE *f=fopen(path,"rb");
 CHECK(f!=NULL);
 if (!f) return 0;
 size_t n=fread(dst,1,sizeof content,f);
 CHECK(n && feof(f));
 fclose(f);
 return n;
}
static unsigned fixture(const char *name,unsigned bits) {
 unsigned n=read_file("flac",bits,content);
 stick_file(name,content,n,0);
 return n;
}
/* The first frames AC-3 frames of one of the corpus cuts, in content. */
static uint32_t raw_cut(const char *name,unsigned frames) {
 char path[512];
 snprintf(path,sizeof path,"%s%s",base,name);
 FILE *f=fopen(path,"rb");
 CHECK(f!=NULL);
 if (!f) return 0;
 size_t n=fread(content,1,sizeof content,f);
 fclose(f);
 unsigned size=n>8 ? ub_dd_bytes(content,8)*frames : 0;
 CHECK(size && size<=n);
 return size;
}
static void source_failure(int mode) {
 if (mode==1) {
  CHECK(!kill(child,SIGKILL));
  int status;
  CHECK(waitpid(child,&status,0)==child && WIFSIGNALED(status));
  child=0;
  CHECK(lane_turn(&aud));
 } else fault=mode;
}
static struct ub_aud_plan *admit_at(const char *,unsigned,int64_t);
static void exact(unsigned bits) {
 reset(); stick_begin();
 unsigned size=fixture("Film.flac",bits);
 stick_end();
 unsigned total=read_file("pcm",bits,bd_bytes);
 struct ub_aud_plan *p=admit_at("Film.flac",size,0);
 if (!p) { reap_source(); return; }
 CHECK(!p->end);   /* a raw FLAC's end is known once decoded there, never from its header (a cut file ends at the cut) */
 struct ub_aud_raw *raw=p->ctx;
 uint8_t test[8];
 CHECK(stream_input(raw,UINT64_MAX,1,test)<0 && stream_input(raw,size-1,2,test)<0);
 CHECK(stream_input(raw,0,8,test) && !memcmp(test,"fLaC",4));
 uint64_t cached=raw->lane->disk_bytes;
 CHECK(stream_input(raw,1,7,test) && !memcmp(test,content+1,7));
 CHECK(cached && raw->lane->disk_bytes==cached);
 uint8_t out[70000];
 unsigned rnd=bits;
 for (unsigned i=0,pos=0;i<180;i++) {
  rnd=rnd*1664525u+1013904223u;
  if (pos>=total || i>60) pos=rnd%total;
  unsigned n=1+(rnd>>5)%sizeof out;
  if (n>total-pos) n=total-pos;
  int ok=warm(p,(int64_t)(pos/6)*15/8);
  if (!ok || !pcm_at(p,pos,n,out) || memcmp(out,bd_bytes+pos,n)) {
   fprintf(stderr,"mismatch at %u + %u, warm=%d\n",pos,n,ok);
   CHECK(0); break;
  }
  pos+=n;
 }
 CHECK(!p->failed);
 put_plan(p); while (ub_aud_io_pass(&aud)) {}
 reap_source();
}
/* A warm at the child's first missing sample continues decoding with the
 * history it holds; a cold restart there would drop it (lo == start). The
 * reply's end is the ceiling of the ready samples in 90 kHz ticks, so 8/15
 * recovers them at 48 kHz. */
static void exact_continuation(void) {
 reset(); stick_begin();
 unsigned size=fixture("Film.flac",16);
 stick_end();
 struct ub_aud_want w={.boot=1,.owner=2,.rev=3,.load=4,.media=tmedia,.media_gen=3,.size=size,.path_len=9,.path="Film.flac"};
 uint32_t id=ub_aud_plan_post(&aud,&w);
 while (ub_aud_io_pass(&aud)) {}
 struct ub_aud_plan *p=NULL;
 int why=-1;
 CHECK(ub_aud_plan_take(&aud,id,&p,&why,(uint8_t[32]){0})==1 && p && p->decoded);
 if (!p) { reap_source(); return; }
 struct ub_aud_raw *r=p->ctx;
 struct lane *l=r->lane;
 CHECK(stream_pcm(r,0,0) && !l->lo && l->hi>90000);
 int64_t first=l->hi;
 CHECK(stream_pcm(r,(uint64_t)first*8/15*6,0) && l->lo<first && l->hi>first);
 put_plan(p); while (ub_aud_io_pass(&aud)) {}
 reap_source();
}
/* A fresh admission may name the track it expects (a recall): a listed track opens at once, a
 * container's single track answers with its own token, and any other token refuses the file. */
static int admit_token(const char *path,uint32_t size,uint64_t token,struct ub_aud_plan **p,uint32_t *id) {
 struct ub_aud_want w={.boot=1,.owner=2,.rev=3,.load=4,.media=tmedia,.media_gen=3,.size=size,.token=token};
 int why=0;
 w.path_len=(uint16_t)strlen(path); memcpy(w.path,path,w.path_len);
 *id=ub_aud_plan_post(&aud,&w);
 while (ub_aud_io_pass(&aud)) {}
 *p=NULL;
 return ub_aud_plan_take(&aud,*id,p,&why,(uint8_t[32]){0});
}
static void drop_source(struct ub_aud_plan *p) {
 int status;
 if (p) put_plan(p);
 while (ub_aud_io_pass(&aud)) {}
 lanes_close();
 if (child>0) CHECK(waitpid(child,&status,0)==child);
 if (elder>0) CHECK(waitpid(elder,&status,0)==elder);
 child=elder=0;
}
/* The first report for a named track must include its track list so the page can show it
 * without waiting for playback to begin. */
static void tracks_reported(void) {
 reset(); stick_begin();
 uint32_t two=fixture("Film.mka",6),id;
 stick_end();
 struct ub_aud_plan *p;
 aud.host.waiting.tracks.n=0;
 CHECK(!admit_token("Film.mka",two,0,&p,&id) && aud.host.waiting.tracks.n==2);
 uint64_t listed=ub_ai_token(aud.host.waiting.tracks.row[1]);
 ub_aud_plan_take(&aud,id,NULL,NULL,NULL);
 drop_source(NULL);
 aud.host.waiting.tracks.n=0;
 struct ub_aud_want w={.boot=1,.owner=2,.rev=3,.load=4,.media=tmedia,.media_gen=3,.size=two,.token=listed,.path_len=8,.path="Film.mka"};
 id=ub_aud_plan_post(&aud,&w);
 while (ub_aud_io_pass(&aud)) {}
 aud.host.dirty=0;
 p=NULL;
 int why=-1;
 CHECK(ub_aud_plan_take(&aud,id,&p,&why,(uint8_t[32]){0})==1 && p && aud.host.waiting.tracks.n==2 && aud.host.dirty);
 drop_source(p);
}
/* A two-track file plays a named track through the decoder, then a native file is picked
 * while it plays. The native plan publishes no track list: the decoder's list belongs to its own plans. */
static void native_after_tracks(void) {
 reset(); stick_begin();
 uint32_t two=fixture("Film.mka",6),id;
 uint32_t wav=stick_wav("Film.wav",100,7,0);   /* 0.5 s: the stick image is 3 MiB */
 stick_end();
 struct ub_aud_plan *p,*q=NULL;
 aud.host.waiting.tracks.n=0;
 CHECK(!admit_token("Film.mka",two,0,&p,&id) && aud.host.waiting.tracks.n==2);
 uint64_t listed=ub_ai_token(aud.host.waiting.tracks.row[1]);
 ub_aud_plan_take(&aud,id,NULL,NULL,NULL);
 drop_source(NULL);
 aud.host.waiting.tracks.n=0;
 CHECK(admit_token("Film.mka",two,listed,&p,&id)==1 && p && aud.host.waiting.tracks.n==2);
 aud.host.waiting.tracks.n=0;
 int why=-1;
 struct ub_aud_want w={.boot=1,.owner=2,.rev=4,.load=4,.media=tmedia,.media_gen=3,.size=wav,.path_len=8,.path="Film.wav"};
 id=ub_aud_plan_post(&aud,&w);
 while (ub_aud_io_pass(&aud)) {}
 CHECK(ub_aud_plan_take(&aud,id,&q,&why,(uint8_t[32]){0})==1 && q && !q->decoded && !aud.host.waiting.tracks.n);
 if (q) put_plan(q);
 drop_source(p);
}
static void token_listed(void) {
 reset(); stick_begin();
 uint32_t two=fixture("Film.mka",6),id;
 stick_end();
 struct ub_aud_plan *p;
 aud.host.waiting.tracks.n=0;
 CHECK(!admit_token("Film.mka",two,0,&p,&id) && aud.host.waiting.tracks.n==2);
 uint64_t listed=ub_ai_token(aud.host.waiting.tracks.row[1]);
 ub_aud_plan_take(&aud,id,NULL,NULL,NULL);
 drop_source(NULL);
 CHECK(admit_token("Film.mka",two,listed,&p,&id)==1 && p && p->decoded);
 drop_source(p);
 CHECK(admit_token("Film.mka",two,listed^1,&p,&id)==1 && !p);
 drop_source(p);
}
/* A recall names its track and still publishes the file's list (the Track row of the page). */
static void recall_lists_tracks(void) {
 reset(); stick_begin();
 uint32_t two=fixture("Film.mka",6),id;
 stick_end();
 struct ub_aud_plan *p;
 aud.host.waiting.tracks.n=0;
 CHECK(!admit_token("Film.mka",two,0,&p,&id) && aud.host.waiting.tracks.n==2);
 uint64_t listed=ub_ai_token(aud.host.waiting.tracks.row[1]);
 ub_aud_plan_take(&aud,id,NULL,NULL,NULL);
 drop_source(NULL);
 aud.host.waiting.tracks.n=0;
 CHECK(admit_token("Film.mka",two,listed,&p,&id)==1 && p && p->decoded);
 CHECK(aud.host.waiting.tracks.n==2 && ub_ai_token(aud.host.waiting.tracks.row[1])==listed);
 drop_source(p);
}
static void token_single(void) {
 reset(); stick_begin();
 uint32_t one=fixture("One.mka",1),id;
 stick_end();
 struct ub_aud_plan *p;
 aud.host.waiting.tracks.n=0;
 CHECK(admit_token("One.mka",one,0,&p,&id)==1 && p && p->decoded && aud.host.waiting.tracks.n==1);
 uint64_t single=ub_ai_token(aud.host.waiting.tracks.row[0]);
 CHECK(single && ub_ai_tracks_valid(&aud.host.waiting.tracks));
 drop_source(p);
 CHECK(admit_token("One.mka",one,single,&p,&id)==1 && p && p->decoded);
 drop_source(p);
 CHECK(admit_token("One.mka",one,single^1,&p,&id)==1 && !p);
 drop_source(p);
}
/* An edit arrives with the list engage kept from the original route. The child's newest answer replaces it: the page
 * states the channels of what plays now. */
static void list_renewed(void) {
 reset(); stick_begin();
 uint32_t one=fixture("One.mka",1),id;
 stick_end();
 struct ub_aud_plan *p;
 aud.host.waiting.tracks.n=0;
 CHECK(admit_token("One.mka",one,0,&p,&id)==1 && p && aud.host.waiting.tracks.n==1 && aud.host.waiting.tracks.row[0][9]==2);
 drop_source(p);
 aud.host.waiting.tracks.row[0][9]=8;
 aud.host.dirty=0;
 CHECK(admit_token("One.mka",one,ub_ai_token(aud.host.waiting.tracks.row[0]),&p,&id)==1 && p &&
       aud.host.waiting.tracks.n==1 && aud.host.waiting.tracks.row[0][9]==2 && aud.host.dirty);
 drop_source(p);
}
/* A file picked again, recalled or restored by a cancel names its remembered track: the page's track list
 * is the one the first pick published, on the original route and through the decoder. */
static void named_again(const char *name,uint64_t size,unsigned codec,unsigned channels) {
 for (int pcm=0;pcm<2;pcm++) {
  uint8_t first[56]={0};
  for (int again=0;again<2;again++) {
   struct ub_aud_want w={.boot=1,.owner=2,.rev=3,.load=4,.media=tmedia,.media_gen=3,.size=size,.pcm=pcm,
                         .token=again?ub_ai_token(first):0,.path_len=(uint16_t)strlen(name)};
   memcpy(w.path,name,w.path_len);
   aud.host.waiting.tracks.n=0; aud.host.dirty=0;
   struct ub_aud_plan *p=NULL;
   int why=-1,rc=0;
   uint32_t id=ub_aud_plan_post(&aud,&w);
   for (unsigned i=0;i<64 && !rc;i++) { ub_aud_io_pass(&aud); rc=ub_aud_plan_take(&aud,id,&p,&why,(uint8_t[32]){0}); }
   const struct ub_ai_tracks *t=&aud.host.waiting.tracks;
   printf("%s pcm=%d %s: list=%u codec=%u channels=%u\n",name,pcm,again?"named":"fresh",t->n,t->n?t->row[0][8]:0,t->n?t->row[0][9]:0);
   CHECK(rc==1 && !why && p && p->decoded && t->n==1 && aud.host.dirty);
   CHECK(ub_ai_tracks_valid(t) && t->row[0][8]==codec && t->row[0][9]==channels);
   if (again) CHECK(!memcmp(first,t->row[0],56));
   else if (t->n) memcpy(first,t->row[0],56);
   drop_source(p);
  }
 }
}
static void named_single(void) {
 reset(); stick_begin();
 uint32_t one=fixture("One.mka",1);
 stick_end();
 named_again("One.mka",one,1,2);
}
static uint64_t big_file(const char *);
static void named_coded(void) {
 if (!getenv("UB820_AUDIO_CORPUS")) { printf("named_coded skipped: set UB820_AUDIO_CORPUS\n"); return; }
 named_again("ddp71.mka",big_file("ddp71.mka"),10,8);
 named_again("movement.mka",big_file("movement.mka"),11,8);
 named_again("crash.mka",big_file("crash.mka"),12,6);
}
/* A raw file has no track of its own to name: its format is its suffix's (the engine's table). */
static void raw_no_list(void) {
 reset(); stick_begin();
 uint32_t n=fixture("Film.flac",16),id;
 stick_end();
 struct ub_aud_plan *p;
 aud.host.waiting.tracks.n=0;
 CHECK(admit_token("Film.flac",n,0,&p,&id)==1 && p && p->decoded && !aud.host.waiting.tracks.n);
 drop_source(p);
}
/* A recall is a fresh pick naming its track (pick == rev): it queues although the host's last offer
 * was a list, and an edit of it is no choice. */
static void recall_queue(void) {
 struct ub_aud_host *h=host_playing();
 struct ub_ufs_media v={.version=3,.disk_sectors=1000,.vbr_digest=7,.fs=UB_UFS_FS_FAT32,.flags=UB_UFS_ID_VOLUME};
 struct ub_ai_topic t={.h=h->core.load.h,.action=UB_AI_RECALL,.size=3,.path=(const uint8_t *)"a.flac",.length=6,.token=9};
 t.h.rev=t.pick=1;
 ub_ufs_media_put(t.volume,&v);
 h->waiting.tracks.n=2; h->waiting.pick=5;
 audio_event(&aud,&t,42);
 CHECK(h->action==AC_PICK && h->last_rev==1 && h->waiting.token==9);
 t.h.rev=2;
 audio_event(&aud,&t,42);
 CHECK(h->action==AC_PICK && h->last_rev==2 && h->reason==UB_AI_OK);
}
/* An EDIT after a RECALL of a file with a published track list names the recall's revision and token; it is
 * a change, never a choice. A CHOOSE with the same fields is a choice: with no admission waiting for one, LOST. */
static void recall_then(unsigned action) {
 struct ub_aud_host *h=host_playing();
 struct ub_ufs_media v={.version=3,.disk_sectors=1000,.vbr_digest=7,.fs=UB_UFS_FS_FAT32,.flags=UB_UFS_ID_VOLUME};
 struct ub_ai_topic t={.h=h->core.load.h,.action=UB_AI_RECALL,.size=3,.path=(const uint8_t *)"a.flac",.length=6,.token=9};
 t.h.rev=t.pick=1;
 ub_ufs_media_put(t.volume,&v);
 audio_event(&aud,&t,42);
 CHECK(h->action==AC_PICK && h->last_rev==1);
 h->waiting.tracks.n=2;   /* the recalled file's list */
 t.action=action; t.h.rev=2; t.edit.v[7]=t.pcm=1;
 audio_event(&aud,&t,42);
 if (action==UB_AI_EDIT) CHECK(h->action==AC_PICK && h->last_rev==2 && h->reason==UB_AI_OK && h->waiting.action==UB_AI_EDIT);
 else CHECK(h->last_rev==2 && h->reason==UB_AI_LOST && h->waiting.action==UB_AI_RECALL);
}
static void edit_after_recall_queues(void) { recall_then(UB_AI_EDIT); }
static void choose_needs_choose_action(void) { recall_then(UB_AI_EDIT); recall_then(UB_AI_CHOOSE); }
static void recall_route_by_kind(void) { audio_return(22,5); reap_source(); audio_return(7,5); reap_source(); }
static void route_expect(void) { audio_return(7,5); reap_source(); }
static void mute_track_choice(void) { audio_return(21,5); reap_source(); }
static void muted_plan_releases_decoder(void) { audio_return(23,5); reap_source(); }
static void file_ends_with_reason(void) { audio_return(30,5); reap_source(); }
static void fresh_pick_from_listed_file(void) { audio_return(28,5); reap_source(); }
static void flac16(void) { exact(16); }
static void flac24(void) { exact(24); }
static void native_setting(void) { audio_return(0,1); }
static void track_choice(void) { audio_return(0,6); reap_source(); }
static void choice_teardown(void) { audio_return(30,6); reap_source(); audio_return(31,6); reap_source(); }
static void flac_return(void) {
 for (int i=0;i<4;i++) {   /* Off, the stick pulled, the decoder dead, an answer that is not to the question */
  phase=i;
  audio_return(i==0?0:i==1?1:2,5);
  reap_source();
  fault=0;
 }
}
static void check_fill(uint32_t reader) {
 struct ub_aud_plan *p=aud.bind[0].plan;
 CHECK(p && p->failed);
 uint64_t ret=0;
 /* A fresh full EP contains the bound silence, including its LPCM
  * header. Compare with the packer over all-zero PCM. */
 struct ub_clip_geom g;
 uint8_t v[4];
 CHECK(!ub_aud_load_geom(&aud,aud.cur,0,&g,v));
 uint32_t u=(ub_clip_ep_unit(&g,2)+127u)&~127u; /* one copy in the fake AV buffer */
 static uint8_t want[32*UB_CLIP_UNIT_BYTES];
 memset(bd_bytes,0,sizeof bd_bytes);
 CHECK(!read_at(reader,u*32,sizeof want,&ret) && ret==sizeof want);
 expect_plan(p,bd_bytes,0,u,32,want);
 unsigned packets=0;
 for (unsigned i=0;i<32;i++) packets+=!is_null_unit(want+i*UB_CLIP_UNIT_BYTES);
 CHECK(packets && !memcmp(want,copied,sizeof want));
}
static void flac_cold(void) {
 reset(); stick_begin();
 struct ub_aud_want w={.boot=1,.owner=2,.rev=3,.load=4,.media_gen=3,.path_len=9,.path="Film.flac"};
 w.size=fixture(w.path,24);
 stick_end(); w.media=tmedia;
 uint32_t id=ub_aud_plan_post(&aud,&w);
 while (ub_aud_io_pass(&aud)) {}
 struct ub_aud_plan *p=NULL;
 int why=0,count=0;
 CHECK(ub_aud_plan_take(&aud,id,&p,&why,(uint8_t[32]){0})==1 && p);
 if (!p) { reap_source(); return; }
 unsigned total=read_file("pcm",24,bd_bytes);
 for (unsigned j=0;j+2<total;j+=3) {
  uint8_t b=bd_bytes[j]; bd_bytes[j]=bd_bytes[j+2]; bd_bytes[j+2]=b;
 }
 load(1,2); test_bind(0,p,0); start(2);
 uint32_t h=open_r(0,0);
 uint64_t ret;
 io_auto=1;
 CHECK(!locate(&aud,&aud.rd[0],p,441000,549000,441000,90000,&count) && count>0 && run_lo(p)<=441000 && p->end && run_hi(p)>=p->end);
 static uint8_t want[UB_CLIP_UNIT_BYTES*4];
 for (unsigned u=240;u<4400;u+=64) {
  CHECK(!read_at(h,32*u,sizeof want,&ret) && ret==sizeof want);
  expect_plan(p,bd_bytes,0,u,4,want);
  CHECK(!memcmp(copied,want,sizeof want));
  while (ub_aud_io_pass(&aud)) {}
 }
 io_auto=0;
 CHECK(!p->failed);
 ub_aud_close(&aud,h);
 put_plan(p);
 reap_source();
}
static void flac_revoke(void) {
 int kinds[]={UB_BUS_K_HELLO_ACK,AS_INPUT,AS_PROBE+1,AS_PCM+1};
 for (int i=0;i<4;i++) {
  reset(); stick_begin();
  struct ub_aud_want w={.boot=1,.owner=2,.rev=3,.load=4,.media_gen=3,.path_len=9,.path="Film.flac"};
  w.size=fixture(w.path,16);
  stick_end(); w.media=tmedia; drop_kind=kinds[i];
  uint32_t id=ub_aud_plan_post(&aud,&w);
  while (ub_aud_io_pass(&aud)) {}
  CHECK(!drop_kind && !lane_on() && !aud.io->rings && !aud.io->charged && !aud.io->want_ticket);
  CHECK(ub_aud_plan_take(&aud,id,NULL,NULL,NULL)==-1);
  int status;
  CHECK(child>0 && waitpid(child,&status,0)==child && WIFEXITED(status));
  child=0;
 }
}
static void malformed_exit(void) {
 int fd[2],status;
 CHECK(!socketpair(AF_UNIX,SOCK_SEQPACKET,0,fd));
 pid_t pid=fork();
 if (!pid) { close(fd[0]); _exit(test_source(fd[1])); }
 close(fd[1]);
 uint8_t oversized[AS_MAX+1]={0};
 CHECK(recv(fd[0],oversized,40,0)==40);
 CHECK(send(fd[0],oversized,sizeof oversized,MSG_NOSIGNAL)==sizeof oversized);
 close(fd[0]);
 CHECK(waitpid(pid,&status,0)==pid && WIFEXITED(status) && WEXITSTATUS(status)==1);
}
static void admission_timeout(void) { audio_return(5,5); }

extern int test_limits(void);
static void flac_confine(void) {
 CHECK(test_limits());
 int fd[2],status;
 CHECK(!socketpair(AF_UNIX,SOCK_SEQPACKET,0,fd));
 pid_t p=fork();
 if (!p) { close(fd[0]); _exit(test_setup_fails(fd[1])); }
 close(fd[1]);
 uint8_t b[48];
 CHECK(recv(fd[0],b,sizeof b,0)==0);
 CHECK(waitpid(p,&status,0)==p && WIFEXITED(status) && WEXITSTATUS(status)==71);
 close(fd[0]);
}
/* The reserve asks second after second. */
static struct {
 uint32_t handle,pi,segment;
 unsigned asked,later,data;
} burst;
static void ask_ep(void) {
 uint32_t seg=burst.segment++;
 uint32_t u=(ub_clip_ep_unit(mg+burst.pi,seg)+31u)&~31u;
 uint64_t ret=0;
 uint32_t previous=aud.host.facts.fed;
 unsigned size=32*UB_CLIP_UNIT_BYTES;
 script=serve_always;
 CHECK(!read_at(burst.handle,32*u,size,&ret) && ret==size);
 script=NULL;
 struct ub_aud_front *front=aud.rd[burst.handle-UB_AUD_HANDLE_BASE].front;
 CHECK(front->valid && front->segment==seg);
 burst.asked++;
 burst.later+=front->later;
 int fed=aud.host.facts.fed!=previous;
 CHECK(fed==!front->later);
 burst.data+=fed;
}
static void pcm_wide(void) {
 reset(); stick_begin();
 memset(&burst,0,sizeof burst);
 struct ub_aud_want w={.boot=1,.owner=2,.rev=8,.load=2,.media_gen=3,.path_len=9,.path="wide.flac"};
 w.size=fixture(w.path,8);
 stick_end(); w.media=tmedia;
 load(1,7);
 uint32_t id=ub_aud_plan_post(&aud,&w);
 while (ub_aud_io_pass(&aud)) {}
 int why=0;
 struct ub_aud_plan *p=NULL;
 CHECK(ub_aud_plan_take(&aud,id,&p,&why,(uint8_t[32]){0})==1 && !why && p);
 if (!p) { reap_source();return; }
 CHECK(p->fs==4 && p->st.priv[2]==0xb4 && !p->end);   /* the end: once decoded there */
 test_bind(0,p,0); put_plan(p);
 start(7); burst.handle=open_r(0,0); CHECK(start_el(0,0));
 for (int j=0;j<2;j++) { ask_ep(); CHECK(!p->failed && run_hi(p)>=(int64_t)(j+1)*90000); }
 /* A skip while the ring holds only the beginning: every second is there when it is asked for, none of them silent. This uniform
  * twelve-second file has a point each second: decoding second nine with one second of history must skip the first half. */
 forget(p); seek_input=UINT64_MAX;
 burst.segment=8;
 ask_ep(); ask_ep(); ask_ep();
 printf("wide seek first input=%llu size=%llu\n",(unsigned long long)seek_input,(unsigned long long)w.size);
 CHECK(seek_input>w.size/2 && seek_input<w.size);
 CHECK(!p->failed && !burst.later && burst.data==5);
 ub_aud_close(&aud,burst.handle);
 reap_source();
}
/* One of the suite's long fixtures (flac_fixture.py) as the only file. */
static unsigned long_file(const char *name) {
 char path[512];
 snprintf(path,sizeof path,"%s%s",base,name);
 FILE *f=fopen(path,"rb");
 CHECK(f!=NULL);
 if (!f) return 0;
 size_t n=fread(content,1,sizeof content,f);
 CHECK(n && feof(f));
 fclose(f);
 reset(); stick_begin();
 stick_file(name,content,n,0);
 stick_end();
 return n;
}
static struct ub_aud_plan *admit_at(const char *name,unsigned size,int64_t position) {
 struct ub_aud_want w={.boot=1,.owner=2,.rev=3,.load=4,.media=tmedia,.media_gen=3,.size=size,
                       .position=position,.path_len=strlen(name)};
 memcpy(w.path,name,w.path_len);
 uint32_t id=ub_aud_plan_post(&aud,&w);
 struct ub_aud_plan *p=NULL;
 int why=-1,rc=0;
 for (unsigned i=0;i<64 && !rc;i++) {
  ub_aud_io_pass(&aud);
  rc=ub_aud_plan_take(&aud,id,&p,&why,(uint8_t[32]){0});
 }
 CHECK(rc==1 && !why && p && p->decoded);
 return rc==1 ? p : NULL;
}
static void reap_any(void) {
 lanes_close();
 if (child>0) CHECK(waitpid(child,NULL,0)==child);
 if (elder>0) CHECK(waitpid(elder,NULL,0)==elder);
 child=elder=0;
}
/* Resume 80 s into a raw stream without timestamps. The pick
 * waits for the worker's frame index instead of decoding from the start,
 * then lands within one group: bounded input and decoding (the 20 s of the reserve and little more), exact sound. */
static void seek_one(const char *name,unsigned seconds,int64_t target) {
 const int64_t far=target*90000;
 unsigned size=long_file(name);
 uint64_t in,decoded=*ub_test_packets;
 struct ub_aud_plan *p=admit_at(name,size,far);
 if (!p) { reap_any(); return; }
 struct ub_aud_raw *r=p->ctx;
 struct raw_index *x=r->index;
 /* All but LOAS are scanned to the place before the child, which then starts there: its answer confirmed rate, frame
  * length and first frame. */
 int cold=x && x->input==IN_LOAS;
 CHECK(x && x->label && (p->res.waits!=0)==cold && (cold || (uint64_t)x->known*x->label>=(uint64_t)(target-2)*x->hz));
 if (!x) { put_plan(p); reap_any(); return; }
 while (turn(p,far,0)) {}
 while (ub_aud_io_pass(&aud)) {}
 in=bytes_in(); decoded=*ub_test_packets-decoded;
 uint64_t per_s=(x->hz+x->label-1)/x->label;
 printf("seek_index %s frames=%u in=%llu decoded=%llu of %u bytes\n",name,x->known,
        (unsigned long long)in,(unsigned long long)decoded,size);
 CHECK(x->stop && x->end==0 && x->known>=(uint64_t)(seconds-1)*x->hz/x->label);
 CHECK(!p->failed && covers(p,far));
 CHECK(in<=28ull*size/seconds+65536+*anchor(r,0,0) && decoded<=28*per_s);
 static uint8_t a[288000],b[288000];
 uint64_t off=(uint64_t)far/450*r->cbr.au_bytes;
 unsigned n=r->cbr.au_bytes*200;
 CHECK(n<=sizeof a && pcm_at(p,off,n,a));
 /* The same second through the child's own decoding from the start. */
 r->index=NULL;
 decoded=*ub_test_packets;
 forget(p); CHECK(warm(p,90000*10));
 forget(p); CHECK(warm(p,far));
 r->index=x;
 decoded=*ub_test_packets-decoded;
 printf("seek_index %s without the index decoded=%llu\n",name,(unsigned long long)decoded);
 CHECK(decoded>=(uint64_t)(target-10)*per_s || strstr(name,".mp3"));   /* there FFmpeg reads on, undecoded */
 CHECK(pcm_at(p,off,n,b) && !memcmp(a,b,n));
 CHECK(!p->failed);
 put_plan(p); while (ub_aud_io_pass(&aud)) {}
 reap_source();
}
/* PCM in stereo. A step of the supply decodes one second, so the reader never waits for more than that: from a place the decoder does not
 * hold, second after second until 20 s are there, and then nothing. */
static void one_second_a_turn(void) {
 unsigned size=long_file("idx.mp2");
 struct ub_aud_plan *p=admit_at("idx.mp2",size,0);
 if (!p) { reap_any(); return; }
 while (ub_aud_io_pass(&aud)) {}
 const int64_t S=90000, at=60*S;
 int64_t had=at;
 int n=0;
 for (;turn(p,at,!n);n++) {
  CHECK(run_lo(p)==at && run_hi(p)>=had+S && run_hi(p)<=had+S+S/4);
  had=run_hi(p);
 }
 CHECK(n>=16 && n<=20 && had>=at+UB_RES_FULL && had<at+UB_RES_FULL+2*S && !p->res.broken);
 put_plan(p); while (ub_aud_io_pass(&aud)) {}
 reap_source();
}
static void seek_index(void) {
 seek_one("idx.aac",100,80);
 seek_one("idx.loas",100,80);
 seek_one("idx.cut.loas",99,80);
 seek_one("idx.mp2",100,80);
 seek_one("idx.mp3",100,80);            /* a tag frame first, constant rate */
 seek_one("idx.vbr.mp3",100,80);        /* 100 KB of cover art, a tag frame, variable rate */
 seek_one("idx.low.mp3",100,80);        /* MPEG-2, mono, no tag at all */
 seek_one("idx.junk.aac",100,80);       /* no frame at byte 0: the index starts at the first chain */
 /* A real FAAC stream cut 37 bytes in: a false sync at byte 8 the demuxer
  * would take as packet 0. Child and index both start at byte 403. */
 if (getenv("UB820_PCM_CORPUS")) {
  seek_one("faac.junk.aac",17,12);
  unsigned size=long_file("he.aac");
  struct ub_aud_plan *p=admit_at("he.aac",size,0);
  if (!p) { reap_any(); return; }
  while (ub_aud_io_pass(&aud)) {}
  struct raw_index *x=((struct ub_aud_raw *)p->ctx)->index;
  CHECK(x && x->label==2048 && x->known>100 && warm(p,12*90000));
  put_plan(p); while (ub_aud_io_pass(&aud)) {}
  reap_any();
 }
}
/* The child's own PCM for [from,from+n) bytes, in the BD byte order the
 * packer writes. A separate admission, so the reader's plan starts cold. */
static void child_pcm(const char *name,uint64_t from,unsigned n,uint8_t *dst) {
 unsigned size=long_file(name);
 struct ub_aud_plan *p=admit_at(name,size,0);
 if (!p) { reap_any(); return; }
 struct ub_aud_raw *r=p->ctx;
 while (ub_aud_io_pass(&aud)) {}
 for (unsigned at=0;at<n;at+=288000) {
  CHECK(warm(p,(int64_t)((from+at)/r->cbr.au_bytes)*450));
  CHECK(pcm_at(p,from+at,n-at<288000 ? n-at : 288000,dst+at));
 }
 for (unsigned j=0;j+2<n;j+=3) { uint8_t b=dst[j]; dst[j]=dst[j+2]; dst[j+2]=b; }
 put_plan(p); while (ub_aud_io_pass(&aud)) {}
 reap_source();
}
/* A raw stream through the reader (locate, the worker's lookup, the
 * read), as the player asks for it: the pick at 0:00, then a jump. */
static void raw_reader(void) {
 static const char *const names[]={"idx.aac","idx.loas","idx.mp2","faac.junk.aac"};
 static const uint32_t jumps[]={25,25,25,10};
 /* stick_file copies each file into bd_bytes: keep the references apart */
 static uint8_t near[10*288000], far[4*288000], want[UB_CLIP_UNIT_BYTES*4];
 for (unsigned i=0;i<(getenv("UB820_PCM_CORPUS") ? 4u : 3u);i++) {
  uint32_t ep=jumps[i];
  child_pcm(names[i],0,sizeof near,near);
  child_pcm(names[i],(ep-1)*288000,sizeof far,far);
  unsigned size=long_file(names[i]);
  struct ub_aud_plan *p=admit_at(names[i],size,0);
  if (!p) { reap_any(); continue; }
  struct ub_clip_geom g;
  uint8_t v[4];
  uint64_t ret;
  unsigned data=0;
  load(1,2); test_bind(0,p,0); start(2);
  uint32_t h=open_r(0,0);
  CHECK(!ub_aud_load_geom(&aud,aud.cur,0,&g,v));
  io_auto=1;
  for (int jump=0;jump<2;jump++) {
   const uint8_t *src=jump ? far-(ep-1)*288000 : near;
   uint32_t u=ub_clip_ep_unit(&g,jump ? ep : 0), last=ub_clip_ep_unit(&g,jump ? ep+2 : 8);
   if (jump) forget(p);
   for (;u+4<=last;u+=64) {
    CHECK(!read_at(h,32*u,sizeof want,&ret) && ret==sizeof want);
    CHECK(!p->failed);                /* the reader's lookup failed the plan */
    if (p->failed) break;
    expect_plan(p,src,0,u,4,want);
    CHECK(!memcmp(copied,want,sizeof want));
    for (unsigned j=0;j<4;j++) data+=!is_null_unit(copied+UB_CLIP_UNIT_BYTES*j);
    while (ub_aud_io_pass(&aud)) {}
   }
  }
  io_auto=0;
  printf("raw_reader %s units with data=%u failed=%u\n",names[i],data,p->failed);
  CHECK(!p->failed && data>20);
  ub_aud_close(&aud,h);
  put_plan(p); while (ub_aud_io_pass(&aud)) {}
  reap_source();
 }
}
/* Every kind is heard to its last sample, and its end is known then. */
static void plays_to_the_end(void) {
 static const char *const names[]={"idx.aac","idx.loas","idx.mp2","idx.mp3","idx.vbr.mp3","idx.low.mp3","idx.ogg"};
 for (unsigned i=0;i<sizeof names/sizeof *names;i++) {
  unsigned size=long_file(names[i]);
  struct ub_aud_plan *p=admit_at(names[i],size,0);
  if (!p) { reap_any(); return; }
  for (int64_t t=94*90000;t<96*90000;t+=33750) {
   for (int j=0;turn(p,t,!j);j++) {}
   if (!p->end || p->res.broken) printf("plays_to_the_end %s from %lld: run to %lld end %lld broken %u\n",names[i],(long long)t,(long long)run_hi(p),(long long)p->end,p->res.broken);
   CHECK(p->end>99*90000 && p->end<101*90000 && p->res.to==p->res.count && !p->res.broken);
   if (p->res.broken) break;
   forget(p);
  }
  put_plan(p); while (ub_aud_io_pass(&aud)) {}
  reap_any();
 }
}
/* The first frame's header lies across two runs of a fragmented file: the index starts there all the same. */
static void index_split_head(void) {
 unsigned size=long_file("idx.low.mp3"), lead=1024*stick_spc-30;   /* 30 bytes before the end of the second run */
 memmove(content+lead,content,size); memset(content,0,lead);
 memcpy(content,"ID3\3\0\0",6); content[8]=(lead-10)>>7; content[9]=(lead-10)&127;
 reset(); stick_begin(); stick_file("split.mp3",content,60000,1); stick_end();
 struct ub_aud_plan *p=admit_at("split.mp3",60000,5*90000);
 if (!p) { reap_any(); return; }
 struct ub_aud_raw *r=p->ctx;
 CHECK(r->n_ext>2 && r->index && *anchor(r,0,0)==lead && r->index->known);
 put_plan(p); while (ub_aud_io_pass(&aud)) {}
 reap_source();
}
/* A decoder is at work while it asks for input it is given: a far jump in a file without an index reads for long, back and forth (an OGG's
 * seek goes by its end), and every look at the clock takes 1.5 s here. One that says nothing for 10 s is gone. So is one that asks for the
 * same bytes over and over: no call needs its file more than twice. */
static void slow_progress(void) {
 struct ub_aud_stock slow=fake;
 slow.now_ms=slow_now;
 static const char *const names[]={"idx.mp3","idx.ogg"};
 for (int i=0;i<2;i++) {
  unsigned size=long_file(names[i]);
  struct ub_aud_plan *p=admit_at(names[i],size,0);
  if (!p) { reap_any(); return; }
  /* a child that starts at another byte or counts other frames gets no hint: it seeks by itself */
  struct ub_aud_raw *own=p->ctx;
  uint8_t said[75]={0};
  CHECK(!!own->index==!i);
  if (own->index) {
   ub_bus_put32(said+16,own->index->label); ub_bus_put32(said+20,own->index->hz);
   ub_bus_put32(said+24,(uint32_t)*anchor(own,0,0)+1);
   index_label(own,said);
   CHECK(!own->index);
  }
  uint64_t t0=clk, in=bytes_in();
  aud.stock=&slow; look_ms=1500;
  CHECK(warm(p,80*90000));
  printf("slow_progress %s failed=%u %llu ms, %llu bytes of %u\n",names[i],p->res.broken,(unsigned long long)(clk-t0),(unsigned long long)(bytes_in()-in),size);
  CHECK(!p->res.broken && clk-t0>2*UB_AUD_GONE_MS);
  aud.stock=&fake; look_ms=0;
  put_plan(p); while (ub_aud_io_pass(&aud)) {}
  reap_any();
 }
 for (fault=SILENT;fault<=LOOP;fault++) {
  unsigned size=long_file("idx.mp3");
  struct ub_aud_want w={.boot=1,.owner=2,.rev=3,.load=4,.media=tmedia,.media_gen=3,.size=size,.path_len=7,.path="idx.mp3"};
  uint32_t id=ub_aud_plan_post(&aud,&w);
  struct ub_aud_plan *p=NULL;
  int why=0,rc=0;
  aud.stock=&slow; look_ms=fault==SILENT ? 1000 : 100;
  for (unsigned i=0;i<64 && !rc;i++) { ub_aud_io_pass(&aud); rc=ub_aud_plan_take(&aud,id,&p,&why,(uint8_t[32]){0}); }
  CHECK(rc==1 && !p && why==UB_AUD_ADM_STICK && !lane_on());
  aud.stock=&fake; look_ms=0;
  reap_source();
 }
 fault=0;
}
/* One AU through FFmpeg: its channel count (or -1) and largest sample. */
static int decode_au(enum AVCodecID id,const uint8_t *au,unsigned len,double *peak) {
 const AVCodec *codec=avcodec_find_decoder(id);
 AVCodecContext *x=codec ? avcodec_alloc_context3(codec) : NULL;
 AVPacket *k=av_packet_alloc();
 AVFrame *f=av_frame_alloc();
 int ch=-1;
 *peak=0;
 if (x) x->err_recognition=AV_EF_CRCCHECK|AV_EF_EXPLODE; /* as the decoded route's child */
 if (x && k && f && avcodec_open2(x,codec,NULL)>=0 && !av_new_packet(k,(int)len)) {
  memcpy(k->data,au,len);
  if (avcodec_send_packet(x,k)>=0 && avcodec_receive_frame(x,f)>=0 && !f->decode_error_flags) {
   int planar=av_sample_fmt_is_planar(f->format);
   enum AVSampleFormat fmt=av_get_packed_sample_fmt(f->format);
   ch=f->ch_layout.nb_channels;
   for (int c=0;c<ch;c++) for (int i=0;i<f->nb_samples;i++) {
    const uint8_t *d=f->extended_data[planar ? c : 0];
    int at=planar ? i : i*ch+c;
    double v=fmt==AV_SAMPLE_FMT_FLT ? ((const float *)d)[at] : fmt==AV_SAMPLE_FMT_S32 ? ((const int32_t *)d)[at]/2147483648.0 :
             fmt==AV_SAMPLE_FMT_S16 ? ((const int16_t *)d)[at]/32768.0 : 1;
    if (fabs(v)>*peak) *peak=fabs(v);
   }
  }
 }
 av_frame_free(&f); av_packet_free(&k); avcodec_free_context(&x);
 return ch;
}
static uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0]<<24|(uint32_t)p[1]<<16|(uint32_t)p[2]<<8|p[3]; }
/* XBR channel sets of an HRA AU (0 without XBR). */
static unsigned xbr_sets(const uint8_t *p,unsigned n) {
 for (unsigned i=0;i+5<=n;i++) if (rd32(p+i)==0x655e315eu) return (p[i+4]&3u)+1;
 return 0;
}
/* AU lengths from the sync headers alone, independent of Helper's parsers. */
static unsigned real_au_len(const uint8_t *p,unsigned n) {
 if (n>=8 && p[0]==0x0b && p[1]==0x77) return ub_dd_bytes(p,n);
 if (n<16 || rd32(p)!=0x7ffe8001u) return 0;
 unsigned core=((rd32(p+4)>>4)&16383)+1;
 const uint8_t *e=p+core;
 if (core+9>n || rd32(e)!=0x64582025u) return core;
 return core+(((e[6]&31u)<<11)|e[7]<<3|e[8]>>5)+1;
}
/* Admit the real file with its channel layout and scan to the last AU.
 * Check every AU of a later second byte for byte. FFmpeg must decode
 * the FILL frames to zero in exactly the channels present in the
 * original file. */
static void real_one(const char *name,int channels,int64_t seek) {
 if (!getenv("UB820_AUDIO_CORPUS")) { printf("%s skipped: set UB820_AUDIO_CORPUS\n",name); return; }
 unsigned size=long_file(name);
 static uint32_t off[16384];
 unsigned n=0,at=0;
 /* A copy from byte 0 of a recording starts at its first three chained frames. */
 for (;at<size;at++) {
  unsigned a=real_au_len(content+at,size-at), b=a ? real_au_len(content+at+a,size-at-a) : 0;
  if (b && real_au_len(content+at+a+b,size-at-a-b)) break;
 }
 while (at<size && n+1<sizeof off/sizeof *off) {
  unsigned len=real_au_len(content+at,size-at);
  if (!len || len>size-at) break;
  off[n++]=at; at+=len;
 }
 off[n]=at;
 CHECK(at==size && n>=60);
 struct ub_aud_plan *p=NULL;
 int why=admit(name,size,&p);
 CHECK(!why && p);
 if (!p) { printf("%s refused %d\n",name,why); return; }
 while (ub_aud_io_pass(&aud)) {}
 int dolby=p->coding==0x81;
 unsigned ticks=dolby ? 2880 : 960;
 enum AVCodecID id=dolby ? AV_CODEC_ID_AC3 : AV_CODEC_ID_DTS;
 printf("%s coding=%x aus=%u end=%lld failed=%u\n",name,p->coding,n,(long long)p->end,p->failed);
 CHECK(!p->failed && p->presentation==6 && p->channels==channels && p->end==(int64_t)n*ticks);
 double peak;
 int real=decode_au(id,content+off[n/2],off[n/2+1]-off[n/2],&peak);
 printf("%s decoded channels=%d peak=%g\n",name,real,peak);
 CHECK(real==channels && peak>0);
 load(1,2); test_bind(0,p,0); put_plan(p); start(2);
 uint32_t h[3]={0};
 static uint8_t au[65536];
 io_auto=1;
 for (int fill=0;fill<2;fill++) {
  if (fill) p->failed=1;
  read_seg_at(seek+90000*fill,h);
  CHECK(n_pes>=20 && p->failed==fill);
  unsigned aus=0;
  for (unsigned i=0;i<n_pes;aus++) {
   unsigned j=i,len=0;
   for (;j<n_pes && pes_v[j].t==pes_v[i].t && len+pes_v[j].len<=sizeof au;j++) {
    memcpy(au+len,pes_v[j].es,pes_v[j].len);
    len+=pes_v[j].len;
   }
   int64_t k=pes_v[i].t/(int64_t)ticks;
   i=j;
   CHECK(!p->fmt->prepare(p,au,len));    /* Helper's own whole-AU checks, extensions included */
   if (!fill) { CHECK(k>=0 && k<(int64_t)n && len==off[k+1]-off[k] && !memcmp(au,content+off[k],len)); continue; }
   if (aus) continue;
   CHECK(decode_au(id,au,len,&peak)==channels && peak==0);
   CHECK(xbr_sets(au,len)==xbr_sets(content+off[0],off[1]-off[0]));
  }
  CHECK(aus>=20);
 }
 io_auto=0;
}
/* Raw DD+ 7.1 (620-byte independent + 488-byte dependent syncframes)
 * cut one byte in: its first whole syncframe is a dependent substream.
 * The stream starts at the next independent one, 1107, and plays. */
static void cut_eac3(void) {
 unsigned size=long_file("real.71cut.eac3");
 struct ub_aud_plan *p=NULL;
 start_lines=0;
 CHECK(!admit("real.71cut.eac3",size,&p) && p && start_lines==1 && strstr(start_log,"at byte 1107"));
 if (!p) return;
 while (ub_aud_io_pass(&aud)) {}
 CHECK(p->coding==0x84 && !p->failed && p->end==(int64_t)(size-1107)/1108*480);
 put_plan(p);
}
/* A container's bytes are the child's: the raw start search never
 * runs over them (mkvmerge laces the AC-3 frames of this MKA). */
static void laced_mka(void) {
 unsigned size=long_file("real.50.mka");
 struct ub_aud_want w={.boot=1,.owner=2,.rev=3,.load=4,.media=tmedia,.media_gen=3,.size=size,.pcm=1,
                       .path_len=11,.path="real.50.mka"};
 start_lines=0;
 uint32_t id=ub_aud_plan_post(&aud,&w);
 struct ub_aud_plan *p=NULL;
 int why=-1,rc=0;
 for (unsigned i=0;i<64 && !rc;i++) { ub_aud_io_pass(&aud); rc=ub_aud_plan_take(&aud,id,&p,&why,(uint8_t[32]){0}); }
 CHECK(rc==1 && !why && p && p->decoded && !start_lines);
 if (p) put_plan(p);
 while (ub_aud_io_pass(&aud)) {}
 reap_source();
}
/* PCM from an elementary coded file that does not start on a frame: the child opens it at its first whole
 * frame, as the native path starts (one recording has 195 bytes before its first frame; the
 * DD+ and DTS copies cut one byte in). */
static void pcm_lead(void) {
 static const char *const names[]={"real.21raw.ac3","real.71cut.eac3","real.hra61cut.dts"};
 for (unsigned k=0;k<3;k++) {
  if (!getenv("UB820_AUDIO_CORPUS")) return;   /* both are cut from the corpus (flac_fixture.py) */
  unsigned size=long_file(names[k]);
  struct ub_aud_want w={.boot=1,.owner=2,.rev=3,.load=4,.media=tmedia,.media_gen=3,.size=size,.pcm=1};
  w.path_len=(uint16_t)strlen(names[k]); memcpy(w.path,names[k],w.path_len);
  w.edit.v[4]=1; w.edit.v[7]=1;
  start_lines=0;
  uint32_t id=ub_aud_plan_post(&aud,&w);
  struct ub_aud_plan *p=NULL;
  int why=-1,rc=0;
  for (unsigned i=0;i<64 && !rc;i++) { ub_aud_io_pass(&aud); rc=ub_aud_plan_take(&aud,id,&p,&why,(uint8_t[32]){0}); }
  CHECK(rc==1 && !why && p && p->decoded && !p->coded && start_lines==1);
  if (k==2) CHECK(aud.io->lead>2011); /* skip the HD part of the cut core */
  if (p) put_plan(p);
  while (ub_aud_io_pass(&aud)) {}
  reap_source();                     /* the child ends cleanly */
 }
}
/* Recall the FLAC track in multi.mkv with RED while the film plays past its last video cue.
 * Advance the simulated clock with the child's input at the measured stick rate of 8.9 MB/s
 * plus 0.5 ms per decoded packet (an assumed cost). The recall plays once the second at the clock is there. */
static uint64_t big_file(const char *);
static struct ub_aud_plan *admit_why(const char *,uint64_t,int64_t,int *);
static unsigned chase(const char *name,uint64_t size,uint64_t token,int64_t pick,uint64_t *bytes,int64_t *late,uint64_t *jump) {
 struct ub_aud_want w={.boot=1,.owner=2,.rev=3,.load=4,.media=tmedia,.media_gen=3,.size=size,.token=token,
                       .position=pick,.path_len=strlen(name)};
 memcpy(w.path,name,w.path_len);
 uint64_t pk=*ub_test_packets;
 uint32_t id=ub_aud_plan_post(&aud,&w);
 struct ub_aud_plan *p=NULL;
 int why=-1,rc=0;
 for (unsigned i=0;i<64 && !rc;i++) { ub_aud_io_pass(&aud); rc=ub_aud_plan_take(&aud,id,&p,&why,(uint8_t[32]){0}); }
 CHECK(rc==1 && p && !why);
 if (!p) { reap_any(); return 99; }
 unsigned turns=0;
 int64_t x=pick;
 for (;turns<12;turns++) {
  x=pick+(int64_t)(bytes_in()*90000/8900000)+(int64_t)(*ub_test_packets-pk)*45;
  if (p->res.broken || covers(p,x) || !turn(p,x-UB_RES_BEHIND,0)) break;
 }
 *bytes=bytes_in(); *late=x-pick;
 /* Then a jump eight seconds ahead of the run: one seek. */
 uint64_t before=bytes_in();
 CHECK(!p->res.broken && warm(p,run_hi(p)+8*90000));
 *jump=bytes_in()-before;
 put_plan(p);
 reap_any();
 return turns;
}
static void cold_chase(void) {
 if (!getenv("UB820_CIN_CORPUS")) { printf("cold_chase skipped: set UB820_CIN_CORPUS\n"); return; }
 uint64_t size=big_file("multi.mkv"),bytes=0,jump=0;
 int64_t late=0;
 struct ub_aud_plan *p;
 uint32_t id;
 aud.host.waiting.tracks.n=0;
 CHECK(!admit_token("multi.mkv",size,0,&p,&id) && aud.host.waiting.tracks.n==2);
 uint64_t flac=ub_ai_token(aud.host.waiting.tracks.row[0]);
 ub_aud_plan_take(&aud,id,NULL,NULL,NULL);
 reap_any();
 static const int64_t at[]={120,346};
 for (unsigned i=0;i<2;i++) {
  unsigned turns=chase("multi.mkv",size,flac,at[i]*90000,&bytes,&late,&jump);
  printf("cold_chase L at %lld s: %u turns, %llu bytes in, plays %.2f s after the pick; 8 s ahead: %llu bytes\n",
         (long long)at[i],turns,(unsigned long long)bytes,late/90000.,(unsigned long long)jump);
  CHECK(turns<=4 && late<=5*90000 && jump<=4u<<20);
 }
 /* A film with cues throughout keeps its cheap seek: the native recall reads its cue's cluster, not the file. */
 size=big_file("long.mkv");
 int why;
 p=admit_why("long.mkv",size,346*90000,&why);
 CHECK(p && !why);
 printf("cold_chase Long at 346 s: %llu bytes in\n",(unsigned long long)bytes_in());
 CHECK(bytes_in()<=2u<<20);
 if (p) put_plan(p);
 reap_any();
 /* The same through the decoder (PCM): its first seek comes before the cues are read, on the video cues. */
 struct ub_aud_want w={.boot=1,.owner=2,.rev=3,.load=4,.media=tmedia,.media_gen=3,.size=size,.pcm=1,
                       .position=346*90000,.path_len=8,.path="long.mkv"};
 id=ub_aud_plan_post(&aud,&w);
 p=NULL; why=-1;
 for (unsigned i=0,rc=0;i<64 && !rc;i++) { ub_aud_io_pass(&aud); rc=ub_aud_plan_take(&aud,id,&p,&why,(uint8_t[32]){0}); }
 printf("cold_chase Long PCM at 346 s: %llu bytes in\n",(unsigned long long)bytes_in());
 CHECK(p && !why && p->decoded && bytes_in()<=2u<<20);
 if (p) {
  /* Then eight seconds ahead of what was read, where the audio read stops and a video cue is nearer: the seek
   * takes the nearer of the two in the file, never one further back than the cue. */
  uint64_t before=bytes_in();
  CHECK(warm(p,run_hi(p)+8*90000));
  printf("cold_chase Long PCM 8 s ahead: %llu bytes\n",(unsigned long long)(bytes_in()-before));
  CHECK(bytes_in()-before<=512u<<10);   /* from the nearer video cue, not from where the audio read ended */
  put_plan(p);
 }
 reap_any();
}
/* Real captures with a damaged or cut tail play through on PCM to an end, as on the native route; a failed read
 * still ends the run there. The film plays from second "from" to "until". */
static struct ub_aud_plan *want_pcm(const char *name,uint64_t size,int64_t position,int *why) {
 struct ub_aud_want w={.boot=1,.owner=2,.rev=3,.load=4,.media=tmedia,.media_gen=3,.size=size,.pcm=1,
                       .position=position,.path_len=strlen(name)};
 memcpy(w.path,name,w.path_len);
 w.edit.v[7]=1;
 uint32_t id=ub_aud_plan_post(&aud,&w);
 struct ub_aud_plan *p=NULL;
 int rc=0;
 *why=-1;
 for (unsigned i=0;i<64 && !rc;i++) { ub_aud_io_pass(&aud); rc=ub_aud_plan_take(&aud,id,&p,why,(uint8_t[32]){0}); }
 return rc==1 ? p : NULL;
}
static int64_t pcm_walk(const char *name,int from,int until,int stick_gone) {
 int why;
 struct ub_aud_plan *p=want_pcm(name,big_file(name),from*90000,&why);
 CHECK(p && !why);
 if (!p) { reap_any(); return -2; }
 while (scan_turn(&aud)) {}   /* the file's index, as far as it is whole: a jump waits for it */
 pread_fails=stick_gone;
 for (int x=from;x<=until;x++) while (turn(p,(int64_t)x*90000,0)) {}
 pread_fails=0;
 int64_t end=p->res.broken && !p->end?-1:p->end;
 put_plan(p);
 while (ub_aud_io_pass(&aud)) {}
 if (end<0) reap_any(); else reap_source();
 printf("%s on PCM from %d s: end %.3f s\n",name,from,end/90000.);
 return end;
}
static void damage_end(void) {
 if (!getenv("UB820_AUDIO_CORPUS")) { printf("damage_end skipped: set UB820_AUDIO_CORPUS\n"); return; }
 CHECK(pcm_walk("tnd.ac3",120,140,0)>=(int64_t)(134.53*90000));        /* past its last whole frame (134.528 s) */
 CHECK(pcm_walk("pulldown.ac3",135,152,0)>=(int64_t)(147.95*90000));
 CHECK(pcm_walk("btg.ac3",95,110,0)>=(int64_t)(106.5*90000));
 CHECK(pcm_walk("tnd.ac3",120,140,1)==-1);
}
/* The stick fails inside the child's INPUT pull: bdv states the failed read (an INPUT error reply) before it
 * closes the lane, so the child ends with its failure exit (test_source: 1; the real child: 72). A revocation
 * alone ends it cleanly (reap_source). */
static void read_failure_stated(void) {
 int why;
 reset(); stick_begin();
 unsigned size=fixture("Film.flac",16);
 stick_end();
 struct ub_aud_plan *p=want_pcm("Film.flac",size,0,&why);
 CHECK(p && !why);
 if (!p) { reap_any(); return; }
 pread_fails=1;
 for (int x=1;x<=200 && !p->res.broken;x+=7) turn(p,(int64_t)x*90000,1);
 pread_fails=0;
 CHECK(p->res.broken && !lane_on());
 put_plan(p);
 while (ub_aud_io_pass(&aud)) {}
 int status=0;
 if (child>0) { CHECK(waitpid(child,&status,0)==child && WIFEXITED(status) && WEXITSTATUS(status)==1); child=0; }
 else CHECK(0);
 for (int reply=3;reply<=4;reply++) {
  p=want_pcm("Film.flac",size,0,&why);
  CHECK(p && !why);
  if (!p) { reap_any(); return; }
  struct ub_aud_raw *r=p->ctx;
  aud.io->cache_len=0;
  uint8_t data[8];
  CHECK(stream_input(r,0,8,data)==1 && r->drawn);
  fault=reply;
  CHECK(turn(p,7*90000,1) && !fault && r->lost && p->failed && !r->lane && !aud.io->cache_len);
  put_plan(p);
  while (ub_aud_io_pass(&aud)) {}
  reap_source();
 }
}
/* A call revoked by a newer pick is still open in the child. Nothing may follow it on the lane, which closes: the child would take it
 * for the answer to its INPUT and end with its failure exit. */
static void muted_in_call(void) {
 int why;
 reset(); stick_begin();
 unsigned size=fixture("Film.flac",16);
 stick_end();
 struct ub_aud_plan *p=want_pcm("Film.flac",size,0,&why);
 CHECK(p && !why);
 if (!p) { reap_any(); return; }
 mute_plan=p;
 for (int x=1;x<=15 && mute_plan;x++) turn(p,(int64_t)x*90000,1);
 CHECK(!mute_plan && !lane_on() && !p->res.broken && !p->failed);
 while (ub_aud_io_pass(&aud)) {}
 CHECK(!aud.io->rings);
 put_plan(p);
 while (ub_aud_io_pass(&aud)) {}
 reap_source();
}
/* DTS-HD: the extension's own dialogue level counts, else its core's (version 7, five dB in this core). A level cut off
 * by the packet's end is the core's too. */
extern int test_dts_level(const uint8_t *,int);
static void dialogue_level_exss(void) {
 static uint8_t au[8192];
 static const int levels[]={-1,4,0,31};
 for (unsigned i=0;i<sizeof levels/sizeof *levels;i++) {
  const unsigned n=2012;
  xg_level=levels[i];
  unsigned total=xg_frame(au,0);
  xg_level=-1;
  au[12]|=5;
  struct ub_aud_xll h;
  CHECK(ub_exss(au,au+n,&h)==total && h.dialogue==(levels[i]<0 ? UB_EXSS_NO_LEVEL : levels[i]));
  CHECK(test_dts_level(au,(int)total)==(levels[i]<0 ? 5 : levels[i]));
  CHECK(test_dts_level(au,(int)n+20)==5 && test_dts_level(au,(int)n)==5);
 }
}
/* ---- the original stays the choice and PCM plays: the outputs or this file need it ------------------------------- */
#define AUTO_PLAN(p) ((p) && (p)->decoded && !(p)->coded && ((p)->objects&UB_AI_AUTO_PCM))
/* The second at title second t of a decoded plan. */
static int pcm_second(struct ub_aud_plan *p,int t,uint8_t *out,size_t cap) {
 struct ub_aud_raw *r=p->ctx;
 unsigned second=r->cbr.au_bytes*200;
 while (ub_aud_io_pass(&aud)) {}
 return second<=cap && warm(p,(int64_t)t*90000) && pcm_at(p,(uint64_t)t*second,second,out) ? (int)second : 0;
}
static void drop_plan(struct ub_aud_plan *p) {
 if (p) put_plan(p);
 while (ub_aud_io_pass(&aud)) {}
 reap_any();
}
/* name as the original at second t, on a TV or receiver with these table words: PCM is that of an explicit PCM pick. */
static void auto_one(const char *name,int t,uint32_t word,uint32_t truehd,uint32_t ddp,unsigned want) {
 static uint8_t a[2304000],b[2304000];
 int why,n=0;
 uint64_t size=big_file(name);
 out.table[0]=word; out.table[0x4d]=truehd; out.table[0x39]=ddp;
 struct ub_aud_plan *p=admit_why(name,size,(int64_t)t*90000,&why);
 CHECK(p && !why && !out.bad);
 if (!p) { reap_any(); return; }
 printf("auto %s word=%x truehd=%x ddp=%x: decoded=%u coded=%u objects=%x\n",name,word,truehd,ddp,p->decoded,p->coded,p->objects);
 CHECK((p->objects&(UB_AI_AUTO_PCM|UB_AI_AUTO_FILE|UB_AI_FOLD))==want);
 if (want==(UB_AI_AUTO_PCM|UB_AI_FOLD)) CHECK(((struct ub_aud_raw *)p->ctx)->cbr.channels==2 && p->channels==2);
 if (!(want&UB_AI_AUTO_PCM)) { CHECK(!p->decoded || p->coded); drop_plan(p); return; }
 CHECK(AUTO_PLAN(p) && (p->objects&UB_AI_PCM));
 CHECK((n=pcm_second(p,t,a,sizeof a))>0);
 drop_plan(p);
 size=big_file(name);
 out.table[0]=word; out.table[0x4d]=truehd; out.table[0x39]=ddp;
 p=want_pcm(name,size,(int64_t)t*90000,&why);
 CHECK(p && !why && !(p->objects&UB_AI_AUTO_PCM));
 if (!p) { reap_any(); return; }
 CHECK(pcm_second(p,t,b,sizeof b)==n && !memcmp(a,b,(size_t)n));
 drop_plan(p);
}
enum { AVR=1u<<17|1u<<15, TV=0x0001a103 };   /* TV: the recorded one, DD+ and no TrueHD */
static void auto_outputs(void) {
 if (!getenv("UB820_AUDIO_CORPUS")) { printf("auto_outputs skipped: set UB820_AUDIO_CORPUS\n"); return; }
 auto_one("thd20.thd",20,AVR,0x14,4,0);                       /* a raw file, 48 kHz */
 auto_one("thd20.thd",20,TV,0,4,UB_AI_AUTO_PCM);
 auto_one("thd20.thd",20,AVR|1u<<8,0x14,4,0);                 /* only stereo PCM goes in, and the file is stereo */
 auto_one("crash.mka",30,AVR,0x14,4,0);                       /* a container's track, 96 kHz */
 auto_one("crash.mka",30,AVR,4,4,UB_AI_AUTO_PCM);
 auto_one("crash.mka",0,AVR,4,4,UB_AI_AUTO_PCM);             /* its first sample is the file's first */
 auto_one("ddp71.mka",10,TV,0,4,UB_AI_FOLD);                  /* DD+ without a core: the original plays, its PCM would be ours */
 auto_one("ddp71.mka",10,AVR,0,4,0);
 auto_one("ddp71.mka",10,TV&~(1u<<15),0,4,UB_AI_AUTO_PCM|UB_AI_FOLD);
 auto_one("joc.ec3",10,TV&~(1u<<15),0,4,UB_AI_AUTO_PCM|UB_AI_FOLD);
}
/* Every other family has a form each output takes, so nothing asks: a DD+ pair with its AC-3 core, AC-3, DTS-HD. */
static void auto_not_asked(void) {
 if (!getenv("UB820_AUDIO_CORPUS")) { printf("auto_not_asked skipped: set UB820_AUDIO_CORPUS\n"); return; }
 static const char *const names[]={"check.mkv","real.50.ac3","movement.mka"};
 for (unsigned i=0;i<6;i++) {
  int why;
  uint64_t size=big_file(names[i/2]);
  if (i&1) out.table[0]=TV; else out.info=0x8809;             /* no sink at all */
  while (ub_aud_io_pass(&aud)) {}
  struct ub_aud_plan *p=admit_why(names[i/2],size,0,&why);
  CHECK(p && !why && !(p->objects&UB_AI_AUTO_PCM) && (!p->decoded || p->coded) && !((struct ub_aud_raw *)p->ctx)->asked && !(p->objects&UB_AI_FOLD)==!(i&1));
  drop_plan(p);
  if (!(i&1)) continue;
  out.table[0]=0x0002a13f;                                    /* a Setup row changed, without an event */
  p=admit_why(names[i/2],size,0,&why);
  CHECK(p && !why && !(p->objects&UB_AI_FOLD));
  drop_plan(p);
 }
}
/* A sync file with cuts plays as PCM on every output, a receiver included, raw and from a container; a fixed offset
 * keeps the original. */
static void cuts_play_pcm(void) {
 if (!getenv("UB820_AUDIO_CORPUS")) { printf("cuts_play_pcm skipped: set UB820_AUDIO_CORPUS\n"); return; }
 static const char *const names[]={"real.50.ac3","ddp71.mka"};
 static uint8_t cut[2304000],plain[2304000];
 for (unsigned i=0;i<2;i++) for (int rows=1;rows<3;rows++) {
  int why=-1,rc=0,n;
  struct ub_aud_want w={.boot=1,.owner=2,.rev=3,.load=4,.media_gen=3,.path_len=strlen(names[i])};
  w.size=big_file(names[i]); w.media=tmedia;
  memcpy(w.path,names[i],w.path_len);
  w.edit.v[9]=1; w.edit.map[1]=(uint8_t)rows;
  ub_bus_put32(w.edit.map+6,500);
  ub_bus_put32(w.edit.map+10,5000); ub_bus_put32(w.edit.map+14,2500);   /* from 5 s on, 2 s more */
  uint32_t id=ub_aud_plan_post(&aud,&w);
  struct ub_aud_plan *p=NULL;
  for (int k=0;k<64 && !rc;k++) { ub_aud_io_pass(&aud); rc=ub_aud_plan_take(&aud,id,&p,&why,(uint8_t[32]){0}); }
  CHECK(rc==1 && p && !why);
  if (!p) { reap_any(); return; }
  if (rows==1) { CHECK(!(p->objects&UB_AI_AUTO_PCM) && (!p->decoded || p->coded) && p->d90>=45000); drop_plan(p); continue; }
  CHECK(AUTO_PLAN(p) && (p->objects&UB_AI_AUTO_FILE));
  CHECK((n=pcm_second(p,12,cut,sizeof cut))>0);
  drop_plan(p);
  p=want_pcm(names[i],big_file(names[i]),0,&why);
  CHECK(p && !why);
  /* title second 12.5 plays what the file has at second 10 */
  if (p) { CHECK(pcm_second(p,10,plain,sizeof plain)==n && !memcmp(cut+n/2,plain,(size_t)n/2)); drop_plan(p); }
 }
}
/* The first unit of a container's track has no original form here (AC-3 at 44.1 kHz): PCM plays it, nothing refuses. */
static void container_unqualified_pcm(void) {
 int why;
 uint64_t size=big_file("rate44.mka");
 struct ub_aud_plan *p=admit_why("rate44.mka",size,0,&why);
 CHECK(p && !why && AUTO_PLAN(p) && (p->objects&UB_AI_AUTO_FILE));
 drop_plan(p);
}
/* Real files on outputs that change: PCM (auto) and the original call for each other, the next pick follows and takes
 * the raw file's index over; an event asks the sink once. */
static void again_real(void) {
 if (!getenv("UB820_AUDIO_CORPUS")) { printf("again_real skipped: set UB820_AUDIO_CORPUS\n"); return; }
 static const char *const names[]={"thd20.thd","ddp71.mka","joc.ec3"};
 ub_original_hdmi_event=f_hdmi_event;
 for (unsigned i=0;i<3;i++) {
  int why;
  uint64_t size=big_file(names[i]);
  out.table[0]=0;
  struct ub_aud_plan *p=admit_why(names[i],size,0,&why),*q;
  CHECK(AUTO_PLAN(p) && !why);
  if (!p) { reap_any(); return; }
  while (ub_aud_io_pass(&aud)) {}
  int asked=out.asked;
  CHECK(!p->again && asked);
  out.table[0]=AVR; ub_hook_hdmi_event(&aud);
  while (ub_aud_io_pass(&aud)) {}
  CHECK(p->again==1 && out.asked==asked+1);
  q=admit_why(names[i],size,0,&why);
  CHECK(q && !why && !(q->objects&UB_AI_AUTO_PCM) && (!q->decoded || q->coded) && !q->again);
  if (i!=1) CHECK(q && q->end>0);                               /* the index, whole already */
  if (p) put_plan(p);
  while (ub_aud_io_pass(&aud)) {}
  asked=out.asked;
  out.table[0]=0; ub_hook_hdmi_event(&aud);
  while (ub_aud_io_pass(&aud)) {}
  CHECK(q && q->again==1 && out.asked==asked+1);
  drop_plan(q);
 }
 /* No answer yet: every pick asks. */
 uint64_t size=big_file("joc.ec3");
 out.start=1;
 for (int k=1;k<3;k++) {
  int why;
  struct ub_aud_plan *p=admit_why("joc.ec3",size,0,&why);
  CHECK(p && !why && !p->decoded && out.asked==k+1);
  drop_plan(p);
 }
}
/* A raw file damaged in its middle plays on in PCM. The original would end there, so a new receiver changes nothing. */
static void original_break_keeps_pcm(void) {
 if (!getenv("UB820_AUDIO_CORPUS")) { printf("original_break_keeps_pcm skipped: set UB820_AUDIO_CORPUS\n"); return; }
 ub_original_hdmi_event=f_hdmi_event;
 for (int damaged=0;damaged<2;damaged++) {
  int why;
  char path[512];
  snprintf(path,sizeof path,"%sjoc.ec3",base);
  FILE *f=fopen(path,"rb");
  unsigned size=f?(unsigned)fread(content,1,2u<<20,f):0, at=0;
  CHECK(size==2u<<20);
  if (!size) return;
  fclose(f);
  if (damaged) { while (at<size/2) at+=(((unsigned)content[at+2]&7)<<8|content[at+3])*2+2; memset(content+at,0x55,64); }
  reset(); stick_begin(); stick_file("joc.ec3",content,size,0); stick_end();
  out.table[0]=0;
  struct ub_aud_plan *p=admit_why("joc.ec3",size,0,&why);
  CHECK(AUTO_PLAN(p) && !why);
  if (!p) { reap_any(); return; }
  while (ub_aud_io_pass(&aud)) {}
  struct ub_aud_raw *r=p->ctx;
  CHECK(r->index && r->index->stop && (r->index->scan.at!=walk_end(r))==damaged);
  out.table[0]=TV&~(1u<<15); ub_hook_hdmi_event(&aud);
  while (ub_aud_io_pass(&aud)) {}
  CHECK(p->again==1);                                         /* PCM again, as this TV needs it: damage is no reason against that */
  int asked=out.asked;
  out.table[0]=AVR; ub_hook_hdmi_event(&aud);
  while (ub_aud_io_pass(&aud)) {}
  CHECK(p->again==!damaged && out.asked==asked+1);
  drop_plan(p);
 }
}
/* Setup's row for the second cable changes the table without an event: every start takes the table of its own time. */
static void form_each_start(void) {
 int why;
 reset(); stick_begin(); unsigned size=fixture("Film.flac",16); stick_end();
 for (int k=0;k<3;k++) {
  out.table[0]=k==1?0x0002a13f:TV;
  struct ub_aud_plan *p=want_pcm("Film.flac",size,0,&why);
  CHECK(p && !why && ((struct ub_aud_raw *)p->ctx)->form==(k==1?0:3) && !(p->objects&UB_AI_FOLD));   /* a stereo file is not ours */
  drop_plan(p);
 }
 /* An unlabelled dub keeps its source count through receiver -> TV -> receiver. */
 for (unsigned ch=6;ch<=8;ch+=2) {
  reset(); stick_begin();
  unsigned bytes=ch*3*48000;
  size=wav(content,ch,48000,24,0,0,bytes,bytes);
  stick_file("Dub.wav",content,size,0); stick_end();
  ub_original_hdmi_event=f_hdmi_event;
  out.table[0]=AVR;
  for (int leg=0;leg<3;leg++) {
   struct ub_aud_plan *p=want_pcm("Dub.wav",size,0,&why);
   CHECK(p && !why && p->channels==(leg==1 ? 2 : ch) && !!(p->objects&UB_AI_FOLD)==(leg==1));
   if (!p) { reap_any(); return; }
   CHECK(((struct ub_aud_raw *)p->ctx)->cbr.channels==(leg==1?2:ch));
   if (leg<2) {
    out.table[0]=leg?AVR:TV;
    ub_hook_hdmi_event(&aud);
    while (ub_aud_io_pass(&aud)) {}
    CHECK(p->again);
   }
   drop_plan(p);
  }
 }
}
/* A pick past a decoded file's known end publishes its plan, and the position check ends it (ENDED), as on the
 * native route: never a format refusal, never a child exit. */
static void past_end(void) {
 int why;
 struct ub_ac_view v={.x=3600*90000,.clock_valid=1};
 reset(); stick_begin();
 unsigned size=fixture("Film.flac",16);
 stick_end();
 struct ub_aud_plan *p=admit_why("Film.flac",size,v.x,&why);
 CHECK(p && !why && p->end>0 && p->end<=v.x && position_at(p,&v)==-1);
 if (p) put_plan(p);
 while (ub_aud_io_pass(&aud)) {}
 reap_source();
 /* A decoded WAV has no packets to seek through past the declared samples. */
 reset(); stick_begin();
 size=stick_wav("Film.wav",2400,1,0);
 stick_end();
 p=want_pcm("Film.wav",size,v.x,&why);
 CHECK(p && !why && p->end==2400*450 && position_at(p,&v)==-1 && bytes_in()<size/4);
 if (p) put_plan(p);
 while (ub_aud_io_pass(&aud)) {}
 reap_source();
 if (!getenv("UB820_AUDIO_CORPUS")) return;
 v.x=140*90000;
 p=want_pcm("tnd.ac3",big_file("tnd.ac3"),v.x,&why);
 CHECK(p && !why);                               /* its index came first */
 while (ub_aud_io_pass(&aud)) {}
 CHECK(p && !why && p->end>0 && p->end<=v.x && position_at(p,&v)==-1);
 if (p) put_plan(p);
 while (ub_aud_io_pass(&aud)) {}
 reap_source();
}
/* The native cinema route past a film's last video cue: once the demuxer has read the audio there, a jump a few
 * seconds ahead seeks on the audio it read, not from the last video cue (the decoded route's rule, one place). */
static void coded_cue(void) {
 if (!getenv("UB820_AUDIO_CORPUS")) { printf("coded_cue skipped: set UB820_AUDIO_CORPUS\n"); return; }
 int why;
 uint64_t size=big_file("latecue.mkv");
 struct ub_aud_plan *p=admit_why("latecue.mkv",size,250*90000,&why);
 CHECK(p && !why && p->coded);
 if (!p) { reap_any(); return; }
 uint64_t before=bytes_in();
 CHECK(warm(p,run_hi(p)+8*90000));
 printf("coded_cue: admitted at 250 s with %llu bytes in; 8 s ahead: %llu bytes\n",
        (unsigned long long)before,(unsigned long long)(bytes_in()-before));
 CHECK(bytes_in()-before<=2u<<20);   /* limit the extra read to 2 MiB instead of rereading 95 MB from the last video cue */
 put_plan(p);
 reap_any();
}
/* An interleaved high-bitrate film read for its audio: the demuxer skips the video between audio blocks. A read it
 * skipped to fetches its own span, not a window of the video after it. */
static void read_ahead(void) {
 int why;
 uint64_t size=big_file("interleaved.mkv");
 struct ub_aud_plan *p=admit_why("interleaved.mkv",size,2*90000,&why);
 CHECK(p && !why && p->decoded);
 if (!p) { reap_any(); return; }
 while (run_hi(p)<8*90000 && turn(p,2*90000,0)) {}
 const struct lane *l=lane_on();
 CHECK(l && covers(p,2*90000));
 if (l) printf("read_ahead: %llu bytes from the stick for %llu bytes read (%.2fx)\n",(unsigned long long)l->disk_bytes,
        (unsigned long long)l->input_bytes,(double)l->disk_bytes/(l->input_bytes?l->input_bytes:1));
 CHECK(l && l->disk_bytes<=3*l->input_bytes);
 put_plan(p);
 while (ub_aud_io_pass(&aud)) {}
 reap_source();
}
static void real_ac3(void) {
 if (getenv("UB820_AUDIO_CORPUS")) { cut_eac3(); laced_mka(); }
 real_one("real.50.ac3",5,20*90000);     /* 3/2 without LFE, DVD */
 real_one("real.50dvb.ac3",5,20*90000);  /* the same layout from a broadcast encoder, bsid 6 */
 real_one("real.21.ac3",3,20*90000);     /* 2/0 with LFE */
 real_one("real.31.ac3",4,0);            /* 3/1: two seconds */
 real_one("real.50dvbraw.ac3",5,20*90000); /* the broadcast copy from byte 0: 1104 bytes before the first whole frame */
 real_one("real.21raw.ac3",3,20*90000);  /* 195 bytes before the first whole frame */
}
static void real_dts(void) {
 real_one("real.ma61.dts",7,3*90000);    /* XCh core, XLL in two channel sets */
 real_one("real.hra61.dts",7,3*90000);   /* XCh core, XBR in two channel sets */
 /* Above the native rates, the complete track still plays as PCM. */
 if (!getenv("UB820_AUDIO_CORPUS")) return;
 const char *names[]={"real.xll_51_16_192_768_0.dts","real.x96_xch_61_24_96_3840.dts"};
 for (unsigned i=0;i<2;i++) {
  unsigned size=long_file(names[i]);
  struct ub_aud_plan *p=admit_at(names[i],size,0);
  CHECK(AUTO_PLAN(p) && (p->objects&UB_AI_AUTO_TRACK));
  if (p) drop_plan(p); else reap_any();
 }
}
/* ---------------------------------------------------------------- container bitstreams */

/* A known end that the plan's shift puts at or before the title's start
 * is an end at once (1), never "unknown" (0). */
static void plan_end_shift(void) {
 struct ub_aud_plan p={.end=90000,.d90=-90000,.ticks=450};
 stocked(&p,0,1000,0);
 struct ub_ac_view v={.clock_valid=1,.x=45000};
 CHECK(ub_aud_end(&p)==1 && position_at(&p,&v)==-1);
 p.d90=45000;
 CHECK(ub_aud_end(&p)==135000 && position_at(&p,&v)==1);
 p.end=0;
 CHECK(!ub_aud_end(&p));
}

/* One large file alone on a stick of 4 KiB clusters in one run. Its bytes
 * go straight into the image file (fat32_image.h keeps a sector list). */
static uint64_t big_file(const char *name) {
 char path[512],dev[160];
 struct stat st;
 snprintf(path,sizeof path,"%s%s",base,name);
 int src=open(path,O_RDONLY);
 CHECK(src>=0 && !fstat(src,&st));
 if (src<0) return 0;
 uint64_t n=(uint64_t)st.st_size,done=0;
 reset();
 stick_sectors=(uint32_t)(n>>9)+(1u<<20); stick_spc=8;
 stick_begin();
 uint32_t first=0,prev=0;
 for (uint64_t at=0;at<n;at+=4096) {
  uint32_t c=fat_alloc(&fv);
  if (prev) fat_set(&fv,prev,c); else first=c;
  prev=c;
 }
 fat_entry(&fv,fv.root,"F0000001DAT",name,0x20,first,(uint32_t)n);
 stick_end();
 stick_sectors=STICK_SECTORS; stick_spc=1;
 tpath(dev,sizeof dev,"/dev/sda");
 int dst=open(dev,O_WRONLY);
 static uint8_t buf[1u<<20];
 const char *what="open";
 errno=0;
 /* A fixture can cross filesystems. Resume at the last byte actually written. */
 while (dst>=0 && done<n) {
  size_t take=n-done<sizeof buf ? (size_t)(n-done) : sizeof buf;
  ssize_t k=TEMP_FAILURE_RETRY(pread(src,buf,take,(off_t)done));
  what="read";
  if (k>0) what="write", k=TEMP_FAILURE_RETRY(pwrite(dst,buf,(size_t)k,(off_t)(fat_clba(&fv,first)*512+done)));
  if (k<=0) break;
  done+=(uint64_t)k;
 }
 /* the cause belongs to the first FAIL line: the mutation runner keeps no other */
 if (done!=n) printf("FAIL audio_test: case %s: %s: %s after %llu of %llu bytes: %s\n",ub_case_now ? ub_case_now : "setup",name,what,
                     (unsigned long long)done,(unsigned long long)n,errno ? strerror(errno) : "the file ends");
 int copied=dst>=0 && !close(dst) && done==n;
 close(src);
 CHECK(copied);
 return copied ? n : 0;
}
/* One AU of a reference elementary stream from its own sync headers
 * (TrueHD length word; Dolby syncframes with their dependent substreams;
 * DTS core plus ExSS), independent of Helper's grammar. */
static unsigned ref_len(int thd,const uint8_t *p,uint64_t left) {
 if (left<8) return 0;
 if (thd) return ((p[0]&15u)<<8|p[1])*2u;
 unsigned len=real_au_len(p,left<65536 ? (unsigned)left : 65536),more;
 while (p[0]==0x0b && len && left-len>=6 && p[len]==0x0b && p[len+1]==0x77 && p[len+5]>>3>10 && p[len+2]>>6==1 &&
        (more=ub_dd_bytes(p+len,6))) len+=more;
 return len;
}
/* The EP of title time t through the reader (P parts of 30 s). */
static void title_seg(int64_t t,unsigned P,uint32_t *h) {
 struct ub_clip_geom g;
 struct ub_clip_seg sg;
 uint8_t v[4];
 uint32_t u0,n;
 n_pes=0;
 for (uint32_t k=0;k<P;k++) {
  if (ub_aud_load_geom(&aud,aud.cur,k,&g,v)) return;
  for (uint32_t s=0;s<g.segs;s++) {
   ub_clip_seg_of(&g,s,0,&sg);
   if (t<sg.lo || t>=sg.hi) continue;
   if (!h[k]) h[k]=open_r(0,k);
   seg_units(k,s,&u0,&n);
   /* In reads of 32 units, the worker's own turn between them as its
    * thread takes it: a turn may change the span only between chunks. */
   memset(av_mem,0,(size_t)n*UB_CLIP_UNIT_BYTES);
   av_base=u0*32u;
   script=serve_always;
   for (uint32_t u=u0;u<u0+n;u+=32) {
    uint32_t c=u0+n-u<32 ? u0+n-u : 32;
    uint64_t ret;
    CHECK(!read_at(h[k],u*32u,c*UB_CLIP_UNIT_BYTES,&ret) && ret==c*UB_CLIP_UNIT_BYTES);
    while (ub_aud_io_pass(&aud)) {}
   }
   script=0;
   parse_pes(n,k,0);
   return;
  }
 }
}
static void tempo_movie(void) {
 if (!getenv("UB820_AUDIO_CORPUS")) return;
 uint64_t size=big_file("anth.mkv");
 struct ub_aud_want w={.boot=1,.owner=2,.rev=1,.load=4,.media=tmedia,.media_gen=3,.pcm=1,
                       .size=size,.path_len=8,.path="anth.mkv",.position=5*90000};
 w.edit.v[5]=3; w.edit.v[6]=1; w.edit.v[9]=1;
 uint32_t id=ub_aud_plan_post(&aud,&w);
 struct ub_aud_plan *p=NULL;
 int why=-1,rc=0;
 for (unsigned i=0;i<64 && !rc;i++) { ub_aud_io_pass(&aud); rc=ub_aud_plan_take(&aud,id,&p,&why,(uint8_t[32]){0}); }
 CHECK(rc==1 && !why && p && !p->coded && p->st.priv[2]==0xb1);
 if (!p) { reap_any(); return; }
 load(11,2); test_bind(0,p,0); put_plan(p); start(2);
 uint32_t handles[11]={0};
 for (int k=0;k<3;k++) {
  int sec=(int[]){5,275,5}[k];
  for (int leg=0;leg<3;leg++) {
   io_auto=1;
   title_seg((sec+leg)*90000+45000,11,handles);
   io_auto=0;
   CHECK(n_pes>150 && !p->failed);
   unsigned sound=0;
   for (unsigned i=0;i<n_pes;i++) {
    struct pes *q=pes_v+i;
    CHECK(q->len==5764 && !memcmp(q->es,"\x16\x80\xb1\xc0",4));
    if (q->len==5764 && memcmp(q->es+4,(uint8_t[5760]){0},5760)) sound++;
   }
   printf("tempo_movie s=%d units=%u sound=%u failed=%d\n",sec+leg,n_pes,sound,p->failed);
   CHECK(sound>150);                                         /* the landing too */
  }
 }
 for (unsigned k=0;k<11;k++) if (handles[k]) ub_aud_close(&aud,handles[k]);
 reap_source();
}
static void edited_reader(void) {
 for (int keep=0;keep<2;keep++) {
  reset(); stick_begin();
  struct ub_aud_want w={.boot=1,.owner=2,.rev=5,.load=4,.media_gen=3,.path_len=9,.path="Film.flac"};
  w.size=fixture(w.path,24);
  stick_end(); w.media=tmedia;
  w.edit.v[4]=-6; w.edit.v[5]=3; w.edit.v[6]=keep; w.edit.v[9]=1;
  ub_bus_put32(w.edit.v,1);
  w.edit.map[1]=2;
  ub_bus_put32(w.edit.map+2,2000); ub_bus_put32(w.edit.map+6,1000);
  ub_bus_put32(w.edit.map+10,4000); ub_bus_put32(w.edit.map+14,0);
  uint32_t id=ub_aud_plan_post(&aud,&w);
  while (ub_aud_io_pass(&aud)) {}
  struct ub_aud_plan *p=NULL;
  int why=-1;
  CHECK(ub_aud_plan_take(&aud,id,&p,&why,(uint8_t[32]){0})==1 && !why && p && p->decoded);
  if (!p) { reap_any(); return; }
  uint32_t handles[1]={0};
  load(1,2); test_bind(0,p,0); put_plan(p); start(2);
  for (int k=0;k<5;k++) {
   int at=(int[]){0,2,4,1,3}[k];
   io_auto=1;
   title_seg(at*90000+45000,1,handles);
   io_auto=0;
   CHECK(n_pes>100 && !p->failed);
   unsigned sound=0,quiet=0;
   for (unsigned i=0;i<n_pes;i++) {
    struct pes *q=pes_v+i;
    CHECK(q->len==1444 && !memcmp(q->es,"\x05\xa0\x31\xc0",4));
    if (q->len!=1444) continue;
    int zero=!memcmp(q->es+4,(uint8_t[1440]){0},1440);
    if (q->t>=180000 && q->t<270000) { CHECK(zero); quiet++; }
    else if (!zero) sound++;
   }
   if (at==2) CHECK(quiet>150);
   else CHECK(sound>150);
  }
  ub_aud_close(&aud,handles[0]);
  reap_source();
 }
}
static struct ub_aud_plan *admit_why(const char *name,uint64_t size,int64_t position,int *why) {
 struct ub_aud_want w={.boot=1,.owner=2,.rev=3,.load=4,.media=tmedia,.media_gen=3,.size=size,
                       .position=position,.path_len=strlen(name)};
 memcpy(w.path,name,w.path_len);
 uint32_t id=ub_aud_plan_post(&aud,&w);
 struct ub_aud_plan *p=NULL;
 int rc=0;
 *why=-1;
 for (unsigned i=0;i<64 && !rc;i++) { ub_aud_io_pass(&aud); rc=ub_aud_plan_take(&aud,id,&p,why,(uint8_t[32]){0}); }
 return rc==1 ? p : NULL;
}
/* A reference elementary stream: its bytes and AU table. */
struct ref { const uint8_t *rb; uint64_t rn; uint32_t n; int thd; };
static uint32_t ref_off[1u<<20];
static int ref_open(const char *name,struct ref *R) {
 char path[512];
 struct stat st;
 snprintf(path,sizeof path,"%s%s",base,name);
 int fd=open(path,O_RDONLY);
 CHECK(fd>=0 && !fstat(fd,&st));
 if (fd<0) return 0;
 R->rn=(uint64_t)st.st_size;
 R->rb=mmap(NULL,R->rn,PROT_READ,MAP_PRIVATE,fd,0);
 close(fd);
 CHECK(R->rb!=MAP_FAILED);
 if (R->rb==MAP_FAILED) return 0;
 R->thd=R->rn>8 && !memcmp(R->rb+4,"\xf8\x72\x6f\xba",4);
 uint64_t at=0;
 R->n=0;
 while (at<R->rn && R->n+1<(1u<<20)) {
  unsigned len=ref_len(R->thd,R->rb+at,R->rn-at);
  if (!len || len>R->rn-at) break;
  ref_off[R->n++]=(uint32_t)at; at+=len;
 }
 ref_off[R->n]=(uint32_t)at;
 CHECK(at==R->rn);
 return at==R->rn;
}
/* The next AU inside the track of the last title_seg (its PES joined, at
 * plan time *pt): 1 when it is the reference AU of that time, else 0 (FILL
 * or wrong); -1 after the last. */
static int ref_next(const struct ref *R,unsigned ticks,int64_t shift,unsigned *i,int64_t *pt) {
 static uint8_t au[65536];
 while (*i<n_pes) {
  unsigned i0=*i,len=0;
  for (;*i<n_pes && pes_v[*i].t==pes_v[i0].t && len+pes_v[*i].len<=sizeof au;(*i)++) {
   memcpy(au+len,pes_v[*i].es,pes_v[*i].len);
   len+=pes_v[*i].len;
  }
  *pt=pes_v[i0].t-shift;
  if (*pt<0 || *pt>=(int64_t)R->n*ticks) continue;     /* before the track or past its end: FILL */
  uint64_t k=(uint64_t)*pt/ticks;
  return !(*pt%ticks) && len==ref_off[k+1]-ref_off[k] && !memcmp(au,R->rb+ref_off[k],len);
 }
 return -1;
}
/* Every TrueHD AU the reader emits, file and silence and their joins, has
 * a decoder delay (output timing - input timing, 16 bits) of one AU to
 * 75 ms. Check this AVCORE MlpDec bound across joins as well.
 * A minor's output timing follows the AU before it; a gap in time waits
 * for the next major. */
static unsigned delay_seen,delay_bad;
static void thd_delays(unsigned spa) {
 static uint8_t au[65536];
 static int64_t last=INT64_MIN;
 static uint16_t out;
 for (unsigned i=0;i<n_pes;) {
  unsigned i0=i,len=0;
  for (;i<n_pes && pes_v[i].t==pes_v[i0].t && len+pes_v[i].len<=sizeof au;i++) {
   memcpy(au+len,pes_v[i].es,pes_v[i].len);
   len+=pes_v[i].len;
  }
  struct ub_thd_frame f;
  if (len>=32 && !memcmp(au+4,"\xf8\x72\x6f\xba",4)) {
   if (ub_thd_read(au,len,0,1,&f)) { delay_bad++; last=INT64_MIN; continue; }
   out=f.time.output;
  } else if (len>=8 && last!=INT64_MIN && pes_v[i0].t==last+75) out+=spa;
  else { last=INT64_MIN; continue; }
  last=pes_v[i0].t;
  uint16_t delay=(uint16_t)(out-(au[2]<<8|au[3]));
  delay_seen++;
  if ((delay<spa || delay>90*spa) && delay_bad++<4) printf("TrueHD delay %u at t=%lld len=%u\n",delay,(long long)last,len);
 }
}
/* The TrueHD resume bound, in AUs: after the EP a jump
 * fills, one EP of lead climb, one restart interval and a silence cycle
 * cut at most 7 AUs short. */
enum { THD_EP_AUS=90000/UB_THD_TICKS, THD_RESUME=THD_EP_AUS+UB_THD_SPAN+7 };
/* A cinema track of a real MKV or MKA, picked at a title time and read
 * through the reader as playback asks: from the pick two EPs, then at each
 * jump its own EP, which waits for the worker, and the two EPs after it.
 * Every served AU is the reference stream's AU at that time, byte for
 * byte. The last jump runs into the end, then known on the title clock. */
static void passthrough(const char *name,const char *ref,int64_t shift,unsigned P,int64_t pick,
                        const int64_t *jump,unsigned jumps) {
 struct ref R;
 if (!ref_open(ref,&R)) return;
 uint32_t n=R.n;
 int why;
 uint64_t size=big_file(name);
 struct ub_aud_plan *p=admit_why(name,size,pick,&why);
 CHECK(p && !why);
 if (!p) {
  printf("%s refused %d\n",name,why);
  for (unsigned i=0;i<8;i++) printf(" log: %s\n",log_ring[(log_at+i)&7]);
  munmap((void *)R.rb,R.rn); reap_any(); return;
 }
 unsigned ticks=((struct ub_aud_raw *)p->ctx)->cbr.au_ticks, served=0, bad=0;
 printf("%s coding=%x aus=%u ticks=%u d90=%lld run=[%lld,%lld)\n",name,p->coding,n,ticks,(long long)p->d90,
        (long long)run_lo(p),(long long)run_hi(p));
 /* The shift is the file's own, rounded once to 90 kHz. */
 CHECK(p->d90>=shift-90 && p->d90<=shift+90);
 shift=p->d90;
 int64_t x=pick-shift;
 CHECK(p->coded && p->decoded && !p->failed && p->res.from!=UB_RES_NONE && run_lo(p)<=(x<0 ? 0 : x) && run_hi(p)>x);
 load(P,2); test_bind(0,p,0); put_plan(p); start(2);
 uint32_t h[16]={0};
 io_auto=1;
 delay_seen=delay_bad=0;
 unsigned lead=0,most=0,ahead=0;
 for (unsigned j=0;j<=jumps;j++) {
  int64_t t=j ? jump[j-1] : pick;
  int real=0;
  unsigned before=0;
  for (int e=0;e<(j ? 3 : 2);e++) {
   /* Only a landing may wait: the reserve is ahead of play. */
   unsigned w0=waited_lines;
   title_seg(t+90000*e,P,h);
   if (e) ahead+=waited_lines-w0;
   while (ub_aud_io_pass(&aud)) {}
   if (R.thd) thd_delays(p->fs==4 ? 80 : 40);
   unsigned i=0;
   int64_t pt;
   for (int ok;(ok=ref_next(&R,ticks,shift,&i,&pt))>=0;)
    if (ok) { served++; real=1; }
    /* A cold TrueHD entry is silence up to a major the decoder can restart at. */
    else if (R.thd && !real) before++;
    else if (bad++<6) printf("BAD j=%u e=%d pt=%lld\n",j,e,(long long)pt);
  }
  lead+=before;
  if (before>most) most=before;
 }
 io_auto=0;
 printf("%s served=%u lead=%u (most %u) bad=%u ahead waits=%u failed=%u end=%lld title end=%lld\n",name,served,lead,
        most,bad,ahead,p->failed,(long long)p->end,(long long)ub_aud_end(p));
 int dts=p->coding==0x82 || p->coding==0x85 || p->coding==0x86;
 CHECK(!p->failed && !bad && !ahead && most<=THD_RESUME && served>=jumps*90000/ticks);
 CHECK(!R.thd || (delay_seen>=served && !delay_bad));
 if (jump[jumps-1]+4*90000>=(int64_t)n*ticks+shift)
  CHECK(p->end>(int64_t)(n-1)*ticks && p->end<=(int64_t)n*ticks && (dts || p->end==(int64_t)n*ticks) &&
        ub_aud_end(p)==p->end+shift);
 for (unsigned k=0;k<16;k++) if (h[k]) ub_aud_close(&aud,h[k]);
 munmap((void *)R.rb,R.rn);
 reap_source();
}
/* Check TrueHD recovery after each jump. The reader
 * reads its EP (FILL while the worker seeks) and three EPs on with new
 * readers, as a chapter jump does. Real AUs resume within THD_EP_AUS +
 * THD_RESUME and from then on every AU is the reference one. */
static void resume_sweep(const char *name,const char *ref,unsigned P,unsigned step,unsigned least) {
 if (!getenv("UB820_AUDIO_CORPUS")) { printf("%s skipped: set UB820_AUDIO_CORPUS\n",name); return; }
 struct ref R;
 if (!ref_open(ref,&R)) return;
 int why;
 uint64_t size=big_file(name);
 struct ub_aud_plan *p=admit_why(name,size,0,&why);
 CHECK(p && !why);
 if (!p) { munmap((void *)R.rb,R.rn); reap_any(); return; }
 unsigned ticks=((struct ub_aud_raw *)p->ctx)->cbr.au_ticks, jumps=0, worst=0, late=0, bad=0;
 int64_t shift=p->d90;
 load(P,2); test_bind(0,p,0); put_plan(p); start(2);
 uint32_t h[16]={0};
 delay_seen=delay_bad=0;
 io_auto=1;
 for (int64_t s=4;(s+4)*90000<(int64_t)R.n*ticks+shift && !p->failed;s+=step) {
  if (s%30>26) continue;          /* a 30 s part boundary starts a new reader by itself */
  unsigned lead=0,real=0;
  for (int64_t e=0;e<4;e++) {
   title_seg((s+e)*90000,P,h);
   while (ub_aud_io_pass(&aud)) {}
   thd_delays(p->fs==4 ? 80 : 40);
   unsigned i=0;
   int64_t pt;
   for (int ok;(ok=ref_next(&R,ticks,shift,&i,&pt))>=0;)
    if (ok) real++;
    else if (!real) lead++;
    else if (bad++<6) printf("BAD %s jump=%lld s pt=%lld\n",name,(long long)s,(long long)pt);
  }
  if (!real || lead>THD_EP_AUS+THD_RESUME) { late++; printf("%s jump=%lld s lead=%u real=%u\n",name,(long long)s,lead,real); }
  if (lead>worst) worst=lead;
  jumps++;
  for (unsigned k=0;k<16;k++) if (h[k]) { ub_aud_close(&aud,h[k]); h[k]=0; }
 }
 io_auto=0;
 printf("%s resume: d90=%lld jumps=%u worst lead=%u bound=%u late=%u bad=%u failed=%u delays=%u bad delays=%u\n",name,
        (long long)shift,jumps,worst,THD_EP_AUS+THD_RESUME,late,bad,p->failed,delay_seen,delay_bad);
 CHECK(jumps>=least && !late && !bad && !p->failed && delay_seen>=jumps*THD_EP_AUS && !delay_bad);
 munmap((void *)R.rb,R.rn);
 reap_source();
}
/* Replay the burst of reads after a seek. The file is
 * picked at "pick", then fresh readers at title time t read eps EPs back
 * to back in reads of at most 128 units that cross the 831-unit EPs. The
 * worker runs only while the reader waits. Every AU is the reference one;
 * TrueHD only after the cold decoder entry's first major. With stuck the
 * worker hangs in a read of the stick while the film stands: each EP waits
 * UB_AUD_STAND_MS and is silent, the plan stays healthy, and data follow. */
static void landing(const char *name,const char *ref,unsigned P,int64_t pick,int64_t t,unsigned eps,int stuck) {
 struct ref R;
 if (!ref_open(ref,&R)) return;
 int why;
 uint64_t size=big_file(name);
 struct ub_aud_plan *p=admit_why(name,size,pick,&why);
 CHECK(p && !why);
 if (!p) { munmap((void *)R.rb,R.rn); reap_any(); return; }
 unsigned ticks=((struct ub_aud_raw *)p->ctx)->cbr.au_ticks;
 load(P,2); test_bind(0,p,0); put_plan(p); start(2);
 struct ub_clip_geom g;
 struct ub_clip_seg sg;
 uint8_t v[4];
 uint32_t k=0,s=0;
 for (int found=0;k<P && !found;k+=!found)
  for (s=0;!ub_aud_load_geom(&aud,aud.cur,k,&g,v) && s<g.segs;s++) {
   ub_clip_seg_of(&g,s,0,&sg);
   if (t>=sg.lo && t<sg.hi) { found=1; break; }
  }
 CHECK(k<P && s+eps<=g.segs);
 uint32_t u0=ub_clip_ep_unit(&g,s), u1=ub_clip_ep_unit(&g,s+eps), h=open_r(0,k);
 CHECK((size_t)(u1-u0)*UB_CLIP_UNIT_BYTES<=sizeof av_mem);
 memset(av_mem,0,(size_t)(u1-u0)*UB_CLIP_UNIT_BYTES);
 av_base=u0*32u;
 waited_lines=waited_lost=0;
 uint64_t c0=clk;
 if (stuck) forget(p);
 io_auto=1; worker_stands=stuck;
 for (uint32_t u=u0;u<u1;) {
  uint32_t ce=(u+UB_AUD_SEG_UNITS)&~(UB_AUD_SEG_UNITS-1u);
  uint64_t ret;
  if (ce>u1) ce=u1;
  CHECK(!read_at(h,u*32u,(ce-u)*UB_CLIP_UNIT_BYTES,&ret) && ret==(ce-u)*UB_CLIP_UNIT_BYTES);
  u=ce;
 }
 io_auto=worker_stands=0;
 unsigned real=0,lead=0,bad=0;
 for (uint32_t e=0;e<eps;e++) {
  uint32_t ue=ub_clip_ep_unit(&g,s+e), un=ub_clip_ep_unit(&g,s+e+1)-ue;
  memmove(av_mem,av_mem+(size_t)(ue-u0)*UB_CLIP_UNIT_BYTES,(size_t)un*UB_CLIP_UNIT_BYTES);
  parse_pes(un,k,0);
  unsigned i=0;
  int64_t pt;
  for (int ok;(ok=ref_next(&R,ticks,p->d90,&i,&pt))>=0;)
   if (ok) real++;
   else if (!real) lead++;
   else bad++;
 }
 printf("%s landing at %lld s, %u EPs%s: real=%u lead=%u bad=%u waits=%u uncovered=%u clock=%llu ms failed=%u\n",name,
        (long long)(t/90000),eps,stuck ? " (stuck worker)" : "",real,lead,bad,waited_lines,waited_lost,
        (unsigned long long)(clk-c0),p->failed);
 if (!stuck) CHECK(!p->failed && !bad && real && lead<=(R.thd ? UB_THD_SPAN+7u : 0u));
 else {
  CHECK(!p->failed && !real && waited_lines==eps && waited_lost==eps && clk-c0==eps*UB_AUD_STAND_MS && p->res.silent);
  /* The worker runs again: the same reader's next EPs carry data. */
  io_auto=1;
  for (uint32_t u=u1;u<ub_clip_ep_unit(&g,s+eps+2);) {
   while (ub_aud_io_pass(&aud)) {}
   uint32_t ce=(u+UB_AUD_SEG_UNITS)&~(UB_AUD_SEG_UNITS-1u);
   uint64_t ret;
   CHECK(!read_at(h,u*32u,(ce-u)*UB_CLIP_UNIT_BYTES,&ret));
   u=ce;
  }
  io_auto=0;
  CHECK(!p->failed && !p->res.silent);
 }
 ub_aud_close(&aud,h);
 munmap((void *)R.rb,R.rn);
 reap_any();
}
/* Real TrueHD with majors every 128 AUs started 1 ms late, so they sit off
 * the EP grid's 16-AU phase (every eighth second is such a jump), and the
 * Atmos MKV with majors 87-128 AUs apart. */
/* Each admission owns its own watchdog. Unrelated earlier jobs must
 * not consume the budget for the next file under emulation. */
static void resume_crash(void) { resume_sweep("crash1.mka","crash.thd",6,4,20); }
static void resume_anth(void) { resume_sweep("anth.mkv","anth.thd",11,13,20); }
static void resume_stereo(void) { resume_sweep("thd20.thd","thd20.thd",1,2,5); }
static void resume_spheres(void) { resume_sweep("spheres.thd","spheres.thd",1,2,5); }
static void real_thd(void) {
 if (!getenv("UB820_AUDIO_CORPUS")) { printf("real_thd skipped: set UB820_AUDIO_CORPUS\n"); return; }
 /* mkvmerge v88 with H.264 video, 1 ms timestamps, Atmos 7.1 at 48 kHz (S=40): 5:12 */
 passthrough("anth.mkv","anth.thd",0,11,0,(const int64_t[]){150*90000,30*90000,310*90000},3);
 /* Seek cases: a start ahead of the pick's window, Skip Back to 0:00, the
  * CUE->PLAY exit burst, and the same burst with a stuck worker. */
 landing("anth.mkv","anth.thd",11,5*90000,9*90000,4,0);
 landing("crash.mka","crash.thd",6,60*90000,0,3,0);
 landing("crash.mka","crash.thd",6,0,17*90000,5,0);
 landing("crash.mka","crash.thd",6,0,17*90000,5,1);
 passthrough("anth.mkv","anth.thd",0,11,200*90000,(const int64_t[]){250*90000},1);   /* a far pick */
 /* 5.1 at 96 kHz (S=80) remuxed by mkvmerge, 2:37 */
 passthrough("crash.mka","crash.thd",0,6,0,(const int64_t[]){100*90000,20*90000,155*90000},3);
}
/* Two pieces of one real TrueHD encode appended by mkvmerge with
 * continuous timestamps, as a seamless-branching rip: the TrueHD timing
 * jumps at 20 s. Playback across the join ends the run there (disc sound
 * returns) and a pick past it plays as PCM: never the wrong grid, never the disc. */
/* Picked at 0:00 and read from a jump to "from" across a contradiction
 * about two seconds later: the run ends there once, with its explaining line. */
static void crossing(const char *name,unsigned P,int64_t from) {
 uint64_t size=big_file(name);
 int why;
 timing_lines=0;
 struct ub_aud_plan *p=admit_why(name,size,0,&why);
 CHECK(p && !why);
 if (!p) { reap_any(); return; }
 load(P,2); test_bind(0,p,0); put_plan(p); start(2);
 uint32_t h[4]={0};
 io_auto=1;
 for (int64_t t=from;t<from+5*90000 && !p->res.broken;t+=90000) { title_seg(t,P,h); while (ub_aud_io_pass(&aud)) {} }
 io_auto=0;
 printf("%s across broken=%u at %lld\n",name,p->res.broken,(long long)run_hi(p));
 CHECK(p->res.broken && timing_lines==1 && run_hi(p)>from);
 for (unsigned k=0;k<P;k++) if (h[k]) ub_aud_close(&aud,h[k]);
 reap_any();
}
static void thd_join(void) {
 if (!getenv("UB820_AUDIO_CORPUS")) return;
 crossing("join.mka",2,18*90000);
 int why;
 uint64_t size=big_file("join.mka");
 struct ub_aud_plan *p=admit_why("join.mka",size,30*90000,&why);
 printf("join pick past it why=%d\n",why);
 CHECK(p && !why && AUTO_PLAN(p) && (p->objects&UB_AI_AUTO_FILE));
 drop_plan(p);
 auto_one("join.mka",30,AVR,0x14,4,UB_AI_AUTO_PCM|UB_AI_AUTO_FILE);   /* what an explicit PCM pick plays there */
}
/* The same choice asked again from another place, as an edit does: in front of the break the original, behind it PCM, each
 * time anew. */
static void original_before_break(void) {
 if (!getenv("UB820_AUDIO_CORPUS")) { printf("original_before_break skipped: set UB820_AUDIO_CORPUS\n"); return; }
 static const int at[]={30,5,30,35,5};
 uint64_t size=big_file("join.mka"), token=0;
 for (unsigned i=0;i<sizeof at/sizeof *at;i++) {
  int why=-1,rc=0;
  struct ub_aud_want w={.boot=1,.owner=2,.rev=3+i,.load=4,.media=tmedia,.media_gen=3,.size=size,.token=token,.position=at[i]*90000,.path_len=8,.path="join.mka"};
  uint32_t id=ub_aud_plan_post(&aud,&w);
  struct ub_aud_plan *p=NULL;
  for (int k=0;k<64 && !rc;k++) { ub_aud_io_pass(&aud); rc=ub_aud_plan_take(&aud,id,&p,&why,(uint8_t[32]){0}); }
  CHECK(rc==1 && p && !why);
  if (!p) { reap_any(); return; }
  if (at[i]<20) CHECK(p->coded && !(p->objects&UB_AI_AUTO_PCM));
  else CHECK(AUTO_PLAN(p) && (p->objects&UB_AI_AUTO_FILE));
  token=ub_ai_token(aud.io->tracks.row[0]);
  drop_plan(p);
 }
}
static void real_dtsx(void) {
 if (!getenv("UB820_AUDIO_CORPUS")) { printf("real_dtsx skipped: set UB820_AUDIO_CORPUS\n"); return; }
 /* DTS-HD MA + DTS:X 7.1, mkvmerge remux (8 frames per block), 0:31 */
 passthrough("movement.mka","movement.dts",0,2,0,(const int64_t[]){20*90000,5*90000,28*90000},3);
 landing("movement.mka","movement.dts",2,20*90000,0,3,0);
}
static void real_ddp(void) {
 if (!getenv("UB820_AUDIO_CORPUS")) { printf("real_ddp skipped: set UB820_AUDIO_CORPUS\n"); return; }
 /* mkvmerge 6.9.1 with video: AC-3 5.1 core + E-AC-3 dependent (paired 7.1), laced, 1:34 */
 passthrough("check.mkv","check.eac3",0,4,0,(const int64_t[]){60*90000,10*90000,91*90000},3);
 landing("check.mkv","check.eac3",4,5*90000,9*90000,4,0);
 /* E-AC-3 7.1 without a core, independent + dependent, one block per frame */
 passthrough("ddp71.mka","ddp71.eac3",0,4,0,(const int64_t[]){50*90000,91*90000},2);
 /* Atmos JOC 5.1 starting 1.5 s after the title (mkvmerge --sync), so its end is delayed too */
 passthrough("joc.mka","joc.ec3",135000,3,0,(const int64_t[]){40*90000,74*90000},2);
 /* Removing [30,40) and restoring its duration must leave the following AUs at their original times. */
 int why;
 struct ub_aud_plan *p=admit_why("gap.mka",big_file("gap.mka"),28*90000,&why);
 CHECK(p && p->coded && warm(p,28*90000));
 if (p) {
  while (turn(p,28*90000,0)) {}
  CHECK(!p->res.broken && covers(p,40*90000));
  if (covers(p,40*90000)) {
   for (unsigned i=5625;i<7500;i++) CHECK(!p->res.unit[i].len);
   CHECK(p->res.unit[5624].len && p->res.unit[7500].len);
  }
  load(3,2); test_bind(0,p,0); put_plan(p); start(2);
  uint32_t h[3]={0};
  struct ref R;
  if (ref_open("ddp71.eac3",&R)) {
   io_auto=1;
   title_seg(39*90000,3,h); title_seg(40*90000,3,h);
   io_auto=0;
   unsigned i=0;
   int64_t pt;
   CHECK(!p->failed && ref_next(&R,480,p->d90,&i,&pt)==1 && pt==40*90000);
   munmap((void *)R.rb,R.rn);
  }
  for (unsigned k=0;k<3;k++) if (h[k]) ub_aud_close(&aud,h[k]);
 }
 reap_any();
}
/* ---------------------------------------------------------------- raw Dolby and DTS files played as PCM */

/* PCM of the title seconds lo and hi, decoded in one go from the file's first frame, without an index or a seek. */
static uint8_t pcm_ref[2][2304000];
static void pcm_from_start(const char *name,uint64_t size,int lo,int hi) {
 int why;
 struct ub_aud_plan *p=want_pcm(name,size,0,&why);
 CHECK(p && !why);
 if (!p) { reap_any(); return; }
 struct ub_aud_raw *r=p->ctx;
 index_drop(r);
 unsigned second=r->cbr.au_bytes*200;
 CHECK(second<=sizeof pcm_ref[0]);
 for (int t=0;t<=hi;t++) {
  CHECK(warm(p,(int64_t)t*90000));
  if (t==lo || t==hi) CHECK(pcm_at(p,(uint64_t)t*second,second,pcm_ref[t==hi]));
 }
 put_plan(p); while (ub_aud_io_pass(&aud)) {}
 reap_source();
}
/* A jump to title second t: its PCM is the reference's. Returns the bytes the jump pulled. */
static uint64_t pcm_jump(struct ub_aud_plan *p,int t,const uint8_t *ref) {
 static uint8_t out[2304000];
 struct ub_aud_raw *r=p->ctx;
 unsigned second=r->cbr.au_bytes*200;
 uint64_t in=bytes_in();
 forget(p);
 CHECK(warm(p,(int64_t)t*90000));
 in=bytes_in()-in;
 CHECK(second<=sizeof out && pcm_at(p,(uint64_t)t*second,second,out));
 CHECK(!memcmp(out,ref,second));
 return in;
}
/* Each family: the scan covers the file while it plays, a far jump reads a few seconds of it and its samples are those of
 * decoding from the start; so is a jump the child has to seek by itself after a hinted one. */
static void raw_pcm_seek(void) {
 if (!getenv("UB820_AUDIO_CORPUS")) { printf("raw_pcm_seek skipped: set UB820_AUDIO_CORPUS\n"); return; }
 static const struct { const char *name; int at, seconds, channels; } raw[]={
  {"real.50.ac3",40,51,6},{"ddp71.eac3",60,94,8},{"joc.ec3",50,75,6},{"movement.dts",22,31,8},{"thd20.thd",20,40,2},{"spheres.thd",12,20,8}};
 for (unsigned i=0;i<sizeof raw/sizeof *raw;i++) {
  const char *name=raw[i].name;
  int why,at=raw[i].at;
  uint64_t size=big_file(name);
  pcm_from_start(name,size,at/2,at);
  size=big_file(name);
  struct ub_aud_plan *p=want_pcm(name,size,0,&why);
  CHECK(p && !why && p->decoded && !p->coded && p->channels==raw[i].channels);
  if (!p) { reap_any(); return; }
  struct ub_aud_raw *r=p->ctx;
  struct raw_index *x=r->index;
  CHECK(x && x->label && !x->input && r->cbr.kind==UB_AUD_F_LPCM && x->cbr.kind!=UB_AUD_F_LPCM);
  if (!x) { put_plan(p); reap_any(); continue; }
  while (scan_turn(&aud)) {}             /* the index only: the child has read nothing but the first second yet */
  CHECK(x->stop && x->scan.at==walk_end(r) && (int64_t)x->known*x->cbr.au_ticks>(int64_t)(at+3)*90000);
  uint64_t in=pcm_jump(p,at,pcm_ref[1]);
  CHECK(in<size*8/raw[i].seconds+65536);
  uint32_t known=x->known;
  x->known=0;                          /* no hint: the child's own seek, behind a hinted one */
  uint64_t own=pcm_jump(p,at/2,pcm_ref[0]);
  x->known=known;
  CHECK(pcm_jump(p,at,pcm_ref[1])<size*8/raw[i].seconds+65536);
  printf("raw_pcm_seek %s units=%u hinted=%llu own=%llu of %llu bytes\n",name,known,(unsigned long long)in,
         (unsigned long long)own,(unsigned long long)size);
  put_plan(p); while (ub_aud_io_pass(&aud)) {}
  reap_source();
 }
}
/* Original to PCM and back while the file is scanned: each plan goes on where the other's scan stands, a finished index
 * makes the native plan ready to its end at once, and both describe the file as a plan scanned from the start does. */
static void raw_switch_both_ways(void) {
 if (!getenv("UB820_AUDIO_CORPUS")) { printf("raw_switch_both_ways skipped: set UB820_AUDIO_CORPUS\n"); return; }
 const char *name="thd20.thd";
 int why;
 uint64_t size=big_file(name);
 struct ub_aud_plan *a=admit_why(name,size,0,&why), *b, *c, *d;
 CHECK(a && !why && !a->decoded);
 if (!a) return;
 while (ub_aud_io_pass(&aud)) {}
 const int64_t end=a->end;
 const struct ub_thd_grid grid=a->grid;
 CHECK(end>0 && (int64_t)a->res.count*UB_THD_TICKS==end);
 put_plan(a); while (ub_aud_io_pass(&aud)) {}
 CHECK(!aud.io->charged);
 a=admit_why(name,size,0,&why);
 CHECK(a && !why);
 if (!a) return;
 for (int i=0;i<4;i++) CHECK(scan_turn(&aud));       /* part of the file: a group boundary and a split header behind it */
 struct raw_index *x=((struct ub_aud_raw *)a->ctx)->index;
 uint64_t at=x->scan.at;
 uint32_t known=x->known;
 CHECK(at && at<size && known && x->scan.have);
 struct ub_aud_want w={.boot=1,.owner=2,.rev=4,.load=4,.media=tmedia,.media_gen=3,.size=size,.pcm=1,.path_len=9,.path="thd20.thd"};
 w.edit.v[7]=1;
 uint32_t id=ub_aud_plan_post(&aud,&w);
 for (int i=0;i<6;i++) plan_step(&aud);              /* its steps alone: no scan of the first plan between them */
 CHECK(ub_aud_plan_take(&aud,id,&b,&why,(uint8_t[32]){0})==1 && !why && b && b->decoded);
 if (!b) { reap_any(); return; }
 struct raw_index *y=((struct ub_aud_raw *)b->ctx)->index;
 CHECK(y && y!=x && y->label==40 && y->hz==48000 && y->scan.at==at && y->known==known);
 put_plan(a); while (reclaim(&aud)) {}               /* the native plan goes while its copy lives on */
 CHECK(scan_turn(&aud) && !y->stop && y->scan.at>at);
 id=ub_aud_plan_post(&aud,&(struct ub_aud_want){.boot=1,.owner=2,.rev=5,.load=4,.media=tmedia,.media_gen=3,.size=size,.path_len=9,.path="thd20.thd"});
 at=y->scan.at;
 for (int i=0;i<4;i++) plan_step(&aud);
 CHECK(ub_aud_plan_take(&aud,id,&c,&why,(uint8_t[32]){0})==1 && !why && c && !c->decoded && !c->end);
 if (c) {
  struct raw_index *z=((struct ub_aud_raw *)c->ctx)->index;
  CHECK(z && !z->label && z->scan.at==at && !memcmp(&c->grid,&grid,sizeof grid));
 }
 while (ub_aud_io_pass(&aud)) {}
 CHECK(c && !c->failed && c->end==end && !memcmp(&c->grid,&grid,sizeof grid) && y->stop && !b->failed);
 id=ub_aud_plan_post(&aud,&(struct ub_aud_want){.boot=1,.owner=2,.rev=6,.load=4,.media=tmedia,.media_gen=3,.size=size,.path_len=9,.path="thd20.thd"});
 for (int i=0;i<4;i++) plan_step(&aud);
 CHECK(ub_aud_plan_take(&aud,id,&d,&why,(uint8_t[32]){0})==1 && !why && d && d->end==end && (int64_t)d->res.count*UB_THD_TICKS==end);
 put_plan(b); if (c) put_plan(c);
 while (reclaim(&aud)) {}
 if (d) {   /* it is supplied by its own copy of the index */
  CHECK(warm(d,20*90000) && run_lo(d)<=20*90000 && run_lo(d)>17*90000);
  put_plan(d);
 }
 while (ub_aud_io_pass(&aud)) {}
 CHECK(!aud.io->charged);
 reap_source();
}
/* A raw file damaged in the middle: its index stops there, a jump in front of the damage is hinted, one behind it is the
 * child's own seek, with the sound of decoding from the start. */
static void raw_damage_then_jump(void) {
 if (!getenv("UB820_AUDIO_CORPUS")) { printf("raw_damage_then_jump skipped: set UB820_AUDIO_CORPUS\n"); return; }
 int why;
 for (int pass=0;pass<2;pass++) {
  unsigned size=long_file("real.50.ac3"), frame=ub_dd_bytes(content,6), hole=25u*frame*125/4;
  hole-=hole%frame;
  memset(content+hole,0x55,frame);
  reset(); stick_begin(); stick_file("real.50.ac3",content,size,0); stick_end();
  if (!pass) { pcm_from_start("real.50.ac3",size,15,40); continue; }
  struct ub_aud_plan *p=want_pcm("real.50.ac3",size,0,&why);
  CHECK(p && !why);
  if (!p) { reap_any(); return; }
  struct ub_aud_raw *r=p->ctx;
  while (ub_aud_io_pass(&aud)) {}
  CHECK(r->index && r->index->stop && r->index->scan.at<=hole && r->index->scan.at!=walk_end(r));
  uint64_t in=pcm_jump(p,15,pcm_ref[0]);
  CHECK(in<8u*size/51+65536);
  uint64_t decoded=*ub_test_packets;
  pcm_jump(p,40,pcm_ref[1]);
  CHECK(*ub_test_packets-decoded<5*32);   /* it reads past the stretch behind the damage, it does not decode it */
  put_plan(p); while (ub_aud_io_pass(&aud)) {}
  reap_source();
 }
}
/* A recording that starts inside a frame: the child and the index count from the same first whole frame. */
static void raw_junk_head_pcm(void) {
 if (!getenv("UB820_AUDIO_CORPUS")) { printf("raw_junk_head_pcm skipped: set UB820_AUDIO_CORPUS\n"); return; }
 int why;
 unsigned size=long_file("real.21raw.ac3");
 pcm_from_start("real.21raw.ac3",size,30,60);
 size=long_file("real.21raw.ac3");
 struct ub_aud_plan *p=want_pcm("real.21raw.ac3",size,0,&why);
 CHECK(p && !why);
 if (!p) { reap_any(); return; }
 while (ub_aud_io_pass(&aud)) {}
 CHECK(aud.io->lead==195 && pcm_jump(p,60,pcm_ref[1])<8u*size/120+65536);
 put_plan(p); while (ub_aud_io_pass(&aud)) {}
 reap_source();
}
static void joined(void) {
 /* At 32 ms per frame, 117 ms rounds to 4 slots and 3117 ms to 97.
  * The last frame follows another 3 s. A bad return publishes no silent slots. */
 const int cases[]={0,-1,BAD_TIME,BAD_RATE,BAD_PACKET,BAD_COUNT,BAD_TOTAL,BAD_FRAME};
 for (unsigned j=0;j<sizeof cases/sizeof *cases;j++) {
  int k=cases[j];
  const char *file=k<0 ? "overlap.mka" : "gaps.mka";
  int why;
  struct ub_aud_plan *p=admit_why(file,long_file(file),0,&why);
  CHECK(p && p->coded);
  if (!p) { reap_any(); return; }
  fault=k>=BAD_TIME ? k : 0;
  while (turn(p,0,0)) {}
  CHECK(!fault);
  fault=0;
  if (k) CHECK(p->res.broken && p->res.to==(k<0 ? 72u : k==BAD_TIME ? 33u : k==BAD_RATE ? 34u : 45u));
  else {
   CHECK(!p->res.broken && p->res.count==157+97+94 && p->res.to==348 && p->end==348*2880);
   if (p->res.to==348) for (unsigned i=0;i<348;i++)
    CHECK(!!p->res.unit[i].len==(i<45 || (i>=49 && i<94) || (i>=187 && i<253) || i==347));
  }
  drop_plan(p);
 }
 /* A time within half a slot is the same run, whichever way it lies. A clock that is 1 % fast costs one frame of 157, not the track.
  * One block's word is no hole. */
 const struct {const char *file; unsigned to; int broken;} times[]={{"lone.mka",157,0},{"fast.mka",156,0},{"spike.mka",72,1}};
 for (unsigned j=0;j<sizeof times/sizeof *times;j++) {
  int why;
  struct ub_aud_plan *p=admit_why(times[j].file,long_file(times[j].file),0,&why);
  CHECK(p && p->coded);
  if (!p) { reap_any(); return; }
  while (turn(p,0,0)) {}
  CHECK(p->res.broken==times[j].broken && p->res.to==times[j].to);
  if (p->res.to==times[j].to) for (unsigned i=0;i<times[j].to;i++) CHECK(p->res.unit[i].len);
  drop_plan(p);
 }
 /* A DTS gap wraps the ring. While the return is held each turn adds at most one second of empty slots. */
 {
  int why;
  struct ub_aud_plan *p=admit_why("minutes.mka",long_file("minutes.mka"),0,&why);
  CHECK(p && p->coded && p->ticks==960);
  if (!p) { reap_any(); return; }
  for (uint32_t at=p->res.to; at<18870 && turn(p,(int64_t)at*960,0); at=p->res.to) {
   CHECK(p->res.to>at && (p->res.to<18870 ? p->res.to : 18870)-at<=93);
   if (p->res.to<=at) break;
  }
  CHECK(!p->res.broken && p->res.to>18870 && !p->res.unit[18869&(UB_RES_UNITS-1)].len && p->res.unit[18870&(UB_RES_UNITS-1)].len);
  drop_plan(p);
 }
 const char *names[]={"21.ac3","21.mka","62.ac3","62.mka","ratejoin.ac3"};
 for (unsigned i=0;i<5;i++) for (int pcm=0;pcm<=1;pcm++) {
  const char *name=names[i];
  unsigned size=long_file(name);
  int why;
  int pick=i==4 ? 14 : 7;
  if (i==4) pcm_from_start(name,size,10,14);
  struct ub_aud_plan *p=(pcm ? want_pcm : admit_why)(name,size,pick*90000,&why);
  CHECK(p && !why && (p->decoded && !p->coded)==(pcm || i==4));
  if (p) {
   while (scan_turn(&aud)) {}
   if (i==4) {
    struct ub_aud_raw *r=p->ctx;
    CHECK(r->index && r->index->stop && r->index->scan.at<walk_end(r));
   }
   for (int jump=0;jump<2;jump++) {
    int sec=jump ? pick-4 : pick;
    turn(p,sec*90000,1);
    while (turn(p,sec*90000,0)) {}
    CHECK(!p->failed && covers(p,sec*90000) && covers(p,(pick+1)*90000));
    if (!pcm && i<4 && covers(p,7*90000)) {
     const struct ub_aud_unit *u=&p->res.unit[7*90000/p->ticks];
     CHECK(!p->fmt->prepare(p,p->res.mem+(u->pos&(UB_RES_BYTES-1)),u->len));
    }
    if (i==4 && jump) pcm_jump(p,10,pcm_ref[0]);
   }
   put_plan(p); while (ub_aud_io_pass(&aud)) {}
  }
  reap_any();
 }
}
/* A 44.1 kHz AC-3 file has the same seek grid for automatic and explicit PCM. */
static void raw_manual_pcm(void) {
 /* A split HD header needs another window. A bad checksum is not a new layout. */
 struct duration time={0};
 /* The same 2012-byte core in little-endian 14-bit words needs a final partial word. */
 const uint8_t packed[16]={0xff,0x1f,0,0xe8,0xf0,7,0x7d,0x3c,0x9d,0x2c,0,0x30};
 CHECK(input_size(IN_DTS,packed,sizeof packed,2300,&time)==2300 && time.samples==512 && time.hz==48000);
 unsigned n=xg_frame(content,0);
 CHECK(!input_size(IN_DTS,content,2021,n,&time));
 CHECK(input_size(IN_DTS,content,2012,2012,&time)==2012);
 CHECK(cinema_size(IN_DTS,content,n,n,&time,1)==(int)n);
 content[2023]^=1;
 CHECK(cinema_size(IN_DTS,content,n,n,&time,1)<0);
 int why;
 unsigned size=long_file("rate44.ac3");
 struct ub_aud_plan *p=admit_at("rate44.ac3",size,0);
 CHECK(AUTO_PLAN(p) && (p->objects&UB_AI_AUTO_TRACK));
 if (p) put_plan(p);
 while (ub_aud_io_pass(&aud)) {}
 reap_any();
 /* Automatic PCM asks for the first frame's checksum and for the family the name says. */
 for (unsigned i=0;i<2;i++) {
  static const char *const name[]={"rate44.ac3","rate44.eac3"};
  if (!i) content[100]^=1;
  reset(); stick_begin(); stick_file(name[i],content,60000,0); stick_end();
  content[100]^=!i;
  p=admit_why(name[i],60000,0,&why);
  CHECK(!p && why==UB_AUD_ADM_FORMAT);
  if (p) put_plan(p);
  while (ub_aud_io_pass(&aud)) {}
  reap_any();
 }
 /* The next AC-3 sync begins two bytes before the end of a fragment. */
 unsigned lead=1022-ub_ac3_bytes(content[4]&63,1);
 CHECK(lead<512 && size>60000);
 if (lead>=512 || size<=60000) return;
 memmove(content+lead,content,60000-lead); memset(content,0,lead);
 reset(); stick_begin(); stick_file("rate44.ac3",content,60000,1); stick_end();
 p=want_pcm("rate44.ac3",60000,0,&why);
 while (scan_turn(&aud)) {}
 struct raw_index *x=p ? ((struct ub_aud_raw *)p->ctx)->index : NULL;
 CHECK(x && !why && !p->failed && p->decoded && !(p->objects&UB_AI_AUTO_PCM) && x->label==1536 && x->hz==44100);
 CHECK(x && x->known>60 && x->scan.at==walk_end(p->ctx));
 if (p) put_plan(p);
 while (ub_aud_io_pass(&aud)) {}
 CHECK(!aud.io->charged);
 reap_any();
}
/* Equal size and the same first 64 KiB, but the second file has ten more frames. */
static void raw_other_file(void) {
 static uint8_t frames[120*1792];
 int why;
 reset(); stick_begin();
 unsigned n=mk_ac3(frames,120,30,120,30);
 stick_file("a.ac3",frames,n,0);
 CHECK(mk_ac3(frames,130,30,60,28)==n && !memcmp(frames,content,65536) && memcmp(frames,content,n));
 stick_file("b.ac3",frames,n,0);
 stick_end();
 struct ub_aud_plan *a=admit_why("a.ac3",n,0,&why), *b;
 CHECK(a && !why);
 while (ub_aud_io_pass(&aud)) {}
 CHECK(a && a->end==120*2880);
 struct ub_aud_want w={.boot=1,.owner=2,.rev=4,.load=4,.media=tmedia,.media_gen=3,.size=n,.path_len=5,.path="b.ac3"};
 uint32_t id=ub_aud_plan_post(&aud,&w);
 for (int i=0;i<4;i++) plan_step(&aud);
 CHECK(ub_aud_plan_take(&aud,id,&b,&why,(uint8_t[32]){0})==1 && !why && b && !b->end && !((struct ub_aud_raw *)b->ctx)->index->known);
 if (a) put_plan(a);
 if (b) put_plan(b);
 while (ub_aud_io_pass(&aud)) {}
}
int main(int argc,char **argv) {
 if (argc!=2) return 2;
 base=argv[1];
 ub_test_packets=mmap(NULL,sizeof *ub_test_packets,PROT_READ|PROT_WRITE,MAP_SHARED|MAP_ANONYMOUS,-1,0);
 if (ub_test_packets==MAP_FAILED) return 3;
 size_t total=sizeof(struct ub_aud_io)+IO_STORAGE+MAP_CAP+
    sizeof(struct ub_aud_seg)*UB_AUD_LOADS*UB_CLIP_PI_MAX+
    (2*(sizeof(struct ub_clip_au)+sizeof(uint64_t))+sizeof(struct ub_clip_place)+1)*UB_AUD_SEG_AUS+
    UB_AUD_STAGING+UB_AUD_PACK_MAX+UB_AUD_SIL_BUF+(UB_AUD_READERS+1)*sizeof(struct ub_aud_front);
 printf("FLAC audio storage %zu bytes\n",total);
 UB_CASE(0,pcm_wide);
 UB_CASE(0,admission_timeout);
 UB_CASE(0,malformed_exit);
 UB_CASE(0,flac16);
 UB_CASE(0,exact_continuation);
 UB_CASE(0,token_listed);UB_CASE(0,tracks_reported);
 UB_CASE(0,token_single);UB_CASE(0,list_renewed);
 UB_CASE(0,named_single);UB_CASE(0,named_coded);UB_CASE(0,raw_no_list);
 UB_CASE(0,recall_lists_tracks);
 UB_CASE(0,recall_queue);
 UB_CASE(0,route_expect);
 UB_CASE(0,edit_after_recall_queues);
 UB_CASE(0,choose_needs_choose_action);
 UB_CASE(0,recall_route_by_kind);
 UB_CASE(0,resume_bdj_paused_clock);
 UB_CASE(0,pick_waits);
 UB_CASE(0,wait_intro);
 UB_CASE(0,disc_before_dispatch);
 UB_CASE(0,disc_before_claim);
 UB_CASE(0,resume_bdj_run4_replay);
 UB_CASE(0,resume_bdj_paused_at_claim);
 UB_CASE(0,resume_bdj_bound_then_paused);
 UB_CASE(0,resume_bdj_program_during_switch);
 UB_CASE(0,resume_bdj_viewer_audio_preparing);
 UB_CASE(0,scan_resumed);
 UB_CASE(0,scan_resumed_paused);
 UB_CASE(0,scan_real_child);
 UB_CASE(0,keep_real_child);
 UB_CASE(0,keep_real_ends);
 UB_CASE(0,muted_plan_releases_decoder);
 UB_CASE(0,file_ends_with_reason);
 UB_CASE(0,fresh_pick_from_listed_file);
 UB_CASE(0,mute_track_choice);
 UB_CASE(0,flac24);
 UB_CASE(0,flac_confine);
 UB_CASE(0,tempo_movie);
 UB_CASE(0,edited_reader);
 UB_CASE(0,native_setting);
 UB_CASE(0,track_choice);
 UB_CASE(0,choice_teardown);
 UB_CASE(0,flac_return);
 UB_CASE(0,flac_revoke);
 UB_CASE(0,flac_cold);
 UB_CASE(0,seek_index);UB_CASE(0,one_second_a_turn);UB_CASE(0,index_split_head);
 UB_CASE(0,slow_progress);UB_CASE(0,plays_to_the_end);
 UB_CASE(0,real_ac3);UB_CASE(0,pcm_lead);UB_CASE(0,cold_chase);UB_CASE(0,native_after_tracks);UB_CASE(0,damage_end);UB_CASE(0,read_failure_stated);UB_CASE(0,muted_in_call);UB_CASE(0,coded_cue);UB_CASE(0,read_ahead);UB_CASE(0,past_end);
 UB_CASE(0,real_dts);
 UB_CASE(0,raw_reader);
 UB_CASE(0,real_thd);
 UB_CASE(0,thd_join);
 UB_CASE(0,original_before_break);
 UB_CASE("thd_resume",resume_crash);
 UB_CASE("thd_resume",resume_anth);
 UB_CASE("thd_resume",resume_stereo);
 UB_CASE("thd_resume",resume_spheres);
 UB_CASE(0,real_dtsx);
 UB_CASE(0,real_ddp);
 UB_CASE(0,auto_outputs);
 UB_CASE(0,auto_not_asked);
 UB_CASE(0,again_real);
 UB_CASE(0,original_break_keeps_pcm);
 UB_CASE(0,cuts_play_pcm);
 UB_CASE(0,container_unqualified_pcm); UB_CASE(0,form_each_start);
 UB_CASE(0,recall_auto_pcm);
 UB_CASE(0,plan_end_shift);UB_CASE(0,dialogue_level_exss);
 UB_CASE(0,raw_pcm_seek);
 UB_CASE(0,raw_switch_both_ways);
 UB_CASE(0,raw_damage_then_jump);
 UB_CASE(0,raw_junk_head_pcm);
 UB_CASE(0,raw_manual_pcm); UB_CASE(0,joined);
 UB_CASE(0,raw_other_file);
 if (ub_case_finish() || failures) return 1;
 puts("flac_test passed");
 return 0;
}
