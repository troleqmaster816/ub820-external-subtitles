/* Exercise the bus registry, role gates and exact bounds with both real peers. */
#include "tests/platform/bus/bus_fixture.h"
#include "platform/bus/audio.h"
#ifndef UB_CASE_TEST   /* allow a diagnostic test to supply its own name */
#define UB_CASE_TEST "bus_audio_test"
#endif
#define failures bus_test_failures
#include "tests/ub_test_case.h"
#undef CHECK
#define CHECK(expr) do { if (!(expr)) { \
 printf("FAIL " UB_CASE_TEST ": case %s: line %d: %s\n",ub_case_now,__LINE__,#expr); \
 failures++; if (getenv("UB820_TEST_FAILFAST")) exit(1); } } while (0)

enum { OPT_BYTES=26, REPORT_EXTRA=912, RESULT_MIN=16 };
enum { SET, REPORT, TOPIC, MAP_HEADER=OPT_BYTES?2:0 };
static uint8_t bytes[3][4096];
static unsigned size[3];

static void vectors_init(void) {
 uint8_t path[UB_AI_PATH_MAX];
 memset(path,'x',sizeof path);
 struct ub_ai_topic t = {.h={.boot=1,.media=1,.rev=3,.load=7,.pid=8,.birth=9},.action=UB_AI_PICK,
                         .path=path,.length=sizeof path,.size=UINT64_C(0x100000123)};
 t.tracks.n=16;
 for (unsigned j=0;j<16;j++) { t.tracks.row[j][0]=j+1; memcpy(t.tracks.row[j]+11,"pol",3); }
 unsigned ops[] = {UB_AUD_SET,UB_AUD_REPORT,UB_AUD_TOPIC};
 for (int i=0; i<3; i++) {
  uint8_t body[4096];
  int n = ub_ai_body(&t,ops[i],body,NULL,sizeof body);
  size[i] = ub_bus_frame_put(bytes[i],i==TOPIC ? UB_BUS_K_EVENT : UB_BUS_K_MUTATE,0,
                             ops[i],i==TOPIC ? 0 : 1,0,i==TOPIC ? 19 : 0,body,n);
 }
}

static void audio_body(void) {
 struct ub_ai_topic t;
 uint8_t *b = bytes[SET]+24;
 CHECK(size[SET]==(993+OPT_BYTES) && size[REPORT]==96+REPORT_EXTRA && size[TOPIC]==(1065+OPT_BYTES+REPORT_EXTRA+MAP_HEADER));
 CHECK(ub_ai_body(&t,UB_AUD_SET,NULL,b,(969+OPT_BYTES)) && t.size==UINT64_C(0x100000123) && t.length==896);
 CHECK(!ub_ai_body(&t,UB_AUD_SET,NULL,b,(970+OPT_BYTES)));
 CHECK(!ub_ai_body(&t,UB_AUD_SET,NULL,b,73));
 CHECK(!ub_ai_body(&t,UB_AUD_REPORT,NULL,bytes[REPORT]+24,71));
 CHECK(!ub_ai_body(&t,UB_AUD_REPORT,NULL,bytes[REPORT]+24,73));
 CHECK(ub_ai_body(&t,UB_AUD_TOPIC,NULL,bytes[TOPIC]+24,(1041+OPT_BYTES+REPORT_EXTRA+MAP_HEADER)) && t.h.rev==3 && t.h.birth==9);
}
static uint16_t render_audio(void *u, uint16_t topic, uint32_t *rev, uint8_t *b, uint16_t cap) {
 (void)u;
 CHECK(topic == 0x503 && cap >= (1041+OPT_BYTES+REPORT_EXTRA+MAP_HEADER));
 *rev = 19;
 memcpy(b,bytes[TOPIC]+24,(1041+OPT_BYTES+REPORT_EXTRA+MAP_HEADER));
 return (1041+OPT_BYTES+REPORT_EXTRA+MAP_HEADER);
}

static struct ub_bus_op ops[6];
static struct ub_bus_topic topics[UB_ENGAGE_TOPIC_COUNT];
static void serve(int active) {
 CASE(ub_case_now);
 unsigned count;
 const struct ub_bus_op *audio = ub_bus_audio_ops(&count);
 CHECK(count == 3);   /* SET and REPORT served here; PROTECTED in engage_bus_test */
 memcpy(ops,audio,2*sizeof *ops);
 /* Neither a stray config row nor an op in the wrong space extends the registry. */
 ops[2] = (struct ub_bus_op){0x508,3,0,0,4,~0u,0};
 ops[3] = (struct ub_bus_op){0x601,3,0,0,4,~0u,0};
 ops[4] = (struct ub_bus_op){0x503,3,0,0,4,~0u,0};
 ops[5] = (struct ub_bus_op){0x502,8,0,0,4,~0u,0};
 topics[0].topic = UB_BUS_TOPIC_RECEIPT;
 topics[UB_ENGAGE_TOPIC_AUDIO] = (struct ub_bus_topic){UB_AUD_TOPIC,0,UB_AUD_TOPIC_ROLES,active ? render_audio : NULL};
 struct ub_bus_server_cfg cfg = {.service=UB_BUS_SVC_ENGAGE,.role=UB_BUS_ROLE_ENGAGE,.sessions_max=16,
        .ops=ops,.op_count=6,.topics=topics,.topic_count=UB_ENGAGE_TOPIC_COUNT,.now=bus_now};
 fx_reset();
 CHECK(ub_bus_server_open(&fx_srv,&cfg) == 0);
}

static const unsigned vectors[] = {SET,REPORT};
extern int ub_bus_ctl_mutations;   /* platform/bus/server.c: CTL read-only at 0 (public), a diag module sets it */
static void reply(struct ub_bus_call *call) {
 uint16_t n;
 const uint8_t *b = ub_bus_call_body(call,&n);
 const struct ub_bus_op *op = ub_bus_call_op(call);
 for (unsigned i = 0; i < 2; i++) {
  unsigned v = vectors[i];
  if (op->op != ub_bus_get16(bytes[v]+8)) continue;
  CHECK(!op->family && op->kind == bytes[v][6] && n+24u == size[v] && !memcmp(b,bytes[v]+24,n));
  CHECK(ub_bus_call_peer(call)->birth && ub_bus_call_peer(call)->pid);
  CHECK(!ub_bus_done(call,0,NULL,0));
  return;
 }
 CHECK(0);
}

static void registry(void) {
 CHECK(UB_BUS_ROLE_BDV == 7 && UB_ENGAGE_TOPIC_AUDIO == 4 && UB_ENGAGE_SUB_AUDIO == 16);
 CHECK(UB_BUS_MINOR == 1 && UB_AUD_TOPIC == 0x503 && UB_AUD_TOPIC_ROLES == 0xccu);
 CHECK(ub_bus_role_first(1u<<7) == 7 && !strcmp(ub_bus_role_name(7),"bdv"));
 for (uint32_t r = 0; r <= UB_BUS_ROLE_LAST + 1; r++) CHECK(ub_bus_role_name(r) != 0);   /* a gap in the numbers names none */
 CHECK(!strcmp(ub_bus_role_name(UB_BUS_ROLE_SFTP),"sftp"));
 uint64_t birth;
 CHECK(!(ub_bus_pid_roles(getpid(),geteuid(),&birth) & (1u<<7)));
 bus_stock_link("apl_bdv",0);
 CHECK(ub_bus_pid_roles(getpid(),geteuid(),&birth) & (1u<<7));
 bus_stock_link("apl_bdv","/dev/null");
 unsigned count;
 const struct ub_bus_op *rows = ub_bus_audio_ops(&count);
 static const uint16_t minimum[] = {65,72+RESULT_MIN};
 CHECK(count == 3);
 /* the third row: apl_bdv's PROTECTED records (aud_protect.h), one plan slot each */
 CHECK(rows[2].op == 0x504 && rows[2].kind == UB_BUS_K_MUTATE && !rows[2].family && !rows[2].defer_max_ms &&
       rows[2].body_min == 32 && rows[2].body_max == 992 && rows[2].roles == 0x80u);
 for (unsigned i = 0; i < 2; i++) {
  unsigned v = vectors[i];
  const struct ub_bus_op *o = rows+i;
  CHECK(o->op == ub_bus_get16(bytes[v]+8) && o->kind == bytes[v][6] && !o->family && !o->defer_max_ms);
  CHECK(o->body_min == minimum[i] && o->body_max == size[v]-24 && o->roles == (i ? 0x80u : 0x4cu));
  uint8_t frame[4096];
  CHECK(ub_bus_frame_put(frame,o->kind,0,o->op,1,0,0,bytes[v]+24,size[v]-24) == size[v]);
  CHECK(!memcmp(frame,bytes[v],size[v]));
 }
#define UB_BUS_BODY_HEADER(file) file,
 static const char *const paths[] = {UB_BUS_BODY_HEADERS};
#undef UB_BUS_BODY_HEADER
 int a = 0, b = 0, media = 0, prot = 0;
 for (unsigned i = 0; i < sizeof paths/sizeof *paths; i++) {
  prot += !strcmp(paths[i],"platform/bus/aud_protect.h");
  a += !strcmp(paths[i],"features/audio/model/iface.h");
  b += !strcmp(paths[i],"platform/bus/audio.h");
  media += !strcmp(paths[i],"platform/store/ufs_abi.h");
 }
 CHECK(a == 1 && b == 1 && media == 1 && prot == 1);
}

/* The PROTECTED topic (0x0505) is the audio family's second topic: granted only at its own index of engage.sock's
 * table, to roles SFTP and CTL, on a minor-1 session; any other placement or role gets nothing. */
static uint16_t render_prot(void *u, uint16_t topic, uint32_t *rev, uint8_t *b, uint16_t cap) {
 (void)u; (void)cap; *rev = 5;
 if (topic != UB_SFTP_PROTECTED_TOPIC) return 0;
 ub_prot_topic_hdr(b, 9, 0, 0);
 return UB_PROT_TOPIC_HDR;
}
static void protected_topic(void) {
 struct ub_bus_hello_ack ack; struct ub_bus_hdr h; uint8_t b[4096];
 CHECK(ub_bus_audio_topic_roles(UB_SFTP_PROTECTED_TOPIC, UB_ENGAGE_TOPIC_PROTECTED) == 0x240u && UB_ENGAGE_TOPIC_PROTECTED == 5 &&
       UB_ENGAGE_SUB_PROTECTED == 32u && !ub_bus_audio_topic_roles(UB_SFTP_PROTECTED_TOPIC, UB_ENGAGE_TOPIC_AUDIO) &&
       !ub_bus_audio_topic_roles(UB_AUD_TOPIC, UB_ENGAGE_TOPIC_PROTECTED) && !ub_bus_audio_topic_roles(0x506, UB_ENGAGE_TOPIC_PROTECTED));
 mkdir("/tmp/.ub820_sftp", 0700); unlink(UB_BUS_SFTP_TOOL);
 CHECK(!symlink(bus_self_exe, UB_BUS_SFTP_TOOL));   /* this process is also the SFTP tool */
 bus_stock_link("apl_bdv",0);
 topics[UB_ENGAGE_TOPIC_PROTECTED] = (struct ub_bus_topic){UB_SFTP_PROTECTED_TOPIC,0,UB_AUD_PROT_TOPIC_ROLES,render_prot};
 serve(1); handler = reply;
 int fd = raw_connect("engage");
 CHECK(!raw_hello(fd,UB_BUS_ROLE_SFTP,UB_ENGAGE_SUB_PROTECTED,&ack) && ack.session_minor == 1 && ack.topics == 33u);
 CHECK(raw_recv(fd,&h,b) == 32 && h.kind == UB_BUS_K_EVENT && h.op == 0x505 && h.minor == 1 && h.aux == 5 && ub_bus_get32(b) == 9);
 close(fd); pump();
 /* Even with the SFTP executable alias in this fixture, a DVDV session gets neither audio topic. */
 bus_stock_link("apl_meda_dvdv",0);
 fd = raw_connect("engage");
 CHECK(!raw_hello(fd,UB_BUS_ROLE_DVDV,UB_ENGAGE_SUB_PROTECTED | UB_ENGAGE_SUB_AUDIO,&ack) && ack.topics == 1u);
 close(fd); pump();
 bus_stock_link("apl_meda_dvdv","/dev/null");
 fd = raw_connect("engage");
 CHECK(!raw_hello(fd,UB_BUS_ROLE_BDV,UB_ENGAGE_SUB_PROTECTED | UB_ENGAGE_SUB_AUDIO,&ack) && ack.topics == 17u);
 close(fd); pump();
 fd = raw_connect("engage");
 CHECK(!raw_hello(fd,UB_BUS_ROLE_DISPSRV,UB_ENGAGE_SUB_PROTECTED,&ack) && ack.topics == 1u);
 close(fd); pump();
 fd = raw_connect("engage");   /* a minor-0 session: no audio-family topic */
 struct ub_bus_hello hello = {UB_BUS_ROLE_SFTP,ub_bus_build_id(),0,0,UB_ENGAGE_SUB_PROTECTED};
 ub_bus_hello_put(b,&hello); raw_send(fd,1,0,0,0,0,0,b,16);
 CHECK(raw_recv(fd,&h,b) == 40 && h.kind == UB_BUS_K_HELLO_ACK && ub_bus_get16(b+4) == 0 && ub_bus_get32(b+12) == 1u);
 close(fd); pump(); ub_bus_server_close(&fx_srv);
 topics[UB_ENGAGE_TOPIC_PROTECTED] = (struct ub_bus_topic){0,0,0,0};   /* at another index: never granted */
 topics[UB_ENGAGE_TOPIC_STYLE] = (struct ub_bus_topic){UB_SFTP_PROTECTED_TOPIC,0,UB_AUD_PROT_TOPIC_ROLES,render_prot};
 serve(1);
 fd = raw_connect("engage");
 CHECK(!raw_hello(fd,UB_BUS_ROLE_SFTP,1u << UB_ENGAGE_TOPIC_STYLE,&ack) && ack.topics == 1u);
 close(fd); pump(); ub_bus_server_close(&fx_srv);
 topics[UB_ENGAGE_TOPIC_STYLE] = (struct ub_bus_topic){0,0,0,0};
 unlink(UB_BUS_SFTP_TOOL);
}

static void permissions(void) {
 bus_stock_link("apl_bdv",0);
 for (unsigned role = 1; role <= 7; role++) {
  if (role == 6) continue; /* only the other process may be CTL */
  serve(1); handler = reply;
  int fd = raw_connect("engage");
  struct ub_bus_hello_ack ack;
  CHECK(!raw_hello(fd,role,16,&ack) && ack.session_minor == 1);
  int subscribed = role == 2 || role == 3 || role == 7;
  CHECK(ack.topics == (subscribed ? 17u : 1u));
  struct ub_bus_hdr h;
  uint8_t body[4072];
  if (subscribed) {
   CHECK(raw_recv(fd,&h,body) == (1065+OPT_BYTES+REPORT_EXTRA+MAP_HEADER) && h.kind == 7 && h.op == 0x503 && h.aux == 19 && h.minor == 1);
   CHECK(!memcmp(body,bytes[TOPIC]+24,(1041+OPT_BYTES+REPORT_EXTRA+MAP_HEADER)));
  }
  unsigned seq = 0;
  for (unsigned i = 0; i < 2; i++) {
   unsigned v = vectors[i], calls = fx_calls;
   uint8_t kind = bytes[v][6];
   uint16_t op = ub_bus_get16(bytes[v]+8);
   int allowed = i ? role == 7 : role == 2 || role == 3;
   raw_send(fd,kind,0,op,kind == 3 ? ++seq : 1,0,0,bytes[v]+24,size[v]-24);
   CHECK(raw_answer(fd,&h,body) > 0 && h.minor == 1 && h.op == op && h.kind == kind+1);
   CHECK(fx_calls == calls+allowed);
   if (allowed) CHECK(h.disp == UB_BUS_D_DONE && !h.body_len);
   else CHECK(h.disp == UB_BUS_D_REFUSED && h.result == UB_BUS_E_ROLE && !h.body_len);
  }
  CHECK(raw_mutate(fd,0x508,++seq,NULL,0,&h) > 0 && h.result == UB_BUS_E_OP);
  CHECK(raw_mutate(fd,0x601,++seq,NULL,0,&h) > 0 && h.result == UB_BUS_E_OP);
  CHECK(raw_mutate(fd,0x503,++seq,NULL,0,&h) > 0 && h.result == UB_BUS_E_OP);
  CHECK(raw_mutate(fd,0x506,++seq,NULL,0,&h) > 0 && h.result == UB_BUS_E_OP);
  CHECK(raw_mutate(fd,0x501,++seq,NULL,0,&h) > 0 && h.result == (role == 2 || role == 3 ? UB_BUS_E_LENGTH : UB_BUS_E_ROLE));
  close(fd); pump(); ub_bus_server_close(&fx_srv);
 }
}

static void negotiation(void) {
 bus_stock_link("apl_bdv",0);
 serve(0); handler = reply;
 struct ub_bus_hdr h; uint8_t b[4096];
 struct ub_bus_hello hello = {7,ub_bus_build_id(),0,0,16};
 int fd = raw_connect("engage");
 ub_bus_hello_put(b,&hello); raw_send(fd,1,0,0,0,0,0,b,16);
 CHECK(raw_recv(fd,&h,b) == 24 && h.result == UB_BUS_E_VERSION);
 close(fd); pump();
 fd = raw_connect("engage"); hello.role = 3;
 ub_bus_hello_put(b,&hello); raw_send(fd,1,0,0,0,0,0,b,16);
 CHECK(raw_recv(fd,&h,b) == 40 && ub_bus_get16(b+4) == 0 && ub_bus_get32(b+12) == 1);
 memcpy(b,bytes[SET],(993+OPT_BYTES)); b[5] = 0;
 CHECK(send(fd,b,(993+OPT_BYTES),MSG_NOSIGNAL) == (993+OPT_BYTES) && raw_recv(fd,&h,b) == 0 && !fx_calls);
 close(fd); pump(); ub_bus_server_close(&fx_srv);
 serve(0);
 fd = raw_connect("engage"); hello.role = 7; hello.minor_max = 1; hello.build_id++;
 ub_bus_hello_put(b,&hello); raw_send(fd,1,0,0,0,0,0,b,16);
 CHECK(raw_recv(fd,&h,b) == 24 && h.result == UB_BUS_E_BUILD);
 close(fd); pump();
 fd = raw_connect("engage");
 CHECK(!raw_hello(fd,7,16,NULL) && raw_recv(fd,&h,b) < 0); /* no empty event */
 handler = reply;
 CHECK(raw_mutate(fd,UB_AUD_REPORT,1,bytes[REPORT]+24,72+REPORT_EXTRA,&h) > 0 && h.disp == UB_BUS_D_DONE);
 close(fd); pump();
 fd = raw_connect("engage"); CHECK(raw_hello(fd,3,0,NULL) == UB_BUS_E_ROLE);
 close(fd); pump(); ub_bus_server_close(&fx_srv);
}

/* Both peers reach quiescence before handing the turn to the other.
 * An EOF on either pipe is a failure, never an implicit acknowledgement. */
static int up[2], down[2];
static int turn(void) {
 pump(); bus_signal(up[1]);
 if (bus_await(down[0])) return 0;
 pump();
 return 1;
}
static int client(void *arg) {
 unsigned role = *(unsigned *)arg;
 failures = 0;
 bus_child_fds(up[1],down[0]); fx_servers[0] = NULL;
 struct fx_client f;
 CHECK(!fx_client_open(&f,"engage",role,1,16));
 CHECK(turn() && f.link == UB_BUS_LINK_READY && f.nevent == 1 && f.event[0].topic == UB_AUD_TOPIC);
 uint32_t ticket;
 if (role == 7) {
  CHECK(!ub_bus_mutate(&f.c,UB_AUD_REPORT,bytes[REPORT]+24,72+REPORT_EXTRA,0,0,&ticket) && turn());
  CHECK(fx_count(&f,ticket,UB_BUS_M_DONE) == 1);
 } else {
  CHECK(!ub_bus_mutate(&f.c,UB_AUD_SET,bytes[SET]+24,(969+OPT_BYTES),0,0,&ticket) && turn());
  if (ub_bus_ctl_mutations) CHECK(fx_count(&f,ticket,UB_BUS_M_DONE) == 1);   /* a diagnostic build's CTL */
  else CHECK(fx_count(&f,ticket,UB_BUS_M_REFUSED) == 1 && fx_last(&f,ticket)->result == UB_BUS_E_ROLE);
 }
 fx_client_close(&f);
 return failures != 0;
}
static void peers(void) {
 bus_stock_link("apl_bdv",0);
 for (unsigned role = 6; role <= 7; role++) {
  int before = bus_fd_count();
  serve(1); handler = reply;
  CHECK(!pipe(up) && !pipe(down));
  pid_t pid = bus_fork(client,&role);
  close(up[1]); close(down[0]);
  while (!bus_await(up[0])) { pump(); bus_signal(down[1]); }
  close(up[0]); close(down[1]);
  CHECK(!bus_wait(pid));
  ub_bus_server_close(&fx_srv);
  CHECK(bus_fd_count() == before);
 }
}
#include "platform/bus/audio_stream.h"
static void pcm_route(void) {
 struct ub_ai_topic t={.h={.boot=1,.media=1,.rev=3,.load=7,.pid=8,.birth=9},.action=UB_AI_PICK,
                      .path=(const uint8_t *)"one.ac3",.length=7,.size=50,.pcm=1},decoded;
 uint8_t body[1024];
 unsigned ops[]={UB_AUD_SET,UB_AUD_TOPIC};
 for (int i=0;i<2;i++) {
  int n=ub_ai_body(&t,ops[i],body,NULL,sizeof body);
  CHECK(n && ub_ai_body(&decoded,ops[i],NULL,body,n)==n && decoded.pcm && decoded.length==7);
  body[i?108:84]=2;
  CHECK(!ub_ai_body(&decoded,ops[i],NULL,body,n));
 }
 CHECK(ub_ai_decode("test.OPUS",9) && ub_ai_decode("test.mp2",8) && !ub_ai_decode("test.ac3",8));
}
/* The saved flag rides the topic only; Forget is a SET only; the departure reason is valid. */
/* The one suffix table: every reader gets the same answer; .w64 plays as plain PCM like .wav. Elementary: the Dolby and
 * DTS suffixes, .ac3 included. */
static void suffix_kinds(void) {
 static const struct { const char *p; int decode; unsigned coding; int plain, cinema, raw; } want[] = {
  {"a.wav",0,0,1,0,0}, {"a.W64",0,0,1,0,0}, {"a.ac3",0,0,2,0,0}, {"a.eac3",0,0x84,0,0,0}, {"a.ec3",0,0x84,0,0,0},
  {"a.thd",0,0x83,0,0,0}, {"a.dts",0,0x82,0,0,0}, {"a.txt",0,0,0,0,0}, {"eac3",0,0,0,0,0}, {"x.eac3.srt",0,0,0,0,0},
  {"a.flac",1,0,0,0,0}, {"a.MKV",1,0,0,1,0}, {"a.m4a",1,0,0,1,0}, {"a.aac",1,0,0,0,1}, {"a.latm",1,0,0,0,2},
  {"a.mp2",1,0,0,0,3}, {"a.mp3",1,0,0,0,3}, {"a.opus",1,0,0,0,0},
 };
 for (unsigned i = 0; i < sizeof want/sizeof *want; i++) {
  unsigned n = (unsigned)strlen(want[i].p);
  const struct ub_ai_kind *k = ub_ai_kind(want[i].p,n);
  CHECK(ub_ai_decode(want[i].p,n) == want[i].decode && ub_ai_filter_coding(want[i].p,n) == want[i].coding &&
        (k ? k->plain : 0) == want[i].plain && (k ? k->cinema : 0) == want[i].cinema && (k ? k->raw : 0) == want[i].raw);
  CHECK(ub_ai_elementary(want[i].p,n) == (want[i].coding || want[i].plain == 2));
  CHECK(ub_ai_scanned(want[i].p,n) == (ub_ai_elementary(want[i].p,n) || (want[i].raw && want[i].raw != 2)));
 }
}
static void memory_codec(void) {
 struct ub_ai_topic t={.h={.boot=1,.media=1,.rev=3,.load=7,.pid=8,.birth=9},
                      .state={.actual=UB_AI_DISC,.reason=UB_AI_DEPARTED},.saved=1},d;
 uint8_t body[1024];
 int n=ub_ai_body(&t,UB_AUD_TOPIC,body,NULL,sizeof body);
 CHECK(n && ub_ai_body(&d,UB_AUD_TOPIC,NULL,body,n)==n && d.saved==1 && d.state.reason==UB_AI_DEPARTED);
 CHECK(!ub_ai_body(&t,UB_AUD_REPORT,body,NULL,sizeof body));
 t.saved=0; t.action=UB_AI_FORGET;
 n=ub_ai_body(&t,UB_AUD_SET,body,NULL,sizeof body);
 CHECK(n && ub_ai_body(&d,UB_AUD_SET,NULL,body,n)==n && d.action==UB_AI_FORGET);
 CHECK(!ub_ai_body(&t,UB_AUD_TOPIC,body,NULL,sizeof body));
 /* Route bits travel in reports and topics. The remembered view carries the path and size while off */
 struct ub_ai_topic v={.h=t.h,.state={.actual=UB_AI_DISC,.reason=UB_AI_ENDED},.objects=UB_AI_OBJECTS|UB_AI_OBJECTS_KNOWN,
                      .remembered=1,.size=99,.path=(const uint8_t *)"a/b.flac",.length=8};
 ub_bus_put32(v.edit.v,250);
 n=ub_ai_body(&v,UB_AUD_TOPIC,body,NULL,sizeof body);
 CHECK(n && ub_ai_body(&d,UB_AUD_TOPIC,NULL,body,n)==n && d.remembered && d.view.size==99 && d.view.length==8 &&
       !memcmp(d.view.path,"a/b.flac",8) && ub_bus_get32(d.view.edit.v)==250 && d.objects==3 && d.state.reason==UB_AI_ENDED);
 CHECK(!d.path && !d.length && !d.size && !ub_bus_get32(d.edit.v));   /* a reader's live choice stays empty */
 v.remembered=0;
 n=ub_ai_body(&v,UB_AUD_TOPIC,body,NULL,sizeof body);
 CHECK(n && ub_ai_body(&d,UB_AUD_TOPIC,NULL,body,n)==n && !d.remembered && !d.length);
 v.objects=UB_AI_PCM|UB_AI_OBJECTS_KNOWN;   /* the PCM route bit travels too */
 n=ub_ai_body(&v,UB_AUD_TOPIC,body,NULL,sizeof body);
 CHECK(n && ub_ai_body(&d,UB_AUD_TOPIC,NULL,body,n)==n && d.objects==10);
 static const struct { uint8_t bits; int ok; } automatic[]={{UB_AI_PCM|UB_AI_AUTO_PCM,1},{UB_AI_PCM|UB_AI_AUTO_PCM|UB_AI_AUTO_FILE,1},
                                                          {UB_AI_AUTO_FILE,0},{UB_AI_PCM|UB_AI_FOLD,1},{128,0}};
 for (unsigned i=0;i<5;i++) {
  v.objects=automatic[i].bits;
  n=ub_ai_body(&v,UB_AUD_REPORT,body,NULL,sizeof body);
  CHECK(!!n==automatic[i].ok);
  if (n) CHECK(ub_ai_body(&d,UB_AUD_REPORT,NULL,body,n)==n && d.objects==automatic[i].bits);
 }
}
/* The outputs' call for the other form travels in a report only. */
static void again_codec(void) {
 uint8_t body[UB_BUS_MUTATE_BODY_MAX];
 struct ub_ai_topic v={.h={.boot=1,.media=1,.rev=3,.load=7,.pid=8,.birth=9},.state={.actual=UB_AI_EXTERNAL,.active=3},.route=1,.again=1},d;
 int n=ub_ai_body(&v,UB_AUD_REPORT,body,NULL,sizeof body);
 CHECK(n && ub_ai_body(&d,UB_AUD_REPORT,NULL,body,n)==n && d.again==1);
 v.again=2; CHECK(!ub_ai_body(&v,UB_AUD_REPORT,body,NULL,sizeof body));
 v.again=0; n=ub_ai_body(&v,UB_AUD_REPORT,body,NULL,sizeof body);
 CHECK(n && ub_ai_body(&d,UB_AUD_REPORT,NULL,body,n)==n && !d.again);
 v.state=(struct ub_ai_status){.actual=UB_AI_DISC}; v.route=0;
 CHECK(ub_ai_body(&v,UB_AUD_TOPIC,body,NULL,sizeof body)>0);
 v.again=1; CHECK(!ub_ai_body(&v,UB_AUD_TOPIC,body,NULL,sizeof body));
 for (unsigned op=UB_AUD_TOPIC,i=0;i<2;i++,op=UB_AUD_REPORT) {   /* film goes both ways, beside again */
  v.again=(uint8_t)i; v.film=2; n=ub_ai_body(&v,op,body,NULL,sizeof body);
  CHECK(n && ub_ai_body(&d,op,NULL,body,n)==n && d.film==2 && d.again==i);
  v.film=3; CHECK(!ub_ai_body(&v,op,body,NULL,sizeof body)); v.film=0;
 }
}
/* When a sync file needs PCM, and that no route takes its cuts away. */
static void sync_pcm_rule(void) {
 static const struct { uint8_t rows,first,fps,disc,speed,ignore; int pcm; } v[]={
  {0,0,0,1,0,0,0},{1,0,0,1,0,0,0},          /* no file; a fixed offset */
  {2,0,0,1,0,0,1},{1,9,0,1,0,0,1},          /* cuts; one line past the start */
  {0,0,3,1,0,0,1},{1,0,3,1,0,0,1},          /* made for 25 fps, the disc is 23.976 */
  {1,0,1,1,0,0,0},{1,0,3,0,0,0,0},          /* the disc's own rate; an unknown disc rate says nothing */
  {1,0,3,1,4,0,0},{2,0,3,1,4,0,1},          /* Film speed Same overrides the rate, never the cuts */
  {2,0,3,1,0,4,0}};                         /* ignored */
 for (unsigned i=0;i<sizeof v/sizeof *v;i++) {
  struct ub_ai_edit e={.v={[5]=v[i].speed,[8]=v[i].ignore,[9]=v[i].disc}}, was;
  e.map[0]=v[i].fps; e.map[1]=v[i].rows;
  for (int k=0;k<v[i].rows;k++) ub_bus_put32(e.map+2+8*k,(uint32_t)(v[i].first*1000+k*60000));
  CHECK(ub_ai_sync_pcm(&e)==v[i].pcm);
  was=e;
  int bad=ub_ai_adjust(&e,1);
  CHECK(!memcmp(e.map,was.map,sizeof e.map) && e.v[8]==was.v[8]);
  CHECK(bad==(v[i].fps && !v[i].disc && !v[i].ignore));
 }
}
/* One action on SET and TOPIC. A SET PICK carries the file and no settings; CHOOSE and EDIT carry options only (the
 * revision pins the file); RECALL nothing. A TOPIC never carries FORGET. */
static void action_codec(void) {
 static const uint8_t path[]="a/b.flac";
 struct ub_ai_topic s={.h={.boot=1,.media=1,.rev=3,.load=7,.pid=8,.birth=9},.size=99,.path=path,.length=8},d;
 uint8_t body[2048];
 static const unsigned acts[]={UB_AI_PICK,UB_AI_RECALL,UB_AI_CHOOSE,UB_AI_EDIT,UB_AI_OFF,UB_AI_FORGET};
 for (unsigned i=0;i<6;i++) {
  s.action=acts[i]; s.token=acts[i]==UB_AI_CHOOSE?5:0;
  if (acts[i]==UB_AI_EDIT) ub_bus_put32(s.edit.v,40); else memset(s.edit.v,0,sizeof s.edit.v);
  int n=ub_ai_body(&s,UB_AUD_SET,body,NULL,sizeof body);
  CHECK(n && ub_ai_body(&d,UB_AUD_SET,NULL,body,n)==n && d.action==acts[i]);
  CHECK((acts[i]==UB_AI_PICK) == (d.length==8));                       /* only a PICK names its file */
  if (acts[i]==UB_AI_CHOOSE) CHECK(d.token==5);
  if (acts[i]==UB_AI_EDIT) CHECK(ub_bus_get32(d.edit.v)==40 && !d.length);
 }
 s.action=UB_AI_PICK; s.edit.v[4]=2;
 CHECK(!ub_ai_body(&s,UB_AUD_SET,body,NULL,sizeof body));               /* settings travel only with an EDIT */
 s.edit.v[4]=0; s.edit.v[8]=4;
 CHECK(ub_ai_body(&s,UB_AUD_SET,body,NULL,sizeof body));
 s.edit.v[8]=0;
 struct ub_ai_topic t=s;
 t.state=(struct ub_ai_status){.pending=UB_AI_PICK};
 for (unsigned a=UB_AI_RECALL;a<=UB_AI_EDIT;a++) {                     /* the kinds of a pick travel in the topic */
  t.action=a;
  int n=ub_ai_body(&t,UB_AUD_TOPIC,body,NULL,sizeof body);
  CHECK(n && ub_ai_body(&d,UB_AUD_TOPIC,NULL,body,n)==n && d.action==a && d.length==8 && ub_ai_is_pick(d.action));
 }
 t.action=UB_AI_FORGET;
 CHECK(!ub_ai_body(&t,UB_AUD_TOPIC,body,NULL,sizeof body));
 struct ub_ai_topic r={.h=s.h,.state={.actual=UB_AI_UNKNOWN}};
 int n=ub_ai_body(&r,UB_AUD_REPORT,body,NULL,sizeof body);
 CHECK(n && ub_ai_body(&d,UB_AUD_REPORT,NULL,body,n)==n);
 for (unsigned j=12;j<=13;j++) {
  body[72+j]=1;
  CHECK(!ub_ai_body(&d,UB_AUD_REPORT,NULL,body,n));
  body[72+j]=0;
 }
 r.state.active=r.h.rev;
 CHECK(ub_ai_body(&r,UB_AUD_REPORT,body,NULL,sizeof body)==n && ub_ai_body(&d,UB_AUD_REPORT,NULL,body,n)==n && d.state.active==3);
 r.state.actual=UB_AI_DISC; CHECK(!ub_ai_body(&r,UB_AUD_REPORT,body,NULL,sizeof body));
 r.state=(struct ub_ai_status){.pending=UB_AI_PICK};
 int bare=ub_ai_body(&r,UB_AUD_TOPIC,body,NULL,sizeof body);
 r.path=path; r.length=8; r.size=99;
 n=ub_ai_body(&r,UB_AUD_TOPIC,body,NULL,sizeof body);
 CHECK(bare && n>bare && ub_ai_body(&d,UB_AUD_TOPIC,NULL,body,n)==n && !d.action && d.length==8 && d.size==99);
 for (int i=bare+1;i<n;i++) CHECK(!ub_ai_body(&d,UB_AUD_TOPIC,NULL,body,i));
 CHECK(!ub_ai_body(&d,UB_AUD_TOPIC,NULL,body,n+1));
 r.usb_lost=1;CHECK(!ub_ai_body(&r,UB_AUD_TOPIC,body,NULL,sizeof body));
 r.state.reason=UB_AI_LOST;CHECK(!ub_ai_body(&r,UB_AUD_REPORT,body,NULL,sizeof body));
 CHECK(ub_ai_body(&r,UB_AUD_TOPIC,body,NULL,sizeof body)==n && ub_ai_body(&d,UB_AUD_TOPIC,NULL,body,n)==n && d.usb_lost);
 body[84]=2;CHECK(!ub_ai_body(&d,UB_AUD_TOPIC,NULL,body,n));
 r.usb_lost=0;r.state.reason=UB_AI_RESERVED_RECALL;
 CHECK(!ub_ai_body(&r,UB_AUD_REPORT,body,NULL,sizeof body));
}
static void choice_wire(void) {
 struct ub_ai_topic s={.action=UB_AI_CANCEL},d;
 uint8_t b[1024];
 int n=ub_ai_body(&s,UB_AUD_SET,b,NULL,sizeof b);
 CHECK(n==65 && ub_ai_body(&d,UB_AUD_SET,NULL,b,n)==n && d.action==UB_AI_CANCEL && !ub_ai_is_pick(d.action));
 CHECK(!ub_ai_body(&d,UB_AUD_SET,NULL,b,66));
 s=(struct ub_ai_topic){.h={.media=2},.action=UB_AI_PICK,.size=3,.path=(const uint8_t *)"one.mka",.length=7,.token=0x1234567887654321ull};
 s.edit.v[8]=4;
 n=ub_ai_body(&s,UB_AUD_SET,b,NULL,sizeof b);
 CHECK(n && ub_ai_body(&d,UB_AUD_SET,NULL,b,n)==n && d.edit.v[8]==4 && d.token==s.token);
 for (unsigned i=0;i<12;i++) if (i!=7 && i!=8) {
  s.edit.v[i]=1;
  CHECK(!ub_ai_body(&s,UB_AUD_SET,b,NULL,sizeof b));
  s.edit.v[i]=0;
 }
 /* the worker's wait for a choice exists only with a pending pick, on both wires */
 for (unsigned op=UB_AUD_REPORT;op;op=op==UB_AUD_REPORT?UB_AUD_TOPIC:0) {
  s=(struct ub_ai_topic){.h={.media=2},.state={.pending=UB_AI_PICK},.choosing=1};
  n=ub_ai_body(&s,op,b,NULL,sizeof b);
  CHECK(n>87 && b[87]==1 && ub_ai_body(&d,op,NULL,b,n)==n && d.choosing);
  s.state.pending=UB_AI_NONE;
  n=ub_ai_body(&s,op,b,NULL,sizeof b);
  CHECK(n>87 && !b[87]);
  b[87]=1;
  CHECK(!ub_ai_body(&d,op,NULL,b,n));
 }
}
static void failed_wire(void) {
 uint8_t b[4096],p[UB_AI_PATH_MAX];
 memset(p,'a',sizeof p);
 struct ub_ai_topic t={.h={.media=3},.error_line=9,.failed={p,sizeof p,100,77,1},.state={.reason=UB_AI_SETTING}},d;
 int n=ub_ai_body(&t,UB_AUD_TOPIC,b,NULL,sizeof b);
 CHECK(n && ub_ai_body(&d,UB_AUD_TOPIC,NULL,b,n)==n && d.failed.length==sizeof p && !memcmp(d.failed.path,p,sizeof p) &&
       d.failed.token==77 && d.failed.size==100 && d.failed.pcm);
 for (int i=1;i<n;i++) {   /* exactly i bytes on the heap: a read past the body is the sanitizer's */
  uint8_t *cut=malloc(i);
  memcpy(cut,b,i);
  CHECK(!ub_ai_body(&d,UB_AUD_TOPIC,NULL,cut,i));
  free(cut);
 }
 CHECK(!ub_ai_body(&t,UB_AUD_REPORT,b,NULL,sizeof b));
 t.failed.length=0; t.reset=4;   /* never a third flag of the byte */
 CHECK(!ub_ai_body(&t,UB_AUD_TOPIC,b,NULL,sizeof b));
}
static void flac_handoff(void) {
 int before=bus_fd_count();
 bus_stock_link("apl_bdv",0);
 serve(1);
 int control=raw_connect("engage");
 uint8_t bytes[48]={0};
 struct ub_bus_hdr h={UB_BUS_MAGIC,1,1,UB_BUS_K_LANE_HELLO,0,0,24,0,0,0};
 ub_bus_hdr_put(bytes,&h);
 ub_bus_put32(bytes+24,ub_bus_build_id()); ub_bus_put32(bytes+28,7);
 as_put(bytes+32,UINT64_C(0x100000123)); ub_bus_put32(bytes+40,11); ub_bus_put32(bytes+44,3);
 for (int i=0;i<3;i++) {
  if (i==1) CHECK(!raw_hello(control,UB_BUS_ROLE_BDV,0,NULL));
  int fd=raw_connect("engage");
  bytes[24]^=(i==1);
  CHECK(send(fd,bytes,sizeof bytes,MSG_NOSIGNAL)==48);
  bytes[24]^=(i==1);
  pump();
  if (i<2) CHECK(!fx_source.kind && !recv(fd,bytes,1,MSG_DONTWAIT));
  else {
   CHECK(fx_source.kind==UB_BUS_SEV_LANE && fx_source.lane.pick==7 && fx_source.lane.media==3 &&
         fx_source.lane.boot==UINT64_C(0x100000123) && fx_source.lane.load==11);
   if (fx_source.kind) {
    CHECK(recv(fd,bytes,1,MSG_DONTWAIT)<0 && errno==EAGAIN);
    CHECK(send(fx_source.lane.fd,"a",1,MSG_NOSIGNAL)==1 && recv(fd,bytes,1,0)==1 && *bytes=='a');
    close(fx_source.lane.fd);
   }
  }
  close(fd);
 }
 close(control); pump(); ub_bus_server_close(&fx_srv);
 CHECK(before==bus_fd_count());
 bus_stock_link("apl_bdv","/dev/null");
}
int main(void) {
#ifdef BUS_AUDIO_SETUP
 BUS_AUDIO_SETUP
#endif
 vectors_init();
 UB_CASE(0,audio_body);
 bus_test_setup();
 UB_CASE(0,pcm_route);
 UB_CASE(0,memory_codec);
 UB_CASE(0,again_codec);
 UB_CASE(0,sync_pcm_rule);
 UB_CASE(0,action_codec);
 UB_CASE(0,choice_wire);
 UB_CASE(0,failed_wire);
 UB_CASE(0,suffix_kinds);
 UB_CASE(0,flac_handoff);
#ifdef BUS_AUDIO_EXTRA_CASES
 BUS_AUDIO_EXTRA_CASES
#endif
 UB_CASE(0,registry); UB_CASE(0,protected_topic); UB_CASE(0,permissions); UB_CASE(0,negotiation); UB_CASE(0,peers);
 return ub_case_finish() || bus_test_end(UB_CASE_TEST,"audio roles, minor, audio bodies and peer exchange");
}
