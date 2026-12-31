/* Drive the engage owner at its borrowed bus and store boundaries. */
#include "platform/supervisor/engage_bus.c"
#include <sys/stat.h>
static int plan_library(struct ub_plan_builder *,const char *,const char *);
#define ub_premain_module plan_library
#include "features/audio/module.c"
#undef ub_premain_module
int ub_config_started(void) { return 1; }
int ub_module_enabled(const char *id) { return !strcmp(id,ub_module_external_audio.id) && ub_module_external_audio.enabled; }
#define UB_CASE_TEST "audio_owner_test"
#include "tests/ub_test_case.h"
static int failures;
#define CHECK(x) do { if (!(x)) { failures++; printf("FAIL audio_owner_test: case %s: %d %s\n",ub_case_now,__LINE__,#x); if (getenv("UB820_TEST_FAILFAST")) exit(1); } } while (0)

static struct ub_bus_peer peer;
static struct ub_bus_op op;
static uint16_t length;
static uint8_t bytes[1024];
static unsigned published;
const struct ub_bus_peer *ub_bus_call_peer(const struct ub_bus_call *c) { (void)c; return &peer; }
const struct ub_bus_op *ub_bus_call_op(const struct ub_bus_call *c) { (void)c; return &op; }
const uint8_t *ub_bus_call_body(const struct ub_bus_call *c, uint16_t *n) { (void)c; *n=length; return bytes; }
static unsigned prot_published;   /* UB_SFTP_PROTECTED_TOPIC's publications */
void ub_bus_publish(struct ub_bus_server *s, uint16_t topic) {
 CHECK(s==&endpoint.server && (topic==UB_AUD_TOPIC || topic==UB_SFTP_PROTECTED_TOPIC));
 if (topic==UB_SFTP_PROTECTED_TOPIC) prot_published++; else published++;
}

static int admitted;
int ub_bus_done(struct ub_bus_call *c, int32_t result, const void *b, uint16_t n) {
 (void)c; (void)b;
 CHECK(!result && !n && admitted==-1);
 admitted = 1;
 return 0;
}
int ub_bus_refuse(struct ub_bus_call *c, int32_t result) {
 (void)c;
 CHECK(result && admitted==-1);
 admitted = 0;
 return 0;
}
int ub_bus_answer(struct ub_bus_call *c,int32_t result,uint32_t aux,const void *body,uint16_t n) {
 (void)c; (void)result; (void)aux; (void)body; (void)n;
 abort();
}
int ub_bus_busy(struct ub_bus_call *c, uint32_t ms) { (void)c; (void)ms; abort(); }
void ub_sys_on_request(struct ub_bus_call *c) { (void)c; abort(); }
void ub_store_on_request(struct ub_store *s, struct ub_bus_call *c) { (void)s; (void)c; abort(); }
void ub_store_on_session(struct ub_store *s,uint32_t session,const struct ub_bus_peer *p,int end) {
 (void)s; (void)session; (void)p; (void)end;
}
static int request(unsigned kind, struct ub_ai_topic *t) {
 op.op = kind;
 length = ub_ai_body(t,kind,bytes,NULL,sizeof bytes);
 const struct ub_bus_op *audio = ub_bus_audio_ops(&op_count);
 memcpy(ops,audio,op_count*sizeof *ops);
 admitted = -1;
 bus_event(&(struct ub_bus_server_event){.kind=UB_BUS_SEV_REQUEST});
 CHECK(admitted>=0);
 return admitted==1;
}

static uint32_t status_gen = 2;   /* the store's attachment */
void ub_store_status(const struct ub_store *s, struct ub_store_state_hdr *st) {
 CHECK(s==&store);
 *st = (struct ub_store_state_hdr){.boot_lo=1,.media_gen=status_gen,.media_state=UB_STORE_M_VERIFIED};
}
int ub_store_volume(const struct ub_store *s, struct ub_ufs_media *vol, uint32_t *gen) {
 CHECK(s==&store);
 *vol = (struct ub_ufs_media){.version=3,.disk_sectors=1000,.vbr_digest=7,
                             .fs=UB_UFS_FS_FAT32,.flags=UB_UFS_ID_VOLUME};
 *gen = 2;
 return 1;
}
static unsigned long long clock_now = 1000;   /* engage's clock, stepped by the cases */
unsigned long long ub_now_ms(void) { return clock_now; }
static unsigned changes;
void ub_store_changed(struct ub_store *s, uint8_t domain, unsigned urgency) {
 CHECK(s==&store && domain==UB_STORE_D_AUDMEM && urgency==UB_STORE_NOW);
 changes++;
}
static uint64_t head_size = 3;   /* the HEAD job a case expects: the picked file's size and path */
static const char *head_path = "one.wav";
int ub_store_read_exact(struct ub_store *s, const struct ub_bus_media_ref *ref,
                        const uint8_t *path, size_t n, unsigned kind, uint64_t size,
                        void *user, uint32_t *id) {
 CHECK(s==&store && ref->media_gen==2 && ref->store_boot_lo==1);
 if (kind==UB_UFS_HEAD) CHECK((n==strlen(head_path) && !memcmp(path,head_path,n) && size==head_size) || (n==8 && !memcmp(path,"one.FLAC",8)));   /* or the track before it, anew */
 else CHECK(kind==UB_UFS_SYNC && !size && n==endpoint.audio.topic.length && !memcmp(path,endpoint.audio.path,n));
 CHECK(user==&endpoint.audio.head);
 *id = kind==UB_UFS_HEAD?9:10;
 return 0;
}

static void companion(const char *map) {
 struct audio_owner *a=&endpoint.audio;
 if (!a->submit || !a->sync) return;
 CHECK(audio_pass(a) && a->ticket==10 && !a->topic.action);
 struct ub_store_event ev={.verified=1,.kind=UB_STORE_EV_JOB_DONE};
 ev.u.job.job_id=10; ev.u.job.res.media_gen=2;
 ev.u.job.res.op_class[0][0]=map?UB_UFS_DONE:UB_UFS_ABSENT;
 ev.u.job.bytes=(const uint8_t *)map; ev.u.job.n=map?strlen(map):0;
 a->head.on_event(&a->head,&ev);
}
static void head_completion(void) {
 struct audio_owner *a = &endpoint.audio;
 *a=(struct audio_owner){0}; ub_am_init(&a->mem);
 struct ub_ai_topic t = {.h={.boot=1,.media=2,.pid=3,.birth=4,.load=5},.state={.actual=UB_AI_DISC}};
 serving = 1;
 peer = (struct ub_bus_peer){UB_BUS_ROLE_BDV,3,4};
 store_state = 1;
 CHECK(!audio_pass(a));
 CHECK(request(UB_AUD_REPORT,&t));
 if (!admitted) return;
 peer.role = UB_BUS_ROLE_CTL;
 t.action = UB_AI_PICK;
 t.path = (uint8_t *)"one.txt"; t.length = 7; t.size = 3;
 CHECK(!request(UB_AUD_SET,&t) && !a->submit);
 t.path = (uint8_t *)"one.ac2";
 CHECK(!request(UB_AUD_SET,&t) && !a->submit);
 t.path = (uint8_t *)"one.Ac3";
 CHECK(request(UB_AUD_SET,&t) && a->submit && !a->topic.action);
 t.h.rev = a->topic.h.rev;
 t.path = (uint8_t *)"one.wav";
 CHECK(request(UB_AUD_SET,&t) && a->submit && !a->topic.action);
 memset(bytes,0,sizeof bytes);
 CHECK(!memcmp(a->path,"one.wav",7) && !request(UB_AUD_SET,&t));
 struct ub_store_event ev = {.verified=1,.kind=UB_STORE_EV_JOB_DONE};
 ev.u.job.res.media_gen = 2;
 ev.u.job.bytes = (const uint8_t *)"abc";
 ev.u.job.n = 3;
 CHECK(audio_pass(a) && !a->submit && a->ticket==9);
 ev.u.job.job_id = 8;
 audio_head(&a->head,&ev);
 CHECK(a->ticket==9 && !a->topic.action);
 ev.u.job.job_id++;
 CHECK(a->head.on_event==audio_head);
 if (a->head.on_event) a->head.on_event(&a->head,&ev);
 companion(NULL);
 CHECK(!a->ticket && a->topic.action==UB_AI_PICK && a->topic.digest[0]==0xba && a->topic.digest[31]==0xad);
 for (unsigned i=0; i<4; i++) {
  t.h.rev = a->topic.h.rev;
  CHECK(request(UB_AUD_SET,&t));
  a->ticket = 9;
  a->submit = 0;
  ev.verified = i!=0;
  ev.u.job.res.media_gen = i==1 ? 3 : 2;
  ev.u.job.n = i==2 ? 2 : 3;
  ev.u.job.res.late = i==3;
  audio_head(&a->head,&ev);
  CHECK(!a->topic.action && !a->topic.state.pending && a->topic.state.reason==UB_AI_LOST);
 }
 t.h.rev = a->topic.h.rev;
 t.action = UB_AI_OFF;
 a->ticket = 9;
 ev.u.job.res.late = 0;
 CHECK(request(UB_AUD_SET,&t));
 audio_head(&a->head,&ev);
 CHECK(a->topic.action==UB_AI_OFF && !a->ticket && published);
 struct ub_bus_server_event link = {.kind=UB_BUS_SEV_SESSION,.end=UB_BUS_END_DETACHED,
                                    .peer={UB_BUS_ROLE_BDV,3,4}};
 bus_event(&link);
 CHECK(a->topic.h.load==5 && a->topic.action==UB_AI_OFF);
 link.end = UB_BUS_END_GONE;
 bus_event(&link);
 CHECK(!a->topic.h.load && !a->topic.action && a->topic.h.boot==1);
}
/* A WAV head as an encoder writes it: RIFF/WAVE, fmt (PCM 1 or float 3), 24 bytes of whole stereo frames. */
static void wav_head(uint8_t *b, unsigned tag, unsigned rate, unsigned bits) {
 static const uint8_t h[68]={'R','I','F','F',60,0,0,0,'W','A','V','E','f','m','t',' ',16,0,0,0,0,0,2,0,
                             0,0,0,0,0,0,0,0,0,0,0,0,'d','a','t','a',24,0,0,0};
 memcpy(b,h,sizeof h);
 b[20]=(uint8_t)tag; ub_bus_put32(b+24,0); b[24]=rate&255; b[25]=(rate>>8)&255; b[26]=(rate>>16)&255;
 b[32]=(uint8_t)(2*bits/8); b[34]=(uint8_t)bits;
 unsigned byte_rate=rate*2*bits/8; b[28]=byte_rate&255; b[29]=(byte_rate>>8)&255; b[30]=(byte_rate>>16)&255; b[31]=byte_rate>>24;
}
/* A 44.1 kHz or float WAV plays through the decoder. engage reads the verified head once: a
 * variant the native rule refuses is granted the decoder (pcm 1) at the pick, an edit cannot take it native, and
 * a native 48 kHz WAV keeps the native route. */
static void wav_decoded_route(void) {
 struct audio_owner *a=&endpoint.audio;
 static const struct { unsigned tag,rate,bits; int decoded; const char *path; } v[]={
  {1,44100,16,1,"one.wav"},{3,48000,32,1,"one.W64"},{1,48000,24,0,"one.wav"},{1,44100,16,0,"one.ac3"}};   /* RIFF-wrapped AC-3: not a WAV */
 for (unsigned i=0;i<4;i++) {
  *a=(struct audio_owner){0}; ub_am_init(&a->mem);
  store_state=serving=1;
  a->topic.h=(struct ub_ai_scope){.boot=1,.media=2,.pid=3,.birth=4,.load=5};
  peer=(struct ub_bus_peer){UB_BUS_ROLE_CTL,3,4};
  uint8_t head[68];
  wav_head(head,v[i].tag,v[i].rate,v[i].bits);
  head_size=sizeof head; head_path=v[i].path;
  struct ub_ai_topic pick={.h=a->topic.h,.action=UB_AI_PICK,.size=sizeof head,.path=(const uint8_t *)v[i].path,.length=7};
  CHECK(request(UB_AUD_SET,&pick) && audio_pass(a) && a->ticket==9);
  struct ub_store_event ev={.verified=1,.kind=UB_STORE_EV_JOB_DONE};
  ev.u.job.res.media_gen=2; ev.u.job.job_id=9; ev.u.job.bytes=head; ev.u.job.n=sizeof head;
  audio_head(&a->head,&ev); companion(NULL);
  CHECK(a->topic.action==UB_AI_PICK && a->wav_decoded==v[i].decoded && a->topic.pcm==v[i].decoded &&
        a->granted==1);   /* a native pick too: its outputs may need PCM */
  if (!v[i].decoded) continue;
  /* playing on the decoder: a Sync edit with pcm 0 (as the page sends Sync for a WAV) stays on it */
  a->granted=0; a->child[0].pid=getpid();
  a->topic.state=(struct ub_ai_status){.actual=UB_AI_EXTERNAL,.active=a->topic.h.rev};
  a->topic.route=1; a->topic.action=UB_AI_NONE;
  struct ub_ai_topic edit=a->topic; edit.action=UB_AI_EDIT; edit.pcm=0; ub_bus_put32(edit.edit.v,120);
  CHECK(request(UB_AUD_SET,&edit) && a->topic.pcm==1 && a->topic.state.pending==UB_AI_PICK);
  a->child[0].pid=0;
 }
 head_size=3; head_path="one.wav";
}
static int missing;
static int plan_fw;   /* 0: apl_bdv 1.82, 1: apl_bdv 1.85: the library identities its plan must name */
static int plan_library(struct ub_plan_builder *b, const char *path, const char *sha) {
 /* [firmware][libavcc, libavd]: the extracts' sha256 (1.82 and 1.85, appfs/dtvrec/lib) */
 static const char *const want[2][2] = {
  {"55f2ae5b24a2b6cab3800ace2c2c2b6a94b76dd45994cc34443de90073babe56","766fd7245412d7f960db233079096424050ea6942b6df53358c39ef3ccd402c3"},
  {"ec065d2396117e633df4b1ea7f16247edf88263b7a8fa012f1bbb4abac1026e3","9e2e9a04eda8b7525bcd46c3d9a2945a08409dd7c5a597a6352db2b04a66e2b6"}};
 int caller = !strcmp(path,"/usr/dtvrec/lib/libavd.so");
 CHECK(caller || !strcmp(path,"/usr/dtvrec/lib/libavcc.so"));
 CHECK(!strcmp(sha,want[plan_fw][caller]));
 if (missing == (caller ? 1 : 2)) return -1;
 return ub_plan_add_module(b,strrchr(path,'/')+1,(struct ub_plan_identity){1,2+caller,100},0,0);
}
/* Both verified apl_bdv builds (1.82, 1.85) take the audio unit with their own libavd and libavcc identities; a
 * missing library adds none; an apl_bdv of neither build adds no audio unit. */
static void dts_plan(void) {
 static struct ub_plan_builder b;
 static const char *const bdv[2] = {UB_SHA256_APL_BDV,"07f150cf640cf63a91a25994197ae26fb91f755e38b8a8313ee9c00a9280899f"};
 struct ub_part *p = ub_module_external_audio.parts;
 CHECK(ub_module_external_audio.enabled && ub_module_external_audio.part_count==1 && !p->guarded);
 for (plan_fw=0; plan_fw<2; plan_fw++) for (missing=0; missing<3; missing++) {
  const char *sha = bdv[plan_fw];
  CHECK(!ub_plan_begin(&b,sha,(struct ub_plan_identity){1,1,1},0,0,1));
  CHECK(!ub_plan_add_payload(&b,&ub_payload_external_subtitles_precision_source,
                             ub_payload_variant(&ub_payload_external_subtitles_precision_source,sha),NULL,0));
  CHECK(!p->plan(p,&b,sha) && !b.error && b.units==(missing ? 1u : 2u));
  CHECK(!strcmp(b.unit[0].name,"external_subtitles_precision_source") && !b.unit[0].guards);
  if (!missing) {
   CHECK(!strcmp(b.unit[1].name,"external_audio_libavd") && b.unit[1].module==2);
   CHECK(b.unit[1].guards==1 && b.unit[1].guard[0].has_digest && b.unit[1].guard[0].id.ino==b.module[1].id.ino);
   CHECK(!strcmp(b.unit[1].guard[0].path,"/usr/dtvrec/lib/libavd.so") &&
         b.unit[1].guard[0].digest[0]==(plan_fw ? 0x9e : 0x76));
  }
 }
 static const char other[] = "0000000000000000000000000000000000000000000000000000000000000000";
 plan_fw = 0;
 CHECK(!ub_plan_begin(&b,other,(struct ub_plan_identity){1,1,1},0,0,1));
 CHECK(!p->plan(p,&b,other) && !b.error && !b.units);
}

static void filter_receipts(const char *path) {
 struct audio_owner *a = &endpoint.audio;
 struct ub_ai_topic t = {.h={.boot=1,.media=2,.pid=getpid(),.birth=4,.load=5},
                         .action=UB_AI_PICK,.size=3,.length=strlen(path),.path=(const uint8_t *)path};
 *a = (struct audio_owner){.topic.h=t.h}; ub_am_init(&a->mem);
 peer = (struct ub_bus_peer){UB_BUS_ROLE_CTL,3,4};
 serving = store_state = 1;
 char file[256];
 snprintf(file,sizeof file,UB_PREMAIN_RECEIPTS "/%d",getpid());
 CHECK(!mkdir(UB_PREMAIN_DIR,0700) && !mkdir(UB_PREMAIN_RECEIPTS,0700));
 int fd = open(file,O_WRONLY|O_CREAT|O_EXCL|O_CLOEXEC,0600);
 CHECK(fd>=0);
 if (fd<0) return;
 for (int i=0; i<6; i++) {
  CHECK(!ftruncate(fd,0) && lseek(fd,0,SEEK_SET)==0);
  CHECK(dprintf(fd,"UBR1 %d %d %d unit=external_subtitles_precision_source:%s unit=external_audio_libavd:%s%s",
                getpid(),i==2 ? 3 : 4,fd,i==0 ? "guard":"installed",i==1 ? "guard":"installed",i==3 ? "" : "\n")>0);
  if (i<4) { CHECK(!request(UB_AUD_SET,&t) && !a->submit); continue; }
  struct ub_ai_topic malformed=t;
  malformed.path=(const uint8_t *)"oneXac3";
  malformed.length=strlen("oneXac3");
  CHECK(!request(UB_AUD_SET,&malformed) && !a->submit);
  CHECK(request(UB_AUD_SET,&t) && a->submit);
  a->submit=0; a->ticket=9;
  if (i==5) CHECK(!close(fd));
  struct ub_store_event ev = {.verified=1,.kind=UB_STORE_EV_JOB_DONE};
  ev.u.job.res.media_gen=2; ev.u.job.job_id=9;
  ev.u.job.bytes=(const uint8_t *)"abc"; ev.u.job.n=3;
  audio_head(&a->head,&ev); companion(NULL);
  CHECK(a->topic.action==(i==4 ? UB_AI_PICK : UB_AI_NONE));
  t.h.rev=a->topic.h.rev;
 }
 CHECK(!request(UB_AUD_SET,&t));
 t.path=(const uint8_t *)"one.ac3";
 t.length=strlen("one.ac3");
 CHECK(request(UB_AUD_SET,&t));
 CHECK(!unlink(file) && !rmdir(UB_PREMAIN_RECEIPTS) && !rmdir(UB_PREMAIN_DIR));
}
static void dts_receipts(void) { filter_receipts("one.DtS"); }
static void thd_receipts(void) { filter_receipts("one.ThD"); }
static void ec3_receipts(void) {
 CHECK(ub_ai_filter_coding("x.eac3",6)==0x84 && ub_ai_filter_coding("x.Ec3",5)==0x84);
 CHECK(!ub_ai_filter_coding(".eac3",5) && !ub_ai_filter_coding(".ec3",4));
 CHECK(!ub_ai_filter_coding("xxeac3",6) && !ub_ai_filter_coding("xxec3",5));
 CHECK(!ub_ai_filter_coding("x.eac\x13",6) && !ub_ai_filter_coding("x.ec\x13",5));
 filter_receipts("one.Ec3");
 filter_receipts("one.EaC3");
}

/* An MKA pick without PCM may pass its cinema track through, so it needs
 * the libavd pair like a coded suffix. With PCM, or as FLAC, it does not. */
static void mka_receipts(void) {
 const char *alias[]={"a.TrueHD","a.dtshd","a.DTSMA","a.dtshr","a.MPA","a.MOV","a.M4B","a.aif","a.AIFF"};
 for (unsigned i=0;i<sizeof alias/sizeof *alias;i++) {
  const struct ub_ai_kind *k=ub_ai_kind(alias[i],strlen(alias[i]));
  CHECK(k && k->coding==(i==0 ? 0x83 : i<4 ? 0x82 : 0) && k->decode==(i>=4) && k->cinema==(i==5 || i==6));
 }
 struct audio_owner *a=&endpoint.audio;
 static const char *const path[]={"one.MkA","one.WebM","one.mka","one.flac"};
 static const uint8_t pcm[]={0,0,1,0};
 for (unsigned i=0;i<4;i++) {
  struct ub_ai_topic t={.h={.boot=1,.media=2,.pid=getpid(),.birth=4,.load=5},.action=UB_AI_PICK,.size=3,
                        .pcm=pcm[i],.length=strlen(path[i]),.path=(const uint8_t *)path[i]};
  *a=(struct audio_owner){.topic.h=t.h}; ub_am_init(&a->mem);
  peer=(struct ub_bus_peer){UB_BUS_ROLE_CTL,3,4};
  serving=store_state=1;
  CHECK(request(UB_AUD_SET,&t) && a->submit);   /* no receipts at all */
  a->submit=0; a->ticket=9;
  struct ub_store_event ev={.verified=1,.kind=UB_STORE_EV_JOB_DONE};
  ev.u.job.res.media_gen=2; ev.u.job.job_id=9; ev.u.job.bytes=(const uint8_t *)"abc"; ev.u.job.n=3;
  audio_head(&a->head,&ev); companion(NULL);
  CHECK(a->topic.action==(i>1 ? UB_AI_PICK : UB_AI_NONE));
 }
}
int ub_flac_command(int argc,char **argv) { (void)argc; (void)argv; return -1; }
int ub_log_line(const char *channel,const char *fmt,...) { (void)channel; (void)fmt; return 0; }
static int starts;
pid_t ub_flac_start(int fd,uint32_t bdv) {
 CHECK(bdv==3);
 ++starts;
 close(fd);
 pid_t pid=fork();
 if (!pid) { for (;;) pause(); }
 return pid;
}
/* The previous track, cell by cell. A (one.FLAC, a decoder's, with its own wrong and ignored sync file) plays. Keys and
 * events: B, C a raw file; b the same, its head not read yet; s a raw file with a wrong sync file; e an edit; y Yellow;
 * o Off; t the next title; x another stick; g apl_bdv goes. apl_bdv: n the change has begun; r the pick is refused; p it
 * plays; w its word; j a jump; a other outputs; d the disc plays; v B has begun, no sound yet; u B, never heard of, is
 * silenced for the pick. ends: A, B the topic names it, s A with the refused sync
 * file named beside it, - nothing previous and nothing kept. */
static const struct { const char *does; char ends; } previous_rows[]={
 {"Cr",'A'},{"jCr",'A'},{"eCr",'A'},{"ewCr",'A'},{"BCr",'A'},{"BjCr",'A'},{"bCr",'A'},{"sCr",'A'},{"ByCr",'A'},{"swCr",'A'},{"BrCr",'A'},
 {"BnywCr",'-'},{"oCr",'-'},{"odCr",'-'},{"Bp",'B'},{"BpCr",'B'},{"Bnr",'-'},{"sw",'s'},{"swj",'s'},{"swy",'A'},{"swyw",'A'},{"swa",'A'},
 {"dC",'-'},{"dBC",'-'},{"dBvC",'-'},{"dBCuB",'-'},
 {"Byw",'A'},{"Bnyw",'A'},{"Bo",'-'},{"Brodjb",'-'},{"Brd",'-'},{"Bt",'-'},{"Bx",'-'},{"Bg",'-'},{"Brj",'A'},{"Crjj",'A'},
};
/* the decoder of revision rev, if one runs: its slot, else -1 */
static int decoder(const struct audio_owner *a,uint32_t rev) {
 for (int i=0;i<2;i++) if (a->child[i].pid>0 && a->child[i].source.rev==rev) return i;
 return -1;
}
/* it runs and nobody ends it */
static int lives(const struct audio_owner *a,uint32_t rev) { int i=decoder(a,rev); return i>=0 && !a->child[i].stopping; }
/* BDV closed its lane: it exits on EOF, and engage's next pass finds it */
static void leaves(const struct audio_owner *a,uint32_t rev) {
 siginfo_t gone;
 int i=decoder(a,rev);
 CHECK(i>=0);
 if (i<0) return;
 kill(a->child[i].pid,SIGTERM);
 CHECK(!waitid(P_PID,a->child[i].pid,&gone,WEXITED|WNOWAIT));
}
/* engage ends it by itself within one pass, and the next one finds it gone */
static int ended(struct audio_owner *a,uint32_t rev) {
 siginfo_t gone;
 audio_pass(a);
 int i=decoder(a,rev);
 if (i<0 || !a->child[i].stopping) return 0;
 CHECK(!waitid(P_PID,a->child[i].pid,&gone,WEXITED|WNOWAIT));
 audio_pass(a);
 return decoder(a,rev)<0;
}
static void none_left(struct audio_owner *a) {
 for (int i=0;i<2;i++) if (a->child[i].pid>0) { kill(a->child[i].pid,SIGKILL); waitpid(a->child[i].pid,NULL,0); a->child[i].pid=0; }
}
static void previous_walk(struct audio_owner *a,const __typeof__(*previous_rows) *row,const struct ub_store_event *ev) {
 struct ub_ai_topic *t=&a->topic;
 int heard=1, was=failures;                       /* apl_bdv's one rule: A sounds until a change without keep reaches it */
 unsigned route0=t->route, active=t->h.rev;
 t->error_line=2; t->edit.v[8]=4; t->channels=6;
 for (const char *c=row->does;*c;c++) {
  struct ub_ai_topic q={.h=t->h,.action=*c=='y' ? UB_AI_CANCEL : *c=='o' ? UB_AI_OFF : *c=='e' ? UB_AI_EDIT : UB_AI_PICK};
  if (strchr("BbCseyo",*c)) {                     /* a request */
   if (*c=='e') { q.pick=t->pick; q.token=t->token; q.edit=t->edit; ub_bus_put32(q.edit.v,250); }
   head_path=*c=='C' ? "two.ac3" : "one.ac3";
   if (strchr("BbCs",*c)) { q.path=(const uint8_t *)head_path; q.length=7; q.size=3; q.pcm=1; }
   peer.role=UB_BUS_ROLE_CTL;
   CHECK(request(UB_AUD_SET,&q) && (!q.path || (!t->channels && !t->error_line)));
   if (strchr("BCs",*c)) { audio_pass(a); audio_head(&a->head,ev); companion(*c=='s' ? "bad\n" : NULL); }
  } else if (*c=='x') { status_gen=3; audio_pass(a); }
  else if (*c=='g') bus_event(&(struct ub_bus_server_event){.kind=UB_BUS_SEV_SESSION,.end=UB_BUS_END_GONE,.peer={UB_BUS_ROLE_BDV,3,4}});
  else {                                          /* apl_bdv's report about the topic it has now */
   struct ub_ai_topic r={.h=t->h,.state={.reason=t->state.reason}};
   int waits=t->state.pending==UB_AI_PICK;
   if (*c=='n' || *c=='d' || *c=='t' || (waits && !t->keep)) heard=0;
   if (*c=='r') { r.state.reason=UB_AI_FORMAT; waits=0; }
   if (*c=='p') { waits=0; heard=1; r.route=2; }
   if (!waits && heard) active=t->h.rev;
   if (*c=='t') { r.h.load++; r.h.rev=0; }
   else if (*c=='j') r.state.pending=t->state.pending;
   else if (*c=='u') r.state=(struct ub_ai_status){.actual=UB_AI_EXTERNAL,.active=active+1,.pending=UB_AI_PICK};
   else if (*c=='v') ;
   else r.state=(struct ub_ai_status){.actual=heard || waits ? UB_AI_EXTERNAL : UB_AI_DISC,.active=heard || waits ? active : 0,
                                      .pending=waits ? UB_AI_PICK : 0,.reason=r.state.reason};
   r.keep=heard && !waits && *c!='p' && t->state.pending!=UB_AI_OFF && !(c==row->does);
   r.again=*c=='a'; r.scan=*c=='j' ? 31 : 0;
   peer.role=UB_BUS_ROLE_BDV;
   CHECK(request(UB_AUD_REPORT,&r));
   if (*c=='j' && c==row->does) CHECK(t->state.actual==UB_AI_UNKNOWN && t->route==route0);
  }
  for (int i=0;i<3;i++) audio_pass(a);
 }
 if (row->ends=='-') CHECK(!a->previous && !t->keep);
 else if (row->ends=='B') CHECK(t->length==7 && !memcmp(t->path,"one.ac3",7) && !a->previous && !t->error_line);
 else {
  CHECK(t->length==8 && !memcmp(t->path,"one.FLAC",8));
  CHECK(row->ends=='s' ? t->failed.length==7 && !memcmp(t->failed.path,"one.ac3",7) && t->error_line==1 : !t->failed.length);
  if (!strchr(row->does,'n')) {                              /* never stopped: whole, with its own line, settings and decoder */
   CHECK(t->edit.v[8]==4 && !ub_bus_get32(t->edit.v) && t->channels==6 && (row->ends=='s' || t->error_line==2) && lives(a,t->state.pending ? a->old.topic.h.rev : t->h.rev));
   CHECK(t->state.pending || (!a->previous && t->keep && t->route==route0 && t->pick && t->token==5));
  } else CHECK(t->state.pending==UB_AI_PICK && a->previous);  /* it starts anew */
 }
 if (failures!=was) printf("previous_track: row %s\n",row->does);
 none_left(a);
 status_gen=2; peer.role=UB_BUS_ROLE_CTL; head_path="one.wav";
}
static void run_owner(int edit) {
 starts=0;
 struct audio_owner *a=&endpoint.audio;
 *a=(struct audio_owner){0}; ub_am_init(&a->mem);
 store_state=serving=1;
 a->topic.h=(struct ub_ai_scope){.boot=1,.media=2,.pid=3,.birth=4,.load=5};
 peer=(struct ub_bus_peer){UB_BUS_ROLE_CTL,3,4};
 struct ub_ai_topic pick={.h=a->topic.h,.action=UB_AI_PICK,.size=3,.path=(uint8_t *)"one.FLAC",.length=8};
 CHECK(request(UB_AUD_SET,&pick));
 a->submit=0; a->ticket=9;
 struct ub_store_event ev={.verified=1,.kind=UB_STORE_EV_JOB_DONE};
 ev.u.job.res.media_gen=2; ev.u.job.job_id=9; ev.u.job.bytes=(const uint8_t *)"abc"; ev.u.job.n=3;
 audio_head(&a->head,&ev); companion(NULL);
 CHECK(a->granted);
 struct ub_bus_server_event hand={.kind=UB_BUS_SEV_LANE,.peer={UB_BUS_ROLE_BDV,3,4},
    .lane={.boot=1,.load=5,.media=2,.pick=1}};
 for (unsigned i=0;i<3;i++) {
  hand.lane.fd=open("/dev/null",O_RDONLY);
  hand.peer.birth=i?4:9;
  bus_event(&hand);
  CHECK(fcntl(hand.lane.fd,F_GETFD)<0 && errno==EBADF);
  CHECK(starts==(i?1:0));
 }
 CHECK(lives(a,1) && !a->granted);
 if (decoder(a,1)<0) return;
 struct ub_ai_topic report={.h=a->topic.h,.state={.pending=UB_AI_PICK}};
 report.tracks.n=2; report.choosing=1;
 for (int j=0;j<2;j++) {
  report.tracks.row[j][0]=j+4; report.tracks.row[j][8]=1;
  memcpy(report.tracks.row[j]+11,"eng",3);
 }
 peer.role=UB_BUS_ROLE_BDV;
 CHECK(request(UB_AUD_REPORT,&report));
 peer.role=UB_BUS_ROLE_CTL;
 pick.h=a->topic.h; pick.action=UB_AI_CHOOSE; pick.pick=pick.h.rev; pick.token=7;
 CHECK(!request(UB_AUD_SET,&pick));
 pick.token=5;
 CHECK(request(UB_AUD_SET,&pick) && lives(a,2) && starts==1);
 CHECK(!request(UB_AUD_SET,&pick));
 a->topic.state=(struct ub_ai_status){.actual=UB_AI_UNKNOWN};
 audio_pass(a);
 CHECK(lives(a,2)); /* seek temporarily loses serving evidence */
 a->topic.state=(struct ub_ai_status){.actual=UB_AI_EXTERNAL,.active=2};
 a->topic.route=2; a->topic.action=UB_AI_NONE;
 pick=a->topic; pick.action=UB_AI_EDIT; pick.edit.v[4]=2;
 CHECK(request(UB_AUD_SET,&pick) && a->topic.state.reason==UB_AI_SETTING);
 audio_pass(a);
 CHECK(lives(a,2) && a->topic.state.active==2 && a->topic.h.rev==2);
 if (edit==4) {   /* Original -> PCM on the chosen track keeps the track (no new list, no choice) */
  pick.edit.v[4]=0; pick.pcm=1;
  CHECK(request(UB_AUD_SET,&pick) && a->topic.h.rev==3 && a->topic.token==5 && a->topic.pcm==1 &&
        a->topic.state.pending==UB_AI_PICK && a->topic.state.reason==UB_AI_OK);
  audio_pass(a);
  CHECK(lives(a,2) && a->topic.action==UB_AI_EDIT && a->granted && a->topic.token==5 && a->topic.pcm==1);
  none_left(a);
  return;
 }
 if (edit==3) {   /* a fresh pick of another file: its HEAD at once, and the old decoder plays on */
  struct ub_ai_topic other={.h=a->topic.h,.action=UB_AI_PICK,.size=3,.path=(uint8_t *)"one.wav",.length=7};
  CHECK(request(UB_AUD_SET,&other) && a->submit==1 && a->topic.h.rev==3 && a->topic.keep);
  audio_pass(a);
  CHECK(lives(a,2) && !a->submit && a->ticket==9 && a->topic.state.pending==UB_AI_PICK);
  none_left(a);
  return;
 }
 if (edit>=20) { previous_walk(a,previous_rows+edit-20,&ev); return; }
 if (edit==5) {   /* the next track's decoder runs beside the old one, which goes when BDV says that the next one plays. There is no third */
  struct ub_ai_topic other={.h=a->topic.h,.action=UB_AI_PICK,.size=3,.path=(uint8_t *)"one.ac3",.length=7,.pcm=1};
  other.edit.v[7]=1;
  head_path="one.ac3";
  CHECK(request(UB_AUD_SET,&other) && a->topic.h.rev==3 && a->topic.keep && !a->topic.scan);
  audio_pass(a);
  CHECK(lives(a,2) && !a->submit && a->ticket==9);
  audio_head(&a->head,&ev); companion(NULL);
  CHECK(a->topic.action==UB_AI_PICK && a->granted && lives(a,2) && a->topic.keep);
  audio_pass(a);
  struct ub_ai_topic wait={.h=a->topic.h,.state={.actual=UB_AI_EXTERNAL,.active=2,.pending=UB_AI_PICK},.scan=40};
  peer.role=UB_BUS_ROLE_BDV;
  CHECK(request(UB_AUD_REPORT,&wait) && a->topic.scan==40);
  for (int i=0;i<4;i++) { clock_now += 60000; audio_pass(a); }   /* minutes of scanning change nothing */
  CHECK(lives(a,2) && a->topic.state.pending==UB_AI_PICK && a->topic.state.active==2);
  wait.scan=0; wait.film=1;
  CHECK(request(UB_AUD_REPORT,&wait));
  for (int i=0;i<4;i++) { clock_now += 60000; audio_pass(a); }   /* minutes of a pause neither */
  CHECK(lives(a,2) && a->topic.state.pending==UB_AI_PICK && a->topic.film==1);
  hand.lane.pick=3; hand.lane.fd=open("/dev/null",O_RDONLY);
  bus_event(&hand);
  audio_pass(a);
  CHECK(starts==2 && lives(a,2) && lives(a,3) && !a->lane.kind && !a->granted);
  peer.role=UB_BUS_ROLE_CTL;                      /* another pick: the one before it may have begun, so its decoder stays until BDV says */
  other.h=a->topic.h;
  CHECK(request(UB_AUD_SET,&other) && a->topic.h.rev==4 && !a->topic.film);
  audio_pass(a);
  CHECK(lives(a,2) && lives(a,3) && a->ticket==9);
  audio_head(&a->head,&ev); companion(NULL);
  hand.lane.pick=4; hand.lane.fd=open("/dev/null",O_RDONLY);
  bus_event(&hand);
  audio_pass(a);
  CHECK(starts==2 && a->lane.kind && fcntl(hand.lane.fd,F_GETFD)>=0);   /* a third waits for a reap */
  leaves(a,3);
  audio_pass(a);
  CHECK(starts==3 && lives(a,2) && lives(a,4) && !a->lane.kind);
  a->granted=1; hand.lane.fd=open("/dev/null",O_RDONLY);
  bus_event(&hand);
  int held=hand.lane.fd;
  CHECK(a->lane.kind);
  pick.h=a->topic.h; pick.action=UB_AI_OFF;
  CHECK(request(UB_AUD_SET,&pick));
  CHECK(ended(a,2) && !a->lane.kind && starts==3 && fcntl(held,F_GETFD)<0 && !lives(a,4));   /* nobody's lane any more */
  none_left(a);
  head_path="one.wav";
  return;
 }
 uint32_t rev=2;
 if (edit) {   /* another setting is another decoder of the same file: both run until BDV says that the new one plays */
  rev=3;
  pick.edit.v[4]=0; ub_bus_put32(pick.edit.v,10);
  CHECK(request(UB_AUD_SET,&pick) && !a->submit && a->topic.action==UB_AI_EDIT && a->granted && a->topic.keep);
  struct ub_ai_topic mid={.h=a->topic.h,.state={.actual=UB_AI_EXTERNAL,.active=2}};
  mid.h.rev=2;                                    /* BDV reports its adopted revision only: not a word on 3 */
  peer.role=UB_BUS_ROLE_BDV;
  CHECK(!request(UB_AUD_REPORT,&mid));
  audio_pass(a);
  CHECK(lives(a,2) && a->topic.pick==1 && a->topic.token==5 && a->topic.h.rev==3);
  hand.lane.pick=3; hand.lane.fd=open("/dev/null",O_RDONLY);
  bus_event(&hand);
  audio_pass(a);
  CHECK(starts==2 && lives(a,2) && lives(a,3));
  mid.h=a->topic.h; mid.state.active=3; mid.route=1;
  CHECK(request(UB_AUD_REPORT,&mid) && ended(a,2) && lives(a,3));
  peer.role=UB_BUS_ROLE_CTL;
 }
 pick.h=a->topic.h; pick.action=UB_AI_OFF;
 CHECK(request(UB_AUD_SET,&pick) && !a->topic.route);
 CHECK(ended(a,rev));
}


/* An Off still in flight in apl_bdv reports its own revision: it never cancels the newer pick's preparation. */
static void off_in_flight_keeps_pick(void) {
 struct audio_owner *a=&endpoint.audio;
 *a=(struct audio_owner){0}; ub_am_init(&a->mem);
 store_state=serving=1;
 a->topic.h=(struct ub_ai_scope){.boot=1,.media=2,.pid=3,.birth=4,.load=5,.rev=1};
 peer=(struct ub_bus_peer){UB_BUS_ROLE_CTL,3,4};
 struct ub_ai_topic pick={.h=a->topic.h,.action=UB_AI_PICK,.size=3,.path=(uint8_t *)"one.FLAC",.length=8};
 CHECK(request(UB_AUD_SET,&pick) && a->topic.h.rev==2 && a->submit==1);
 struct ub_ai_topic rep={.h=a->topic.h,.state={.pending=UB_AI_OFF}};
 rep.h.rev=1;                                   /* BDV's adopted revision: the Off */
 peer.role=UB_BUS_ROLE_BDV;
 request(UB_AUD_REPORT,&rep);
 CHECK(a->submit==1 && a->topic.state.pending==UB_AI_PICK && a->topic.h.rev==2);
 peer.role=UB_BUS_ROLE_CTL;
}
/* Accept an audio SET from apl_dispsrv and reject it from bdplay. */
static void ui_role_sets(void) {
 struct audio_owner *a=&endpoint.audio;
 *a=(struct audio_owner){0}; ub_am_init(&a->mem);
 store_state=serving=1;
 a->topic.h=(struct ub_ai_scope){.boot=1,.media=2,.pid=3,.birth=4,.load=5,.rev=1};
 struct ub_ai_topic off={.h=a->topic.h,.action=UB_AI_OFF};
 peer=(struct ub_bus_peer){UB_BUS_ROLE_BDPLAY,3,4};
 CHECK(!request(UB_AUD_SET,&off) && a->topic.h.rev==1);
 peer.role=UB_BUS_ROLE_DISPSRV;
 CHECK(request(UB_AUD_SET,&off) && a->topic.h.rev==2 && a->topic.state.pending==UB_AI_OFF);
 peer.role=UB_BUS_ROLE_CTL;
}
static void flac_owner(void) { run_owner(0); }
/* A newer pick never ends the old decoder, and never waits for it. */
static void two_decoders(void) { run_owner(1); run_owner(3); }
static void no_third_decoder(void) { run_owner(5); }
static void previous_track(void) { for (unsigned i=0;i<sizeof previous_rows/sizeof *previous_rows;i++) run_owner(20+(int)i); }
static void pcm_toggle_keeps_track(void) { run_owner(4); }
static void sync_map(void) {
 const char map[]="ub820-sync 1\r\naudio-fps 25\nat 0:00:00.000 offset +0.120\nat 0:00:03.000 offset +1.120";
 struct ub_ai_edit x={0};
 CHECK(!audio_map(&x,(const uint8_t *)map,strlen(map)));
 struct ub_ai_topic left={.edit=x},right=left;
 CHECK(!changed_settings(&left,&right));
 right.edit.map[17]^=1;
 CHECK(changed_settings(&left,&right));
 CHECK(x.map[0]==3 && ub_ai_rows(&x)==2 && ub_ai_at(&x,1)==3000 && ub_ai_offset(&x,1)==1120);
 const char *bad[]={"ub820-sync 1\r","\xef\xbb\xbfub820-sync 1","ub820-sync 1\nat 0:00:00.000 offset +600.001",
  "ub820-sync 1\nat 0:00:04.000 offset +3.000\nat 0:00:06.000 offset -0.500","ub820-sync 1\naudio-fps 24 "};
 for (int i=0;i<5;i++) CHECK(audio_map(&(struct ub_ai_edit){0},(const uint8_t *)bad[i],strlen(bad[i])));
 CHECK(audio_map(&(struct ub_ai_edit){0},(const uint8_t *)map,sizeof map)==4);
 char full[4096]="ub820-sync 1\n";
 for (int i=0;i<65;i++) {
  snprintf(full+strlen(full),48,"at 0:%02d:%02d.000 offset -0.001\n",i/60,i%60);
  if (i>=63) CHECK(audio_map(&(struct ub_ai_edit){0},(const uint8_t *)full,strlen(full))==(i==64?66:0));
 }
 struct audio_owner *a=&endpoint.audio;
 *a=(struct audio_owner){0}; ub_am_init(&a->mem);
 a->topic.h=(struct ub_ai_scope){.boot=1,.media=2,.pid=3,.birth=4,.load=5};
 peer=(struct ub_bus_peer){UB_BUS_ROLE_CTL,3,4}; serving=store_state=1;
 struct ub_ai_topic t={.h=a->topic.h,.action=UB_AI_PICK,.size=3,.path=(uint8_t *)"one.wav",.length=7};
 struct ub_store_event ev={.verified=1,.kind=UB_STORE_EV_JOB_DONE};
 ev.u.job.res.media_gen=2; ev.u.job.job_id=9; ev.u.job.bytes=(const uint8_t *)"abc"; ev.u.job.n=3;
 for (int i=0;i<3;i++) {
  t.h=a->topic.h; CHECK(request(UB_AUD_SET,&t) && audio_pass(a));
  audio_head(&a->head,&ev);
  CHECK(a->sync && !a->topic.action);
  if (i==2) {
   CHECK(audio_pass(a)); ev.verified=0; ev.u.job.job_id=10; ev.u.job.res.op_class[0][0]=UB_UFS_ABSENT;
   audio_head(&a->head,&ev);
   CHECK(!a->topic.action && a->topic.state.reason==UB_AI_LOST);
  } else {
   companion(i?bad[3]:map);
   if (i) CHECK(!a->topic.action && a->topic.error_line==3 && a->topic.state.reason==UB_AI_SETTING);
   else CHECK(a->topic.action==UB_AI_PICK && !memcmp(a->topic.edit.map,x.map,sizeof x.map));
  }
 }
}
static void setting_disposition(void) {
 struct audio_owner *a=&endpoint.audio;
 *a=(struct audio_owner){0}; ub_am_init(&a->mem);
 store_state=serving=1;
 a->topic.h=(struct ub_ai_scope){.boot=1,.media=2,.pid=3,.birth=4,.load=5};
 peer=(struct ub_bus_peer){UB_BUS_ROLE_CTL,3,4};
 struct ub_ai_topic t={.h=a->topic.h,.action=UB_AI_PICK,.size=3,.path=(uint8_t *)"one.ac3",.length=7};
 CHECK(request(UB_AUD_SET,&t));
 ub_bus_put32(a->topic.edit.v,23); a->topic.edit.v[4]=12;   /* settings the pick restored from memory */
 struct ub_store_event ev={.verified=1,.kind=UB_STORE_EV_JOB_DONE};
 ev.u.job.res.media_gen=2; ev.u.job.job_id=9; ev.u.job.bytes=(const uint8_t *)"abc"; ev.u.job.n=3;
 a->ticket=9; a->submit=0; audio_head(&a->head,&ev); companion(NULL);
 CHECK(a->topic.action==UB_AI_PICK && a->topic.edit.v[4]==12);
 peer.role=UB_BUS_ROLE_BDV;
 struct ub_ai_topic report={.h=a->topic.h,.state={.active=1,.actual=UB_AI_EXTERNAL},.route=2};
 CHECK(request(UB_AUD_REPORT,&report));
 CHECK(a->topic.state.reason==UB_AI_SETTING && !a->topic.edit.v[4] && a->topic.state.active==1);
 uint8_t body[4096];
 int n=ub_ai_body(&a->topic,UB_AUD_TOPIC,body,NULL,sizeof body);
 CHECK(n>0 && ub_ai_body(&t,UB_AUD_TOPIC,NULL,body,n) && t.pick==1 && t.route==2);
 peer.role=UB_BUS_ROLE_CTL;
 t.action=UB_AI_EDIT; t.edit.v[4]=1; ub_bus_put32(t.edit.v,42);
 a->topic.state.reason=0;
 CHECK(request(UB_AUD_SET,&t) && a->topic.state.reason==UB_AI_SETTING);
 CHECK(!a->topic.action && !a->submit && !a->topic.state.pending && a->topic.h.rev==1 &&
       !a->topic.edit.v[4] && ub_bus_get32(a->topic.edit.v)==23 && a->topic.state.active==1);
 t.edit.v[4]=0; ub_bus_put32(t.edit.v,23);
 CHECK(request(UB_AUD_SET,&t) && a->topic.h.rev==1 && !a->topic.action && !a->topic.state.reason);
 ub_bus_put32(t.edit.v,42);
 CHECK(request(UB_AUD_SET,&t) && a->topic.h.rev==2 && a->topic.action==UB_AI_EDIT &&
       !a->topic.state.reason && ub_bus_get32(a->topic.edit.v)==42 && a->topic.pick==1);
 t.h=a->topic.h; t.action=UB_AI_PICK; t.pick=0; t.edit=(struct ub_ai_edit){0};
 CHECK(request(UB_AUD_SET,&t) && !ub_bus_get32(a->topic.edit.v) && !a->topic.pick);
 /* A new load starts without the last load's route. */
 a->topic.route=2; peer.role=UB_BUS_ROLE_BDV;
 report=(struct ub_ai_topic){.h=a->topic.h}; report.h.load++; report.h.rev=0;
 CHECK(request(UB_AUD_REPORT,&report) && a->topic.h.load==6 && !a->topic.route);
}
/* A choice taken back. how: 0 the disc plays; 1 ours plays; 2 ours plays while its EDIT is Applying; 3 ours plays while a pick that
 * replaced it is pending; 4 ours plays with an Off pending. */
static void cancel_choice(int how) {
 struct audio_owner *a=&endpoint.audio;
 *a=(struct audio_owner){0}; ub_am_init(&a->mem);
 struct ub_ai_topic *t=&a->topic;
 int playing=how && how!=4, rev=how==2?9:8;
 t->h=(struct ub_ai_scope){.boot=1,.media=2,.pid=3,.birth=4,.load=5,.rev=8,.disc={7},.edition={1}};
 t->state.actual=UB_AI_DISC;
 if (how) {
  t->state=(struct ub_ai_status){.actual=UB_AI_EXTERNAL,.active=8};
  t->route=1; t->pick=6; t->size=3; t->token=13; t->pcm=1;
  t->path=(const uint8_t *)"one.wav"; t->length=7;
  ub_bus_put32(t->edit.v,349); t->edit.v[4]=5;
  CHECK(!digest((const uint8_t *)"abc",3,t->digest));
 }
 if (how==2) { audio_copy(a); t->h.rev=9; t->keep=1; t->state.pending=UB_AI_PICK; t->route=0; a->kind=UB_AI_EDIT; ub_bus_put32(t->edit.v,350); }   /* as an EDIT leaves them */
 if (how==4) a->previous=1;   /* kept from the admission of the pick that Off now ends */
 peer=(struct ub_bus_peer){UB_BUS_ROLE_DISPSRV,3,4}; serving=store_state=1;
 if (how>=3) {   /* the pick or Off the next pick interrupts, still pending */
  struct ub_ai_topic first={.h=t->h,.action=how==3?UB_AI_PICK:UB_AI_OFF,.pcm=1,.size=3,.path=(const uint8_t *)"thr.mka",.length=7};
  CHECK(request(UB_AUD_SET,&first) && t->state.pending);
  rev=t->h.rev;
 }
 struct ub_ai_topic pick={.h=t->h,.action=UB_AI_PICK,.pcm=1,.size=3,.path=(const uint8_t *)"two.mka",.length=7};
 uint8_t now[UB_AM_MAX];
 unsigned row=how==2 ? active_row(a,now) : 0;
 CHECK(request(UB_AUD_SET,&pick) && !memcmp(a->row,now,row));   /* a change taken back too late starts the newest settings */
 struct ub_store_event ev={.verified=1,.kind=UB_STORE_EV_JOB_DONE};
 ev.u.job.res.media_gen=2; ev.u.job.job_id=9; ev.u.job.bytes=(const uint8_t *)"xyz"; ev.u.job.n=3;
 a->submit=0; a->ticket=9; audio_head(&a->head,&ev); companion(NULL);
 struct ub_ai_topic cancel={.h=t->h,.action=UB_AI_CANCEL};
 if (!playing) CHECK(!request(UB_AUD_SET,&cancel));   /* over the disc only a choice can be taken back */
 struct ub_bus_server_event hand={.kind=UB_BUS_SEV_LANE,.peer={UB_BUS_ROLE_BDV,3,4},
     .lane={.boot=1,.load=5,.media=2,.pick=t->h.rev,.fd=open("/dev/null",O_RDONLY)}};
 bus_event(&hand);
 int mine=decoder(a,t->h.rev);
 if (mine<0) { CHECK(0); return; }
 uint32_t chosen=t->h.rev;
 struct ub_ai_topic r={.h=t->h,.state=t->state};
 r.tracks.n=2;
 for (int j=0;j<2;j++) {
  r.tracks.row[j][0]=j+4; r.tracks.row[j][8]=1; memcpy(r.tracks.row[j]+11,"eng",3);
 }
 peer.role=UB_BUS_ROLE_BDV; CHECK(request(UB_AUD_REPORT,&r));
 peer.role=UB_BUS_ROLE_DISPSRV;
 if (!playing) CHECK(!request(UB_AUD_SET,&cancel));  /* a list without a worker awaiting the viewer */
 r.choosing=1;
 peer.role=UB_BUS_ROLE_BDV; CHECK(request(UB_AUD_REPORT,&r));
 peer.role=UB_BUS_ROLE_DISPSRV;
 if (!playing) { cancel.h.media++; CHECK(!request(UB_AUD_SET,&cancel)); cancel.h.media--; }
 cancel.h.rev--; CHECK(!request(UB_AUD_SET,&cancel)); cancel.h.rev++;
 CHECK(request(UB_AUD_SET,&cancel));
 audio_pass(a);
 CHECK(t->h.rev==(uint32_t)rev+2 && t->action==UB_AI_CANCEL && !t->state.pending && !t->state.reason && !request(UB_AUD_SET,&cancel));
 CHECK(lives(a,chosen) && a->mem.count==(how==4));               /* until BDV says that nothing of it plays */
 r=(struct ub_ai_topic){.h=t->h,.state={.actual=playing?UB_AI_EXTERNAL:UB_AI_DISC,.active=playing?t->h.rev:0},.keep=playing};
 peer.role=UB_BUS_ROLE_BDV; CHECK(request(UB_AUD_REPORT,&r));
 peer.role=UB_BUS_ROLE_DISPSRV;
 CHECK(ended(a,chosen) && !t->action);
 if (playing) CHECK(t->token==13 && t->pcm && t->size==3 && ub_bus_get32(t->edit.v)==349 && t->edit.v[4]==5 &&   /* ours never stopped, and is named again */
                    t->length==7 && !memcmp(t->path,"one.wav",7) && !t->state.pending && t->state.actual==UB_AI_EXTERNAL);
 none_left(a);
}
/* engage's side of the files apl_bdv still reads raw: a PROTECTED record is admitted only with engage's boot,
 * from role BDV, naming the peer's own incarnation; the topic names the held file of the current attachment; GONE of
 * the bdv the mirror is bound to clears it although that bdv never sent a REPORT; DETACHED and another bdv's GONE
 * keep it; a new attachment republishes and leaves the old entries out. */
/* the other topics' renderers: render() reaches them only for their topics, never in these cases */
uint16_t ub_sys_render(uint8_t *body, uint16_t cap) { (void)body; (void)cap; abort(); }
uint16_t ub_store_render_state(void *s, uint16_t topic, uint32_t *rev, uint8_t *body, uint16_t cap) { (void)s; (void)topic; (void)rev; (void)body; (void)cap; abort(); }
static int prot_req(uint32_t role, uint32_t pid, uint64_t birth, uint32_t rpid, uint64_t boot, uint8_t held, const char *path, uint32_t gen) {
 struct ub_aud_prot r;
 memset(&r,0,sizeof r);
 r.boot=boot; r.pid=rpid; r.birth=birth; r.slot=3; r.held=held; r.media_gen=gen;
 if (held) { r.path_len=(uint16_t)strlen(path); memcpy(r.path,path,r.path_len); }
 length=ub_aud_prot_put(bytes,&r);
 op.op=UB_AUD_PROTECTED;
 peer=(struct ub_bus_peer){role,pid,birth};
 const struct ub_bus_op *audio = ub_bus_audio_ops(&op_count);
 memcpy(ops,audio,op_count*sizeof *ops);
 admitted = -1;
 bus_event(&(struct ub_bus_server_event){.kind=UB_BUS_SEV_REQUEST});
 CHECK(admitted>=0);
 return admitted==1;
}
static int prot_topic(uint32_t want_gen, const char *want) {   /* the rendered topic: its entry count; want: its one path */
 uint8_t body[UB_BUS_BODY_MAX]; uint32_t rev=0, gen=0; uint8_t count=0, flags=0;
 uint16_t n=render(0,UB_SFTP_PROTECTED_TOPIC,&rev,body,sizeof body);
 CHECK(!ub_prot_topic_get(body,n,&gen,&count,&flags) && gen==want_gen && !flags && rev==endpoint.prot.serial);
 if (want) CHECK(count==1 && ub_bus_get16(body+8)==strlen(want) && !memcmp(body+10,want,strlen(want)));
 return count;
}
static void protected_records(void) {
 struct audio_owner *a=&endpoint.audio;
 memset(&endpoint.prot,0,sizeof endpoint.prot);
 serving=store_state=1; status_gen=2;
 audio_pass(a);                                           /* engage's boot 1, attachment 2 */
 prot_published=0;
 CHECK(prot_pass() && prot_published==1 && !prot_pass() && prot_topic(2,NULL)==0);
 CHECK(!prot_req(UB_BUS_ROLE_DISPSRV,7,70,7,1,1,"Music/a.flac",2));   /* not BDV */
 CHECK(!prot_req(UB_BUS_ROLE_BDV,7,70,7,5,1,"Music/a.flac",2));       /* another boot */
 CHECK(!prot_req(UB_BUS_ROLE_BDV,7,70,8,1,1,"Music/a.flac",2));       /* not its own pid */
 CHECK(prot_published==1 && prot_topic(2,NULL)==0);
 CHECK(prot_req(UB_BUS_ROLE_BDV,7,70,7,1,1,"Music/a.flac",2) && prot_published==2 && prot_topic(2,"Music/a.flac")==1);
 struct ub_bus_server_event link = {.kind=UB_BUS_SEV_SESSION,.end=UB_BUS_END_DETACHED,.peer={UB_BUS_ROLE_BDV,7,70}};
 bus_event(&link);
 CHECK(prot_topic(2,"Music/a.flac")==1);
 link.end=UB_BUS_END_GONE; link.peer.pid=8; bus_event(&link);
 CHECK(prot_published==2 && prot_topic(2,"Music/a.flac")==1);
 link.peer.pid=7; bus_event(&link);
 CHECK(prot_published==3 && prot_topic(2,NULL)==0);
 CHECK(prot_req(UB_BUS_ROLE_BDV,7,71,7,1,1,"Music/b.flac",2) && prot_topic(2,"Music/b.flac")==1);
 status_gen=3;                                            /* another stick */
 CHECK(prot_pass() && prot_published==5 && prot_topic(3,NULL)==0);
 status_gen=2;
 CHECK(prot_pass() && prot_topic(2,"Music/b.flac")==1);
 memset(&endpoint.prot,0,sizeof endpoint.prot);
}
static void cancel_external(void) { cancel_choice(1); }
static void cancel_disc(void) { cancel_choice(0); }
static void cancel_after_edit(void) { cancel_choice(2); }
static void cancel_after_pick(void) { cancel_choice(3); }
static void cancel_after_off(void) { cancel_choice(4); }
int main(void) {
 UB_CASE(0,cancel_external);
 UB_CASE(0,cancel_disc);
 UB_CASE(0,cancel_after_edit);
 UB_CASE(0,cancel_after_pick);
 UB_CASE(0,cancel_after_off);
 UB_CASE(0,sync_map);
 UB_CASE(0,setting_disposition);
 UB_CASE(0,dts_plan);
 UB_CASE(0,head_completion);
 UB_CASE(0,dts_receipts);
 UB_CASE(0,ec3_receipts);
 UB_CASE(0,thd_receipts);
 UB_CASE(0,flac_owner);
 UB_CASE(0,ui_role_sets);
 UB_CASE(0,two_decoders);
 UB_CASE(0,pcm_toggle_keeps_track);
 UB_CASE(0,no_third_decoder);
 UB_CASE(0,previous_track);
 UB_CASE(0,off_in_flight_keeps_pick);
 UB_CASE(0,mka_receipts);
 UB_CASE(0,wav_decoded_route);
 UB_CASE(0,protected_records);
 if (ub_case_finish() || failures) return 1;
 puts("audio_owner_test passed");
 return 0;
}
