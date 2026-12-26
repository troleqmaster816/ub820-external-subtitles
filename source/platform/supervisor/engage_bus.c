/* engage's loop: engage.sock and the one stick store in one poll() (engage_bus.h). */
#include "platform/supervisor/engage_bus.h"
#include "platform/supervisor/ub.h"
#include "platform/supervisor/system.h"
#include "platform/bus/bus.h"
#include "platform/bus/frame.h"
#include "platform/bus/ops.h"
#include "platform/store/store.h"
#include "platform/log/log.h"
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include "platform/store/storage_set.h"
#include "platform/store/engage_cfg.h"

#define OPS_MAX 24u
#define MODULES_MAX 32u

#include "platform/bus/audio.h"
#include "platform/delivery/premain.h"
#include "platform/os/sha256.h"

#include <signal.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include "platform/supervisor/audmem.h"
#include "platform/supervisor/prot_mirror.h"
pid_t ub_flac_start(int fd,uint32_t peer);
/* features/audio/format/lpcm.c: a WAV/W64 head that the native LPCM rule refuses (one copy of that rule) */
int ub_aud_wav_decoded(const uint8_t *head,uint32_t n,uint64_t size);
struct audio_owner {
 struct { pid_t pid; struct ub_ai_scope source; uint8_t stopping; } child[2];   /* the decoder of the track that plays and the pending pick's */
 /* kind: the accepted action, published once verified; stranded: BDV reports our reserve current unbound; fresh: nothing
  * reported yet since the newest pick */
 uint8_t granted,sync,recalling,kind,stranded,fresh;
 uint8_t wave,wav_decoded;   /* the current pick is a WAV/W64; its HEAD says that the decoder plays it, never the native route */
 struct { uint8_t stream, disc[16], edition[16]; } back;   /* one slot: the return target BDV stated, per disc and edition */
 /* companion: the current pick's companion digest. row: what a running recall must meet. */
 uint8_t companion[32], row[UB_AM_MAX], previous;
 uint32_t remembered, departed;            /* revisions whose memory change is staged */
 uint8_t view[UB_AM_MAX];                  /* the whole projected row, apart from the live choice */
 struct ub_am mem;
 struct ub_engage_job head;
 struct ub_ai_topic topic;
 uint8_t path[UB_AI_PATH_MAX];
 uint32_t ticket, serial;
 int submit;
 struct ub_bus_server_event lane;          /* the pick's decoder lane, held until one of the two decoders is reaped; lane.kind 0: none */
 /* with previous set: the track the topic no longer names, whole. It is the topic again when the pick ends and BDV says it goes on */
 struct { struct ub_ai_topic topic; uint8_t path[UB_AI_PATH_MAX], companion[32], wave, wav_decoded, recalling; } old;
};
static struct {
 struct ub_bus_server server;
 struct audio_owner audio;
 /* the files apl_bdv still reads raw, as its PROTECTED records state them (prot_mirror.h); serial: the topic's rev;
  * media: the attachment the topic was last published for */
 struct { struct ub_prot_mirror m; uint32_t serial, media; } prot;
} endpoint;
static struct ub_store store;
static int serving, failed_once, store_state;   /* store_state: 0 not opened, 1 open, -1 unavailable */
static uint64_t retry_at;                        /* a failed open is tried again once a second */
static struct ub_bus_op ops[OPS_MAX];
static struct ub_module *owner[OPS_MAX];         /* 0: engage's own op */
static unsigned op_count;
static struct ub_bus_topic topics[UB_ENGAGE_TOPIC_COUNT];
static struct ub_module *style_owner;            /* the module rendering the STYLE topic */
static struct { void (*on_event)(void *, const struct ub_store_event *); const struct ub_store_domain *d; } domains[UB_STORE_D_MAX];
static struct ub_module *kicked[MODULES_MAX];
static unsigned kicked_count;
static int in_store_event;
/* The store could not open (store_state -1): the domains are still kept, and every change is settled
 * NOT_SAVED by a fence of engage's own (mark 0, W_NO_TOOL) in the next drain, as the store's fence
 * would: outside every handler, after the stage. */
static uint32_t unavailable_fence;

static uint64_t clock_ms(void *ctx) { (void)ctx; return (uint64_t)ub_now_ms(); }

/* ---- the store's evidence lines: one place writes them ------------------------------------------- */
#define RING_MAX 64u
struct ring_entry { unsigned long long seq, t, since; unsigned src, from, to, mm, gen; };
static unsigned long long ring_cursor;
static uint32_t ring_hash;
static int ring_hashed;
static const char *media_name(unsigned m) {
 static const char *const n[] = {"none", "ambiguous", "unreadable", "readable", "verified"};
 return m <= UB_STORE_M_VERIFIED ? n[m] : "?";
}
static const char *src_name(unsigned s) { return s == 1 ? "child" : s == 2 ? "probe" : "owner"; }
/* Logs the ring entries of one rendering of the store's dump (text, NUL-terminated) not logged before,
 * each once and in order; entries that fell out of the ring unseen are counted. */
static void ring_emit(const char *text) {
 static const char key[] = "\"ring\":[";
 struct ring_entry e[RING_MAX];
 unsigned n = 0;
 const char *p = strstr(text, key);
 if (!p) return;
 p += sizeof key - 1;
 while (n < RING_MAX) {
  int used = 0;
  if (n && *p == ',') p++;
  if (sscanf(p, "{\"seq\":%llu,\"t\":%llu,\"since\":%llu,\"src\":%u,\"from\":%u,\"to\":%u,\"mm\":%u,\"gen\":%u}%n",
             &e[n].seq, &e[n].t, &e[n].since, &e[n].src, &e[n].from, &e[n].to, &e[n].mm, &e[n].gen, &used) != 8 || !used) break;
  p += used; n++;
 }
 if (n && e[0].seq > ring_cursor)
  ub_log("storage", UB_ALWAYS, "store ring: %llu entries not logged", e[0].seq - ring_cursor);
 for (unsigned i = 0; i < n; i++) {
  if (e[i].seq < ring_cursor) continue;
  ub_log("storage", UB_ALWAYS, "store ring: seq=%llu src=%s t=%llu since=%llu gen=%u %s -> %s mm=%u", e[i].seq, src_name(e[i].src),
         e[i].t, e[i].since, e[i].gen, media_name(e[i].from), media_name(e[i].to), e[i].mm);
  ring_cursor = e[i].seq + 1;
 }
}
#ifdef UB_HOST_TEST
void ub_engage_test_ring(const char *text);
void ub_engage_test_ring(const char *text) { ring_emit(text); }
#endif
static void ring_log(void) {
 static char text[12288];
 struct ub_bus_json j;
 if (store_state <= 0) return;
 ub_bus_json_init(&j, (uint8_t *)text, 0, sizeof text - 1);
 ub_store_dump(&store, &j);
 if (ring_hashed && j.hash == ring_hash) return;
 ring_hash = j.hash; ring_hashed = 1;
 text[j.pos < sizeof text - 1 ? j.pos : sizeof text - 1] = 0;
 ring_emit(text);
}

/* ---- the server's tables ---------------------------------------------------------------------- */
static void audio_publish(struct audio_owner *a) {
 if (!++a->serial) a->serial++;
 ub_engage_publish(UB_AUD_TOPIC);
}

/* ---- the files apl_bdv still reads raw (UB_SFTP_PROTECTED_TOPIC) ---------------------------------------- */
/* The attachment the entries must name: the store's media_gen while VERIFIED, else 0 (no entry), the same counter
 * the AUDIO topic hands apl_bdv as h.media. */
static uint32_t prot_media(void) {
 struct ub_store_state_hdr st;
 ub_engage_status(&st);
 return st.media_state == UB_STORE_M_VERIFIED ? st.media_gen : 0;
}
static void prot_publish(void) {
 if (!++endpoint.prot.serial) endpoint.prot.serial++;
 ub_engage_publish(UB_SFTP_PROTECTED_TOPIC);
}
/* Outside every handler: a new attachment changes which entries count. */
static int prot_pass(void) {
 uint32_t media = prot_media();
 if (media == endpoint.prot.media) return 0;
 endpoint.prot.media = media;
 prot_publish();
 return 1;
}
/* A PROTECTED record: admitted with engage's boot (the AUDIO topic's), from role BDV, naming the peer's own
 * incarnation; DONE once the mirror holds it, else refused E_CHANGED (apl_bdv sends it again). */
static void prot_request(struct ub_bus_call *call) {
 uint16_t n;
 const uint8_t *body = ub_bus_call_body(call, &n);
 const struct ub_bus_peer *peer = ub_bus_call_peer(call);
 if (ub_prot_admit(&endpoint.prot.m, endpoint.audio.topic.h.boot, peer->role == UB_BUS_ROLE_BDV, peer->pid, peer->birth, body, n)) {
  ub_bus_refuse(call, UB_BUS_E_CHANGED);
  return;
 }
 ub_log_line("audio", "protected slot=%u held=%u unacked=0x%04x len=%u", body[26], body[27], (unsigned)ub_bus_get16(body + 24),
             (unsigned)ub_bus_get16(body + 28));
 ub_bus_done(call, 0, NULL, 0);
 prot_publish();
}

static void bus_event(const struct ub_bus_server_event *);
/* No track before this one: the one end of previous, whatever ended it. */
static void audio_forget(struct audio_owner *a) { a->previous=a->topic.keep=0; }
static void audio_failed(struct audio_owner *a, unsigned reason) {
 a->topic.action = a->topic.state.pending = UB_AI_NONE;
 a->topic.state.reason = reason;
 a->ticket = a->submit = 0;
 audio_publish(a);
}

static int audio_installed(const struct ub_ai_topic *t) {
 int native=0;
 const struct ub_ai_kind *k=ub_ai_kind(t->path,t->length);
 native=k && k->cinema && !t->pcm;   /* a Matroska or MP4 track without PCM may pass a cinema stream through */
 return (!native && !ub_ai_filter_coding(t->path,t->length)) ||
        ub_premain_pair(t->h.pid,t->h.birth,"external_subtitles_precision_source","external_audio_libavd");
}

static int changed_settings(const struct ub_ai_topic *t,const struct ub_ai_topic *m) {
 uint8_t before[24],after[24];
 ub_ai_options(before,t->pick,t->token,t->pcm,&t->edit);
 ub_ai_options(after,m->pick,m->token,m->pcm,&m->edit);
 return memcmp(before,after,24) || memcmp(t->edit.map,m->edit.map,ub_ai_mapsize(&m->edit));
}
/* Bound each decimal before scaling. The wire map uses absolute disc
 * times so a jump never depends on which anchors played before it. */
static int digits(const char **s,int min,int max) {
 int n=0,i=0;
 while (i<max && **s>='0' && **s<='9') { n=n*10+*(*s)++-'0'; i++; }
 return i<min?-1:n;
}
static unsigned audio_map(struct ub_ai_edit *e,const uint8_t *p,unsigned len) {
 if (!len || len>UB_UFS_SYNC_MAX) return 1;
 unsigned line=0;
 while (len) {
  const uint8_t *lf=memchr(p,'\n',len);
  unsigned n=lf?(unsigned)(lf-p):len,used=n+!!lf;
  if (lf && n && p[n-1]=='\r') n--;
  char row[64]; line++;
  if (!n || n>=sizeof row || memchr(p,0,n) || memchr(p,'\r',n)) return line;
  memcpy(row,p,n); row[n]=0; p+=used; len-=used;
  if (line==1) { if (strcmp(row,"ub820-sync 1")) return line; continue; }
  if (line==2 && !strncmp(row,"audio-fps ",10)) {
   e->map[0]=!strcmp(row+10,"23.976")?1:!strcmp(row+10,"24")?2:!strcmp(row+10,"25")?3:0;
   if (!e->map[0]) return line;
   continue;
  }
  if (strncmp(row,"at ",3) || e->map[1]>=64) return line;
  const char *q=row+3;
  int hr=digits(&q,1,4);
  if (hr<0 || *q++!=':') return line;
  int m=digits(&q,2,2);
  if (m<0 || m>59 || *q++!=':') return line;
  int s=digits(&q,2,2);
  if (s<0 || s>59 || *q++!='.') return line;
  int ms=digits(&q,3,3);
  if (ms<0 || strncmp(q," offset ",8) || (q[8]!='+' && q[8]!='-')) return line;
  int sign=q[8]=='-'?-1:1; q+=9;
  int sec=digits(&q,1,3);
  if (sec<0 || *q++!='.') return line;
  int frac=digits(&q,3,3);
  int64_t at=(((int64_t)hr*60+m)*60+s)*1000+ms;
  if (at>UINT32_MAX || frac<0 || *q) return line;
  uint8_t *b=e->map+ub_ai_mapsize(e);
  ub_bus_put32(b,at); ub_bus_put32(b+4,sign*(1000*sec+frac));
  if (!ub_ai_row_ok(e,e->map[1])) return line;
  e->map[1]++;
 }
 return !e->map[0] && !e->map[1]?line:0;
}
static int digest(const uint8_t *p, uint32_t n, uint8_t out[32]) {
 struct ub_sha256 sha;
 char hex[65];
 ub_sha256_init(&sha);
 ub_sha256_feed(&sha,p,n);
 ub_sha256_end(&sha,hex);
 return ub_ufs_hex_get(out,hex);
}
/* A viewer's pick with default settings takes the remembered ones of this exact file (any_track: a
 * single track, with its token) or of this exact track. */
static void audio_restore(struct audio_owner *a, int any_track) {
 struct ub_ai_topic *t=&a->topic;
 uint8_t like[UB_AM_MAX];
 ub_am_row(like,t,a->companion,t->token,0,NULL);
 const uint8_t *r=!a->recalling?ub_am_restore(&a->mem,&t->h,like,any_track,&t->reset):NULL;
 if (!r) return;
 memcpy(t->edit.v,r+112,7); t->edit.v[8]|=r[120];
 t->pcm=r[119];   /* the route the settings were made on: Level, speed and pitch need PCM */
 if (any_track) t->token=ub_ai_token(r+104);
}
/* The viewer's recall (RED, a FILES pick of the remembered file) of a file that changed since: a fresh
 * pick of it with default settings. The automatic recall stays exact. */
static int red_changed(struct audio_owner *a, const uint8_t *was, const uint8_t *now) {
 if (a->recalling!=2 || !memcmp(was,now,32)) return 0;
 a->recalling=0; a->kind=UB_AI_PICK; memset(a->topic.edit.v,0,7); a->topic.edit.v[8]=0; a->topic.pcm=0;
 return 1;
}
/* A WAV or W64 is PCM either way; the decoder plays it where the native rule refuses it or its sync file has cuts. */
static int wave_pcm(const struct audio_owner *a, const struct ub_ai_edit *e) {
 return a->wave && (a->wav_decoded || ub_ai_sync_pcm(e));
}
static void audio_head(struct ub_engage_job *job, const struct ub_store_event *ev) {
 struct audio_owner *a = &endpoint.audio;
 struct ub_ai_topic *t = &a->topic;
 const struct ub_store_result *res = &ev->u.job.res;
 if (job != &a->head || !a->ticket || ev->u.job.job_id != a->ticket) return;
 a->ticket = 0;
 if (a->sync) {
  int cls=res->op_class[0][0];
  a->sync=0;
  if (ev->kind!=UB_STORE_EV_JOB_DONE || !ev->verified || res->cls!=UB_STORE_C_DURABLE ||
      res->late || res->media_gen!=t->h.media || (cls!=UB_UFS_DONE && cls!=UB_UFS_ABSENT)) {
   audio_failed(a,UB_AI_LOST); return;
  }
  memset(a->companion,0,32);
  if (cls==UB_UFS_DONE) {
   const uint8_t *p=ev->u.job.bytes;
   if (p && digest(p,ev->u.job.n,a->companion)) { audio_failed(a,UB_AI_LOST); return; }
   t->error_line=p?audio_map(&t->edit,p,ev->u.job.n):1;
   if (t->error_line) {
    memset(t->edit.map,0,sizeof t->edit.map);
    if (!t->edit.v[8] && !a->recalling) {   /* the viewer ignored this very file's same companion before */
     uint8_t like[UB_AM_MAX];
     ub_am_row(like,t,a->companion,t->token,0,NULL);
     if (ub_am_ignored(&a->mem,&t->h,like)) t->edit.v[8]=4;
    }
    if (!t->edit.v[8]) {   /* the refused pick stays named: Ignore re-picks exactly it */
     t->failed=(__typeof__(t->failed)){t->path,t->length,t->size,a->recalling?ub_ai_token(a->row+104):t->token,t->pcm};
     audio_failed(a,UB_AI_SETTING); return;
    }
   }
  }
  goto ready;
 }
 if (ev->kind != UB_STORE_EV_JOB_DONE || !ev->verified || res->cls != UB_STORE_C_DURABLE || res->late ||
     res->media_gen != t->h.media || res->op_class[0][0] != UB_UFS_DONE ||
     !ev->u.job.bytes || ev->u.job.n != (t->size < 65536 ? t->size : 65536)) {
  audio_failed(a,UB_AI_LOST);
  return;
 }
 if (digest(ev->u.job.bytes,ev->u.job.n,t->digest) || !audio_installed(t)
     || (a->recalling && memcmp(t->digest,a->row+40,32) && !red_changed(a,a->row+40,t->digest))
    ) {
  audio_failed(a,UB_AI_LOST);
  return;
 }
 {const struct ub_ai_kind *k=ub_ai_kind(t->path,t->length);   /* engage's one reading of the verified head */
  a->wave=k && k->plain==1;
  a->wav_decoded=a->wave && ub_aud_wav_decoded(ev->u.job.bytes,ev->u.job.n,t->size);}
 a->sync=1; a->submit=1;
 return;
ready:
 t->action = UB_AI_PICK;
 t->pick=t->h.rev;
 /* A recall binds only the remembered track on its remembered route. */
 if (a->recalling && memcmp(a->companion,a->row+72,32) && !red_changed(a,a->row+72,a->companion)) {
  audio_failed(a,UB_AI_LOST); return;
 }
 if (a->recalling) { t->token=ub_ai_token(a->row+104); t->route=a->row[124]; }
 else audio_restore(a,!t->token);   /* a named track takes only its own remembered settings */
 t->action = a->kind;   /* after the recall checks: a RED of a changed file is a PICK, open to a choice */
 if (wave_pcm(a,&t->edit)) { t->pcm=1; t->route=!!t->route; }   /* only the decoder plays it: the PCM route whatever was remembered or asked */
 a->granted=1;   /* any pick may need the decoder: apl_bdv plays PCM where the outputs do not take the original */
 audio_publish(a);
}

/* The admission of a picked file before any I/O, for the viewer's pick and a recall alike. */
static int pick_admitted(const struct audio_owner *a, const struct ub_ai_topic *m) {
 if (m->h.media != a->topic.h.media || m->length <= 4 || !ub_ufs_exact_path(m->path,m->length)) return 0;
 const uint8_t *suffix = m->path+m->length-4;
 if (m->length>=10 && (m->length==10 || m->path[m->length-11]=='/') &&
     !strncasecmp((const char *)suffix-6,"loader.mkv",10)) return 0;
 const struct ub_ai_kind *kind = ub_ai_kind(m->path,m->length);
 int plain = kind && kind->plain;
 if (!ub_ai_decode(m->path,m->length))
 if ((!plain && !ub_ai_filter_coding(m->path,m->length)) || !audio_installed(m)) return 0;
 return 1;
}

/* A load's revision 0 with a verified view of this medium, whichever came first: the remembered
 * automatic choice goes through the viewer's own admission, once (it takes revision 1). */
static int audio_recall_row(struct audio_owner *a, const uint8_t *r) {
 struct ub_ai_topic *t=&a->topic;
 struct ub_ai_topic m={.h=t->h,.pcm=r?r[119]:0,.length=r?ub_bus_get16(r+126):0,.path=r?r+UB_AM_ROW:NULL};
 if (!r || !pick_admitted(a,&m)) return 0;
 if (r!=a->row) { audio_forget(a); memcpy(a->row,r,ub_am_bytes(r)); }
 memcpy(a->path,m.path,m.length);
 t->path=a->path; t->length=m.length; t->pcm=m.pcm;
 t->size=ub_bus_get32(r+32)|(uint64_t)ub_bus_get32(r+36)<<32;
 memset(&t->edit,0,sizeof t->edit); memcpy(t->edit.v,r+112,12); t->edit.v[9]=t->disc_rate;
 t->token=t->pick=t->tracks.n=t->route=t->channels=t->error_line=0;
 t->failed.length=t->reset=t->choosing=0;
 a->sync=t->remembered=0; a->recalling=1; a->kind=UB_AI_RECALL; a->submit=1;
 t->saved=!a->mem.count;   /* memory already holds this choice when nothing newer is pending */
 t->h.rev++; t->state.reason=UB_AI_OK; t->state.pending=UB_AI_PICK; t->action=UB_AI_NONE;
 t->scan=t->film=0; t->keep=a->previous;
 audio_publish(a);
 return 1;
}
static void audio_recall(struct audio_owner *a, unsigned media_state) {
 struct ub_ai_topic *t=&a->topic;
 if (!t->h.load || t->h.rev || a->ticket || a->submit) return;
 int viewed = t->h.media && a->mem.media==t->h.media;   /* this medium's memory was read, valid or not */
 const uint8_t *row=viewed ? ub_am_find(&a->mem,&t->h,NULL,0) : NULL;
 if (row && audio_recall_row(a,row)) return;
 /* No recall, stated with its reason while BDV reports our reserve current unbound (BDV returns to the disc);
  * never while the stick or its memory is still being read. */
 if (a->stranded && (viewed || (!t->h.media && media_state != UB_STORE_M_READABLE))) {
  ub_log_line("audio","no recall: %s",!t->h.media ? "no verified stick" : !a->mem.valid ? "memory not valid" :
              a->mem.lost ? "memory lost" : row ? "choice unavailable" : "no automatic choice");
  t->h.rev++; t->state.pending=t->action=UB_AI_NONE;
  t->state.reason=viewed && a->mem.valid && !a->mem.lost && !row ? UB_AI_OK : UB_AI_NO_RECALL;
  audio_publish(a);
 }
}
/* While the disc plays, the topic names the newest remembered file of this disc and edition (RED's
 * target) in its own view; the live choice, which the memory saves, is never touched. */
static void audio_view(struct audio_owner *a) {
 struct ub_ai_topic *t=&a->topic;
 const uint8_t *r=!t->state.pending && !t->action && t->state.actual==UB_AI_DISC && !a->ticket && !a->submit ?
                  ub_am_find(&a->mem,&t->h,NULL,1) : NULL;
 unsigned n=r?ub_bus_get16(r+126):0;
 if (!r ? !t->remembered : t->remembered && !memcmp(a->view,r,ub_am_bytes(r))) return;
 t->view=(struct ub_ai_view){0};
 if ((t->remembered=!!r)) {
  memcpy(a->view,r,ub_am_bytes(r));
  t->view.path=a->view+UB_AM_ROW; t->view.length=n; t->view.pcm=r[119];
  t->view.token=ub_ai_token(r+104); t->view.multi=!!(r[125]&UB_AM_MULTI); t->view.route=r[124];
  if (r[125]&UB_AM_DESC) memcpy(t->view.track,r+UB_AM_ROW+n,56);
  t->view.size=ub_bus_get32(r+32)|(uint64_t)ub_bus_get32(r+36)<<32;
  memcpy(t->view.edit.v,r+112,12);
 }
 audio_publish(a);
}
/* The playing choice as an automatic row. A recalled track was probed with its token: the file's list and
 * the track's description stay as remembered (the recall met this exact file). */
static unsigned active_row(struct audio_owner *a, uint8_t *row) {
 struct ub_ai_topic *t=&a->topic;
 uint64_t token=t->token?t->token:t->tracks.n==1?ub_ai_token(t->tracks.row[0]):0;
 int multi=t->tracks.n>1 || (a->recalling && (a->row[125]&UB_AM_MULTI));
 const uint8_t *known=a->recalling && (a->row[125]&UB_AM_DESC) ? a->row+ub_am_bytes(a->row)-56 : NULL;
 return ub_am_row(row,t,a->companion,token,UB_AM_AUTO|(multi?UB_AM_MULTI:0),known);
}
/* A confirmed external revision is remembered once, automatic. The viewer's AUDIO departure from
 * it is Off for the next load; its adjustments stay. */
static void audio_remember(struct audio_owner *a) {
 struct ub_ai_topic *t=&a->topic;
 uint8_t row[UB_AM_MAX];
 if (t->state.pending || !t->pick) return;
 if (t->state.actual==UB_AI_EXTERNAL && t->state.active==t->h.rev && t->route && a->remembered!=t->h.rev) {
  unsigned n=active_row(a,row);
  if (a->recalling && !memcmp(row,a->row,n)) { a->remembered=t->h.rev; return; }   /* unchanged */
  if (!ub_am_stage(&a->mem,UB_AM_PICK,&t->h,row)) return;
  a->remembered=t->h.rev;
 } else if (t->state.actual==UB_AI_DISC && t->state.reason==UB_AI_DEPARTED && a->departed!=t->h.rev &&
            ub_am_stage(&a->mem,UB_AM_OFF,&t->h,NULL)) {
  a->departed=t->h.rev; t->route=t->objects=t->tracks.n=0;
 } else return;
 t->saved=0;
 ub_engage_changed(UB_STORE_D_AUDMEM,UB_STORE_NOW);
}
static void audio_memory(void *user, const struct ub_store_event *ev) {
 struct audio_owner *a=&endpoint.audio;
 (void)user;
 if (ub_am_event(&a->mem,ev,&a->topic.h)) { a->topic.saved=1; audio_publish(a); }
}
/* A decoder is named by its revision, at most one by each; a track that goes on under another one takes its decoder along, and
 * whichever had that name is nobody's then. */
static void decoder_rename(struct audio_owner *a, uint32_t from, uint32_t to) {
 for (unsigned i=0;i<2;i++) {
  uint32_t *rev=&a->child[i].source.rev;
  *rev=*rev==from ? to : *rev==to ? 0 : *rev;
 }
}
static unsigned cpu_ms(const struct rusage *u) {
 return (unsigned)(u->ru_utime.tv_sec+u->ru_stime.tv_sec)*1000u+(unsigned)(u->ru_utime.tv_usec+u->ru_stime.tv_usec)/1000u;
}
static int decoder_slot(const struct audio_owner *a) { return !a->child[0].pid ? 0 : !a->child[1].pid ? 1 : -1; }
/* A decoder lives as long as its track plays or is on its way. BDV closes the lane of one it leaves, and that decoder exits by itself;
 * whichever is not wanted any more and still runs is ended here. */
static void decoders(struct audio_owner *a, uint32_t media) {
 const struct ub_ai_topic *t=&a->topic;
 int plays=t->state.pending || (t->state.actual!=UB_AI_DISC && (t->keep || t->state.reason==UB_AI_OK || t->state.reason==UB_AI_SETTING));
 for (unsigned i=0;i<2;i++) {
  uint32_t rev=a->child[i].source.rev;
  int status=0;
  if (!a->child[i].pid) continue;
  struct rusage before,after;   /* its own time: of all children reaped so far */
  getrusage(RUSAGE_CHILDREN,&before);
  pid_t r=waitpid(a->child[i].pid,&status,WNOHANG);
  if (r==a->child[i].pid || (r<0 && errno==ECHILD)) {
   getrusage(RUSAGE_CHILDREN,&after);
   ub_log_line("audio","decoder reaped pid=%u rev=%u status=%d cpu=%u",(unsigned)a->child[i].pid,rev,r<0?-1:status,cpu_ms(&after)-cpu_ms(&before));
   a->child[i].pid=0; a->child[i].stopping=0;
   continue;
  }
  int own=rev==t->h.rev && plays,                                                                          /* the topic's */
      replaced=a->previous && rev==a->old.topic.h.rev && (!t->state.active || rev==t->state.active),       /* the copy's, until BDV says that another plays */
      begun=t->state.pending==UB_AI_PICK && (a->fresh || rev==t->state.active),                            /* a pick overtaken by the newest may play already: BDV says */
      back=t->action==UB_AI_CANCEL && rev==t->h.rev-1;                                                     /* so may one just taken back */
  int wanted=ub_ai_same_load(&a->child[i].source,&t->h) && a->child[i].source.media==media && t->state.pending!=UB_AI_OFF &&
             (own || replaced || begun || back);
  if (!wanted && !a->child[i].stopping && (!kill(a->child[i].pid,SIGKILL) || errno==ESRCH)) a->child[i].stopping=1;
 }
}
/* Outside request and store handlers. Recheck attachment even when no
 * command is arriving. A pending OFF never depends on the stick. */
static int audio_pass(struct audio_owner *a) {
 struct ub_store_state_hdr st;
 ub_engage_status(&st);
 struct ub_ai_topic *t = &a->topic;
 uint64_t boot = st.boot_lo | ((uint64_t)st.boot_hi<<32);
 uint32_t media = st.media_state == UB_STORE_M_VERIFIED ? st.media_gen : 0;
 if (t->h.boot != boot || t->h.media != media) {
  t->h.boot = boot;
  t->h.media = media;
  t->pick=t->route=t->tracks.n=a->granted=a->wave=a->wav_decoded=0;
  t->reset=t->failed.length=0;   /* facts of this medium's pick */
  audio_forget(a);
  if (t->state.pending == UB_AI_PICK || ub_ai_is_pick(t->action)) audio_failed(a,UB_AI_LOST);
  else audio_publish(a);
 }
 audio_recall(a,st.media_state);
 audio_view(a);
 decoders(a,media);
 if (a->lane.kind && decoder_slot(a)>=0) { struct ub_bus_server_event ev=a->lane; a->lane.kind=0; bus_event(&ev); }
 if (!a->submit) return 0;
 a->submit = 0;
 struct ub_store *store = ub_engage_store();
 struct ub_ufs_media volume;
 uint32_t gen;
 struct ub_bus_media_ref ref = {st.boot_lo,st.boot_hi,media,0};
 a->head.on_event = audio_head;
 unsigned kind=UB_UFS_HEAD;
 if (a->sync) kind=UB_UFS_SYNC;
 if (!store || !ub_store_volume(store,&volume,&gen) || gen != media ||
     ub_store_read_exact(store,&ref,a->path,t->length,kind,kind==UB_UFS_HEAD?t->size:0,&a->head,&a->ticket))
  audio_failed(a,UB_AI_LOST);
 else ub_ufs_media_put(t->volume,&volume);
 return 1;
}

/* A refused sync file is named no longer: the line is the playing track's own again, from the copy. */
static void audio_unname(struct audio_owner *a) {
 if (a->topic.failed.length) { a->topic.failed.length=0; a->topic.error_line=a->old.topic.error_line; }
}
/* The playing choice as recall's row: what a change taken back too late starts anew. */
static void audio_row(struct audio_owner *a) {
 uint8_t row[UB_AM_MAX];
 memcpy(a->row,row,active_row(a,row));
}
/* The playing track's topic, before a pick or an edit replaces it. */
static void audio_copy(struct audio_owner *a) {
 struct ub_ai_topic *t=&a->topic;
 audio_row(a); audio_unname(a); a->old.topic=*t; a->previous=1;
 memcpy(a->old.path,t->path,t->length); memcpy(a->old.companion,a->companion,32);
 a->old.wave=a->wave; a->old.wav_decoded=a->wav_decoded; a->old.recalling=a->recalling;
}
/* The playing pick again as a new revision, with its settings as they stand: after an edit, or for outputs that changed.
 * Its track and list stay. */
static void audio_rerun(struct audio_owner *a) {
 struct ub_ai_topic *t = &a->topic;
 audio_copy(a);
 t->h.rev++; a->kind=UB_AI_EDIT; t->keep=1; t->scan=t->film=0;
 t->state.pending=UB_AI_PICK; t->action=UB_AI_EDIT; t->route=0; if (t->state.reason!=UB_AI_STALLED) t->state.reason=0;   /* a restart says so */
 a->granted=1;
}

/* The pick ended and the track before it goes on, under the pick's revision: the topic names that track again. A sync file
 * that ended the pick stays named, for its Ignore. */
static void audio_stays(struct audio_owner *a) {
 struct ub_ai_topic *t=&a->topic, was=*t;
 uint8_t path[UB_AI_PATH_MAX];
 *t=a->old.topic; t->h=was.h; t->disc_rate=was.disc_rate; t->scan=was.scan; t->action=UB_AI_NONE;
 memcpy(path,a->path,was.length); memcpy(a->path,a->old.path,t->length); memcpy(a->old.path,path,was.length);
 t->path=a->path;
 t->failed=was.failed; t->failed.path=a->old.path;
 if (t->failed.length) t->error_line=was.error_line;
 memcpy(a->companion,a->old.companion,32);
 a->wave=a->old.wave; a->wav_decoded=a->old.wav_decoded; a->recalling=a->old.recalling;
 a->submit=a->ticket=a->granted=a->previous=0;
 decoder_rename(a,a->old.topic.h.rev,t->h.rev); a->remembered=t->h.rev;
}
static int audio_request(struct audio_owner *a, struct ub_bus_call *call) {
 uint16_t n;
 const uint8_t *body = ub_bus_call_body(call,&n);
 const struct ub_bus_peer *peer = ub_bus_call_peer(call);
 unsigned op = ub_bus_call_op(call)->op;
 struct ub_ai_topic m, *t = &a->topic;
 if (!ub_ai_body(&m,op,NULL,body,n) || !t->h.boot || m.h.boot != t->h.boot) return 0;
 if (op == UB_AUD_REPORT) {
  if (peer->role != UB_BUS_ROLE_BDV || peer->pid != m.h.pid || peer->birth != m.h.birth) return 0;
  if (m.tracks.n && (!ub_ai_same_load(&t->h,&m.h) || m.h.media!=t->h.media || !t->pick)) return 0;
  if (!ub_ai_same_load(&t->h,&m.h)) {
   if (m.h.rev || m.h.birth < t->h.birth ||
       (m.h.birth == t->h.birth && m.h.pid == t->h.pid && m.h.load && m.h.load < t->h.load)) return 0;
   m.h.media = t->h.media;
   t->h = m.h;
   a->submit = a->ticket = t->action = 0;
   t->route = t->objects = t->saved = t->tracks.n = a->recalling = a->stranded = 0;
   t->reset=t->failed.length=0;
   a->remembered = a->departed = t->keep = t->scan = t->film = 0;
  } else if (m.h.rev != t->h.rev) return 0;
  else if (m.state.pending != UB_AI_PICK) a->submit = a->ticket = 0;   /* BDV ended the change: nothing follows */
  a->fresh = 0;
  if (m.back) { a->back.stream=m.back; memcpy(a->back.disc,m.h.disc,16); memcpy(a->back.edition,m.h.edition,16); }
  a->stranded=m.stranded;
  /* a list once stated holds for its revision, as the route does: a restart of ours (a jump) reports neither. It goes
   * when the disc plays and nothing of ours is on the way. */
  if (m.tracks.n) t->tracks=m.tracks;
  else if (m.state.actual==UB_AI_DISC && !m.state.pending) t->tracks.n=0;
  t->disc_rate=m.disc_rate; t->choosing=m.choosing; t->scan=m.scan; t->film=m.film;
  if (t->pick && m.h.media==t->h.media && m.route && m.state.active==t->h.rev) {
   t->route=m.route; t->objects=m.objects; t->channels=m.channels;
   if (ub_ai_adjust(&t->edit,m.route==2)) m.state.reason=UB_AI_SETTING;
  }
  if (m.keep && a->previous) audio_stays(a);
  int back=t->action==UB_AI_CANCEL && t->keep && !m.keep, late=back && m.state.active!=t->h.rev;
  if (back && !late) decoder_rename(a,t->h.rev-1,t->h.rev);   /* the pick itself played before it was taken back: it goes on */
  t->state = m.state;
  if (late && audio_recall_row(a,a->row)) return 1;   /* taken back when the change had begun: that track starts anew */
  if (m.state.pending!=UB_AI_PICK) { audio_forget(a); t->keep=m.keep; }
  else if (m.state.actual==UB_AI_DISC) audio_forget(a);   /* the track before the pick has ended meanwhile */
  if (!m.state.pending) t->action = UB_AI_NONE;
  audio_remember(a);
  /* the outputs changed: apl_bdv decides anew how this choice goes out. The choice itself, PCM too, stays. */
  if (m.again && t->pick && t->route && t->state.active==t->h.rev && !t->state.pending && t->h.rev!=UINT32_MAX)
   audio_rerun(a);
 } else {
  int forget = m.action == UB_AI_FORGET;
  if (forget) m.action = UB_AI_OFF;
  /* the UI (apl_dispsrv) and engage ctl; the server keeps public CTL read-only */
  if ((peer->role != UB_BUS_ROLE_CTL && peer->role != UB_BUS_ROLE_DISPSRV) || !t->h.load || !ub_ai_same_load(&t->h,&m.h) ||
      t->h.rev == UINT32_MAX || m.h.rev != t->h.rev) return 0;
  /* The SET says what it is; the revision (above) pins the file a RECALL, CHOOSE or EDIT is about. */
  if (m.action == UB_AI_RECALL) {   /* RED: the remembered view's own file re-enters through recall's admission */
   if (!t->remembered || !audio_recall_row(a,ub_am_find(&a->mem,&t->h,NULL,1))) return 0;
   a->recalling=2;   /* the viewer's */
   return 1;
  }
  if (m.action == UB_AI_EDIT || m.action == UB_AI_CHOOSE) { m.path=t->path; m.length=t->length; m.size=t->size; }
  if (m.action == UB_AI_EDIT) {
   /* an edit of the playing track; Original <-> PCM keeps the chosen track (no new list) */
   if (!t->pick || !t->route || t->state.active!=t->h.rev || t->state.pending) return 0;
   audio_unname(a);
   m.edit.v[9]=t->disc_rate;
   memcpy(m.edit.map,t->edit.map,sizeof m.edit.map);
   if (wave_pcm(a,&m.edit)) m.pcm=1;   /* a native-only edit (Sync, Original) of such a WAV stays on the decoder */
   if ((t->error_line && !m.edit.v[8]) || ub_ai_adjust(&m.edit,t->route==2 && !m.pcm)) t->state.reason=UB_AI_SETTING;
   else if (changed_settings(t,&m) || (!m.pcm && ub_ai_auto_place(t))) {
    audio_rerun(a);
    t->edit=m.edit; t->pcm=m.pcm; t->reset=0;
   } else t->state.reason=UB_AI_OK;
   audio_publish(a);
   return 1;
  }
  int listed=t->choosing && m.h.media==t->h.media && t->pick==t->h.rev && t->action==UB_AI_PICK && t->state.pending==UB_AI_PICK && t->tracks.n>1;
  if (m.action == UB_AI_CANCEL) {
   /* the viewer keeps the playing track: the pending pick ends, or the refused sync file is named no longer. Over the disc only a
    * choice can be taken back. */
   int pending=t->state.pending==UB_AI_PICK, kept=t->keep && (pending ? a->previous : t->failed.length);
   if (!kept && !listed) return 0;
   if (!kept) t->pick=t->tracks.n=t->reset=0;
   else if (!pending) { audio_unname(a); decoder_rename(a,t->h.rev,t->h.rev+1); a->remembered=t->h.rev+1; }
   t->h.rev++; t->choosing=0; t->state.pending=UB_AI_NONE; t->state.reason=UB_AI_OK; t->action=pending?UB_AI_CANCEL:UB_AI_NONE;
   a->submit=a->ticket=a->granted=0;
   audio_publish(a);
   return 1;
  }
  if (m.action == UB_AI_CHOOSE) {
   if (!listed) return 0;
   unsigned i=0;
   while (i<t->tracks.n && ub_ai_token(t->tracks.row[i])!=m.token) i++;
   if (i==t->tracks.n || !t->tracks.row[i][8] || !audio_installed(&m)) return 0;
   t->pcm=m.pcm; t->token=m.token; t->action=UB_AI_CHOOSE; t->choosing=t->reset=0;
   audio_restore(a,0);
   decoder_rename(a,t->h.rev,t->h.rev+1); t->h.rev++;
   audio_publish(a);
   return 1;
  }
  if (m.action == UB_AI_PICK) {
   if (!pick_admitted(a,&m)) return 0;
   if (m.token && !m.pcm && !ub_ai_decode(m.path,m.length)) return 0;
   /* The sound this pick replaces, as recall's row: a CANCEL of its track choice brings exactly it back. It is the
    * previous track, or the topic's own once BDV has said its route (also in a jump), and nothing once an Off is
    * pending or the disc plays. A pick still pending has made no sound we know of, whatever BDV has just silenced for
    * it. An EDIT's row carries its newest settings. */
   int ours=t->state.actual!=UB_AI_DISC && (a->previous || (t->route && !t->state.pending));
   if (!ours) audio_forget(a);
   else if (!a->previous) audio_copy(a);
   else if (a->kind==UB_AI_EDIT) audio_row(a);
   a->sync=a->recalling=0; a->kind=UB_AI_PICK;   /* the file's remembered settings, else defaults (audio_restore) */
   t->pcm=m.pcm; t->edit=m.edit; t->edit.v[9]=t->disc_rate; t->route=t->error_line=0;
   memcpy(a->path,m.path,m.length);
   t->path = a->path;
   t->length = m.length;
   t->size = m.size;
  } else audio_forget(a);
  t->token=m.token; t->pick=t->tracks.n=t->route=t->objects=t->channels=t->remembered=0;
  t->reset=t->failed.length=t->choosing=t->error_line=0;
  a->granted=0;
  t->h.rev++;
  t->scan=t->film=0; t->keep=a->previous;
  t->state.reason = UB_AI_OK;
  t->state.pending = m.action;
  t->saved = 0;
  /* Off and Forget reach memory at admission, never waiting for the decoder's return. */
  if (m.action == UB_AI_OFF && ub_am_stage(&a->mem,forget ? UB_AM_FORGET : UB_AM_OFF,&t->h,NULL))
   ub_engage_changed(UB_STORE_D_AUDMEM,UB_STORE_NOW);
  a->ticket = 0;
  a->submit = a->fresh = m.action == UB_AI_PICK;
  t->action = a->submit ? UB_AI_NONE : UB_AI_OFF;
 }
 audio_publish(a);
 return 1;
}

static uint16_t render(void *user, uint16_t topic, uint32_t *rev, uint8_t *body, uint16_t cap) {
 (void)user; (void)rev;
 if (topic == UB_AUD_TOPIC) {
  *rev = endpoint.audio.serial;
  const struct audio_owner *a = &endpoint.audio;
  const struct ub_ai_topic *t = &a->topic;
  struct ub_ai_topic w = *t;
  /* the return target this disc and edition's last binding stated, also to a new apl_bdv */
  w.back = !memcmp(a->back.disc,t->h.disc,16) && !memcmp(a->back.edition,t->h.edition,16) ? a->back.stream : 0;
  if (t->remembered) {   /* the wire's path block carries the view; the live choice stays as it is */
   w.size = t->view.size; w.path = t->view.path; w.length = t->view.length; w.pcm = t->view.pcm;
   w.edit=t->view.edit; w.pick=0; w.token=t->view.token; w.route=t->view.route;
   w.tracks.n=!!ub_ai_token(t->view.track);
   if (w.tracks.n) memcpy(w.tracks.row[0],t->view.track,56);
  }
  return ub_ai_body(&w,topic,body,NULL,cap);
  return ub_ai_body(&endpoint.audio.topic,topic,body,NULL,cap);
 }
 if (topic == UB_SFTP_PROTECTED_TOPIC) { *rev = endpoint.prot.serial; return ub_prot_render(&endpoint.prot.m, prot_media(), body, cap); }
 if (topic == UB_SYS_TOPIC) return ub_sys_render(body, cap);
 if (topic == UB_STORE_TOPIC_STATE) return store_state > 0 ? ub_store_render_state(&store, topic, rev, body, cap) : 0;
 if (style_owner && topic == style_owner->bus->topic) return style_owner->bus->render(style_owner, body, cap);
 return 0;
}
/* engage ctl dump engage: SYSTEM, the store, then the modules' sections (pure). */
static void dump(void *user, struct ub_bus_json *j) {
 (void)user;
 ub_bus_json_begin(j, "system"); ub_sys_dump(j); ub_bus_json_end(j);
 if (store_state > 0) { ub_bus_json_begin(j, "store"); ub_store_dump(&store, j); ub_bus_json_end(j); }
 ub_bus_json_begin(j, "features");
 for (struct ub_module *const *mm = ub_modules; *mm; mm++) {
  struct ub_module *m = *mm;
  if (!m->bus || !m->bus->dump) continue;
  ub_bus_json_begin(j, m->id);
  m->bus->dump(m, j);
  ub_bus_json_end(j);
 }
 ub_bus_json_end(j);
}
static void add_op(const struct ub_bus_op *o, struct ub_module *m) {
 unsigned k = 0;
 while (k < op_count && ops[k].op != o->op) k++;
 if (k < op_count || op_count == OPS_MAX || (m && !m->bus->request)) {   /* a build defect: never served twice */
  if (!failed_once) ub_log("core", UB_ALWAYS, "engage.sock: op 0x%04x of %s is not served (%s)", (unsigned)o->op, m ? m->id : "engage",
         k < op_count ? "another owner has it" : op_count == OPS_MAX ? "op table full" : "no handler");
  return;
 }
 ops[op_count] = *o; owner[op_count] = m; op_count++;
}
static void tables(void) {
 static const struct ub_bus_op own[] = {
  {UB_SYS_SET_OPTION, UB_BUS_K_MUTATE, 0, UB_SYS_SET_OPTION_BYTES, UB_SYS_SET_OPTION_BYTES,
   UB_BUS_ROLE_BIT(UB_BUS_ROLE_DISPSRV) | UB_BUS_ROLE_BIT(UB_BUS_ROLE_SETTING), 0},
  {UB_SYS_ACTION, UB_BUS_K_MUTATE, 0, UB_SYS_ACTION_BYTES, UB_SYS_ACTION_BYTES,
   UB_BUS_ROLE_BIT(UB_BUS_ROLE_DISPSRV) | UB_BUS_ROLE_BIT(UB_BUS_ROLE_SETTING), 0},
  {UB_STORE_OP_GET, UB_BUS_K_QUERY, 0, UB_STORE_GET_HDR, UB_BUS_QUERY_BODY_MAX,
   UB_BUS_ROLES_SUBTITLE_HOST | UB_BUS_ROLE_BIT(UB_BUS_ROLE_DISPSRV) | UB_BUS_ROLE_BIT(UB_BUS_ROLE_SETTING) | UB_BUS_ROLE_BIT(UB_BUS_ROLE_CTL), 0},
  /* the subtitle engine's producer of SUBMEM and ENCODINGS (either player): the user's sync save deferred in
   * its own family S1, the learned facts and the encoding choice family 0 */
  {UB_STORE_OP_COMMIT_SUBMEM, UB_BUS_K_MUTATE, UB_STORE_FAMILY_S1, UB_STORE_COMMIT_HDR, UB_BUS_MUTATE_BODY_MAX,
   UB_BUS_ROLES_SUBTITLE_HOST, UB_STORE_COMMIT_DEFER_MAX_MS},
  {UB_STORE_OP_STAGE_SUBMEM, UB_BUS_K_MUTATE, 0, UB_STORE_COMMIT_HDR, UB_BUS_MUTATE_BODY_MAX, UB_BUS_ROLES_SUBTITLE_HOST, 0},
  {UB_STORE_OP_STAGE_ENC, UB_BUS_K_MUTATE, 0, UB_STORE_COMMIT_HDR, UB_BUS_MUTATE_BODY_MAX, UB_BUS_ROLES_SUBTITLE_HOST, 0},
 };
 op_count = 0; style_owner = 0;
 for (unsigned i = 0; i < sizeof own / sizeof *own; i++) add_op(&own[i], 0);
 unsigned audio_count;
 const struct ub_bus_op *audio = ub_bus_audio_ops(&audio_count);
 for (unsigned i = 0; i < audio_count; i++) add_op(audio+i, 0);
 for (struct ub_module *const *mm = ub_modules; *mm; mm++) {
  struct ub_module *m = *mm;
  if (!m->bus) continue;
  for (unsigned i = 0; i < m->bus->op_count; i++) add_op(&m->bus->ops[i], m);
  if (m->bus->topic == UB_STYLE_TOPIC && m->bus->render && !style_owner) style_owner = m;
 }
 memset(topics, 0, sizeof topics);
 topics[UB_ENGAGE_TOPIC_RECEIPT].topic = UB_BUS_TOPIC_RECEIPT;
 topics[UB_ENGAGE_TOPIC_SYSTEM].topic = UB_SYS_TOPIC;
 topics[UB_ENGAGE_TOPIC_SYSTEM].roles = UB_BUS_ROLE_BIT(UB_BUS_ROLE_DISPSRV) | UB_BUS_ROLE_BIT(UB_BUS_ROLE_SETTING) | UB_BUS_ROLE_BIT(UB_BUS_ROLE_CTL) |
                                        UB_BUS_ROLE_BIT(UB_BUS_ROLE_SFTP);   /* SFTP: its READ_ONLY fact (subscribe only) */
 topics[UB_ENGAGE_TOPIC_SYSTEM].render = render;
 topics[UB_ENGAGE_TOPIC_STORE_STATE].topic = UB_STORE_TOPIC_STATE;
 topics[UB_ENGAGE_TOPIC_STORE_STATE].roles = UB_BUS_ROLE_BIT(UB_BUS_ROLE_DISPSRV) | UB_BUS_ROLE_BIT(UB_BUS_ROLE_SETTING) | UB_BUS_ROLE_BIT(UB_BUS_ROLE_CTL) |
                                             UB_BUS_ROLE_BIT(UB_BUS_ROLE_SFTP);
 topics[UB_ENGAGE_TOPIC_STORE_STATE].render = render;
 topics[UB_ENGAGE_TOPIC_STYLE].topic = UB_STYLE_TOPIC;
 /* the subtitle engine's controller (either player) reads the saved look for TEXT here */
 topics[UB_ENGAGE_TOPIC_STYLE].roles = UB_BUS_ROLE_BIT(UB_BUS_ROLE_DISPSRV) | UB_BUS_ROLES_SUBTITLE_HOST | UB_BUS_ROLE_BIT(UB_BUS_ROLE_CTL);
 topics[UB_ENGAGE_TOPIC_STYLE].render = render;
 topics[UB_ENGAGE_TOPIC_AUDIO].topic = UB_AUD_TOPIC;
 topics[UB_ENGAGE_TOPIC_AUDIO].roles = UB_AUD_TOPIC_ROLES;
 topics[UB_ENGAGE_TOPIC_AUDIO].render = render;
 topics[UB_ENGAGE_TOPIC_PROTECTED].topic = UB_SFTP_PROTECTED_TOPIC;
 topics[UB_ENGAGE_TOPIC_PROTECTED].roles = UB_AUD_PROT_TOPIC_ROLES;
 topics[UB_ENGAGE_TOPIC_PROTECTED].render = render;
}

/* ---- opening ------------------------------------------------------------------------------------ */
static int store_open(const struct ub_store_cfg *given) {
 struct ub_store_cfg c = *given;
 struct ub_store_state_hdr st;
 int raw = 0;
 if (store_state) return store_state > 0 ? 0 : -1;
 c.bus = &endpoint.server;                 /* the STATE topic; publishing before engage.sock serves reaches nobody */
 if (!c.now) c.now = clock_ms;
 for (unsigned i = 0; i < c.raw_firmware_count; i++) if (c.raw_firmwares[i] == c.firmware) raw = 1;
 if (ub_store_open(&store, &c)) {
  store_state = -1;
  ub_log("storage", UB_ALWAYS, "the USB stick store is unavailable (%s not ours with mode 0700): the stick is neither read nor written", UB_STORE_DIR);
  return -1;
 }
 store_state = 1;
 ub_am_init(&endpoint.audio.mem);   /* the audio memory overlay, before the store's first tick */
 if (ub_engage_domain(&endpoint.audio.mem.domain,audio_memory)) ub_log("audio", UB_ALWAYS, "audio memory unavailable");
 ub_log("storage", UB_ALWAYS, "USB stick store open: storage set %u, raw reads %s, writes %s", (unsigned)c.firmware, raw ? "on" : "off (mode r)",
        ub_store_write_enabled(&store) ? "on" : "off on this firmware (applied, not saved to USB)");
 ub_store_status(&store, &st);
 ub_log("storage", UB_ALWAYS, "store start: media %s, media_gen %u", media_name(st.media_state), (unsigned)st.media_gen);
 ring_log();
 return 0;
}
/* engage's own open: the player's storage set and the gates write_gate.h keys on it. The
 * player's one path; a host test reaches it with its own tool (ub_engage_test_open_running). */
static int store_open_running(const uint8_t *tool, uint32_t tool_size) {
 struct ub_store_cfg cfg;
 ub_store_engage_cfg(&cfg, ub_storage_set_running());
 if (tool) { cfg.tool = tool; cfg.tool_size = tool_size; }
 return store_open(&cfg);
}
static int server_open(void) {
 struct ub_bus_server_cfg cfg;
 if (serving) return 0;
 retry_at = clock_ms(0) + 1000u;
 tables();
 memset(&cfg, 0, sizeof cfg);
 cfg.service = UB_BUS_SVC_ENGAGE; cfg.role = UB_BUS_ROLE_ENGAGE; cfg.sessions_max = 16;
 cfg.ops = ops; cfg.op_count = op_count;
 cfg.topics = topics; cfg.topic_count = UB_ENGAGE_TOPIC_COUNT;
 cfg.dump = dump; cfg.now = clock_ms;
 if (ub_bus_server_open(&endpoint.server, &cfg)) {
  if (!failed_once) ub_log("core", UB_ALWAYS, "engage.sock is not served yet (bus directory or bind lock): tried again every second; Helper's menus wait");
  failed_once = 1;
  return -1;
 }
 serving = 1;
 ub_log("core", UB_ALWAYS, "engage.sock served (%u ops, %u topics)", op_count, (unsigned)UB_ENGAGE_TOPIC_COUNT);
 return 0;
}
/* The server first: the store publishes its STATE topic on it from ub_store_open on, and a server
 * is the owner thread's object from its first open, served or not (a failed open is tried again
 * from the wait; what is published before it serves reaches nobody). */
int ub_engage_bus_open(void) {
 static int sys_ready;
 int rc;
 if (!sys_ready) { ub_sys_init(); sys_ready = 1; }
 rc = server_open();
#ifndef UB_HOST_TEST
 if (!store_state) store_open_running(0, 0);
#endif
 return rc;
}
#ifdef UB_HOST_TEST
int ub_engage_test_open(const struct ub_store_cfg *cfg) {
 static int sys_ready;
 int rc;
 if (!sys_ready) { ub_sys_init(); sys_ready = 1; }
 rc = server_open();
 if (cfg) store_open(cfg);
 return rc;
}
int ub_engage_test_open_running(const uint8_t *tool, uint32_t tool_size) {
 int rc = ub_engage_test_open(0);
 if (!store_state) store_open_running(tool, tool_size);
 return rc;
}
void ub_engage_bus_close(void) {
 if (serving) ub_bus_server_close(&endpoint.server);
 memset(&endpoint.audio,0,sizeof endpoint.audio);
 memset(&endpoint.prot,0,sizeof endpoint.prot);
 if (store_state > 0) ub_store_close(&store);
 serving = 0; failed_once = 0; op_count = 0; store_state = 0; kicked_count = 0; unavailable_fence = 0;
 memset(domains, 0, sizeof domains);
 ring_cursor = 0; ring_hash = 0; ring_hashed = 0;
}
#endif

/* ---- the store, for engage's owners -------------------------------------------------------------- */
struct ub_store *ub_engage_store(void) { return store_state > 0 ? &store : 0; }
int ub_engage_submit(struct ub_store_job_spec *spec, struct ub_engage_job *job, uint32_t *id) {
 uint32_t local;
 if (store_state <= 0) return -1;
 spec->user = job;
 return ub_store_submit(&store, spec, id ? id : &local);
}
int ub_engage_domain(const struct ub_store_domain *d, void (*on_event)(void *, const struct ub_store_event *)) {
 if (!d || d->id >= UB_STORE_D_MAX || domains[d->id].d) return -1;
 if (store_state < 0) { domains[d->id].d = d; domains[d->id].on_event = on_event; return 0; }   /* settled by the fence below */
 if (store_state <= 0) return -1;
 if (ub_store_domain_add(&store, d)) return -1;
 domains[d->id].d = d; domains[d->id].on_event = on_event;
 return 0;
}
void ub_engage_changed(uint8_t domain, unsigned urgency) {
 if (store_state > 0) ub_store_changed(&store, domain, urgency);
 else if (store_state < 0 && domain < UB_STORE_D_MAX && domains[domain].d) unavailable_fence |= 1u << domain;
}
int ub_engage_write_enabled(void) { return store_state > 0 && ub_store_write_enabled(&store); }
void ub_engage_status(struct ub_store_state_hdr *out) {
 if (store_state > 0) ub_store_status(&store, out); else memset(out, 0, sizeof *out);
}
int ub_engage_in_store_event(void) { return in_store_event; }
void ub_engage_vitals(struct ub_engage_vitals *out) {
 struct ub_store_state_hdr st;
 struct ub_bus_watch w[UB_BUS_WATCH_MAX];
 unsigned n = serving ? ub_bus_server_watch(&endpoint.server, w, UB_BUS_WATCH_MAX) : 0;
 ub_engage_status(&st);
 out->media = store_state > 0 ? media_name(st.media_state) : "unavailable";
 out->media_gen = st.media_gen;
 out->sessions = n ? n - 1 : 0;                  /* the listening socket is the first entry */
}
#ifndef UB_KERNEL_NOTES
#define UB_KERNEL_NOTES "/sys/kernel/notes"
#endif
/* The kernel's GNU build id (type 3, name "GNU") as lowercase hex from its notes, as storage_set.c
 * reads it for the storage set; out "" when the blob is not exactly that. */
static void kernel_build_id(char out[UB_STORAGE_SET_ID_MAX]) {
 unsigned char notes[1024];
 size_t n = 0, off = 0, id = 0, id_len = 0;
 unsigned ids = 0;
 ssize_t got = 0;
 int fd = open(UB_KERNEL_NOTES, O_RDONLY | O_CLOEXEC | O_NOCTTY);
 out[0] = 0;
 if (fd < 0) return;
 while (n < sizeof notes && ((got = read(fd, notes + n, sizeof notes - n)) > 0 || (got < 0 && errno == EINTR))) if (got > 0) n += (size_t)got;
 close(fd);
 if (got < 0 || n == sizeof notes) return;
 while (off < n) {
  uint32_t namesz, descsz, type;
  size_t name, desc, next;
  if (n - off < 12) return;
  memcpy(&namesz, notes + off, 4); memcpy(&descsz, notes + off + 4, 4); memcpy(&type, notes + off + 8, 4);   /* little-endian on both */
  if (namesz > n || descsz > n) return;
  name = off + 12; desc = name + ((namesz + 3u) & ~3u); next = desc + ((descsz + 3u) & ~3u);
  if (next > n) return;
  if (type == 3 && namesz == 4 && !memcmp(notes + name, "GNU", 4)) { ids++; id = desc; id_len = descsz; }
  off = next;
 }
 if (ids != 1 || !id_len || id_len * 2 >= UB_STORAGE_SET_ID_MAX) return;
 for (size_t i = 0; i < id_len; i++) snprintf(out + 2 * i, 3, "%02x", notes[id + i]);
}
const char *ub_engage_firmware(void) {
 static const char *label;
 char id[UB_STORAGE_SET_ID_MAX];
 if (label) return label;
 label = "unknown";
 kernel_build_id(id);
 for (unsigned i = 0; id[0] && i < ub_storage_set_row_count; i++)
  if (!strcmp(ub_storage_set_rows[i].build_id, id)) { label = ub_storage_set_rows[i].label; break; }
 return label;
}
int ub_engage_gen_current(uint32_t gen) {
 struct ub_store_state_hdr st;
 if (!gen) return 0;
 ub_engage_status(&st);
 return st.media_gen == gen;
}

/* ---- handlers ----------------------------------------------------------------------------------- */
void ub_engage_kick(struct ub_module *m) {
 if (!m || !m->bus || !m->bus->pass) return;
 for (unsigned i = 0; i < kicked_count; i++) if (kicked[i] == m) return;
 if (kicked_count < MODULES_MAX) kicked[kicked_count++] = m;
}
void ub_engage_publish(uint16_t topic) { if (serving) ub_bus_publish(&endpoint.server, topic); }
int ub_engage_settle(const struct ub_bus_ref *ref, uint8_t outcome, int32_t result, int32_t detail, int32_t value) {
 return serving ? ub_bus_settle(&endpoint.server, ref, outcome, result, detail, value) : 0;
}

static void bus_event(const struct ub_bus_server_event *ev) {
 const struct ub_bus_op *op;
 if (ev->kind==UB_BUS_SEV_LANE) {
  struct audio_owner *a=&endpoint.audio;
  struct ub_ai_topic *t=&a->topic;
  if (a->lane.kind) { close(a->lane.lane.fd); a->lane.kind=0; }
  if (a->granted && ub_ai_is_pick(t->action) && t->state.pending==UB_AI_PICK &&
      t->h.pid==ev->peer.pid && t->h.birth==ev->peer.birth && ev->lane.pick==t->h.rev &&
      ev->lane.boot==t->h.boot && ev->lane.load==t->h.load && ev->lane.media==t->h.media &&
      ub_engage_gen_current(t->h.media)) {
   int i=decoder_slot(a);
   if (i<0) { a->lane=*ev; return; }   /* one of the two is still going */
   a->granted=0;
   pid_t child=ub_flac_start(ev->lane.fd,t->h.pid);
   if (child>0) {
    a->child[i].pid=child; a->child[i].source=t->h; a->child[i].stopping=0;
    ub_log_line("audio","decoder pid=%u rev=%u",(unsigned)child,t->h.rev);
   }
  } else close(ev->lane.fd);
  return;
 }
 if (ev->kind == UB_BUS_SEV_SESSION) {   /* SYSTEM and STYLE keep nothing per session (family 0) */
  struct audio_owner *a = &endpoint.audio;
  if (ev->end == UB_BUS_END_GONE && ev->peer.role == UB_BUS_ROLE_BDV &&
      ev->peer.pid == a->topic.h.pid && ev->peer.birth == a->topic.h.birth) {
   a->topic = (struct ub_ai_topic){.h={.boot=a->topic.h.boot,.media=a->topic.h.media}};
   audio_forget(a);
   a->ticket = a->submit = 0;
   audio_publish(a);
  }
  /* the end of the incarnation the mirror is bound to, whether or not it ever sent a REPORT */
  if (ev->end == UB_BUS_END_GONE && ev->peer.role == UB_BUS_ROLE_BDV && ub_prot_gone(&endpoint.prot.m, ev->peer.pid, ev->peer.birth))
   prot_publish();
  if (store_state > 0) ub_store_on_session(&store, ev->session, &ev->peer, ev->end);
  return;
 }
 if (ev->kind != UB_BUS_SEV_REQUEST) return;
 op = ub_bus_call_op(ev->call);
 for (unsigned k = 0; k < op_count; k++) {
  if (ops[k].op != op->op) continue;
  if (owner[k]) owner[k]->bus->request(owner[k], ev->call);
  else if (op->op == UB_AUD_PROTECTED) prot_request(ev->call);
  else if (UB_BUS_FAMILY(op->op) == UB_BUS_FAMILY_AUDIO) {
   if (audio_request(&endpoint.audio,ev->call)) ub_bus_done(ev->call,0,NULL,0);
   else ub_bus_refuse(ev->call,UB_BUS_E_CHANGED);
  }
  else if (UB_BUS_FAMILY(op->op) == UB_BUS_FAMILY_STORE) {   /* GET, the COMMIT and the STAGEs: the store's */
   if (store_state > 0) ub_store_on_request(&store, ev->call);
   else if (op->kind == UB_BUS_K_QUERY) ub_bus_busy(ev->call, 1000);
   else ub_bus_refuse(ev->call, UB_STORE_R_DOMAIN);   /* no store in this engage: never admitted, never applied */
  } else ub_sys_on_request(ev->call);
  return;
 }
}
static void store_event(const struct ub_store_event *ev) {
 in_store_event = 1;
 if (ev->kind == UB_STORE_EV_JOB_BETWEEN || ev->kind == UB_STORE_EV_JOB_DONE) {
  struct ub_engage_job *j = ev->u.job.user;
  if (j && j->on_event) j->on_event(j, ev);
  else if (ev->kind == UB_STORE_EV_JOB_BETWEEN) ub_store_continue(&store, ev->u.job.job_id, UB_STORE_CONT_DONE, 0, 0);
 } else if (ev->domain < UB_STORE_D_MAX && domains[ev->domain].on_event) domains[ev->domain].on_event(0, ev);
 in_store_event = 0;
}
/* Drain to quiescence: the store to zero, then the bus to zero, then the module passes a handler
 * asked for, again until a whole pass yields nothing. The SYSTEM topic is
 * published once per pass when it changed. */
static void drain(void) {
 for (;;) {
  struct ub_store_event sev;
  struct ub_bus_server_event bev;
  int any = 0;
  if (store_state > 0) while (ub_store_next(&store, &sev)) { any = 1; store_event(&sev); }
  while (unavailable_fence) {
   unsigned dom = 0;
   while (!(unavailable_fence & (1u << dom))) dom++;
   unavailable_fence &= ~(1u << dom);
   memset(&sev, 0, sizeof sev);
   sev.kind = UB_STORE_EV_DOMAIN_SETTLED; sev.domain = (uint8_t)dom;
   sev.u.settled.saved = UB_STORE_NOT_SAVED; sev.u.settled.reason = UB_STORE_W_NO_TOOL;
   store_event(&sev); any = 1;
  }
  if (audio_pass(&endpoint.audio)) any = 1;
  if (prot_pass()) any = 1;
  if (ub_sys_take_dirty() && serving) { ub_bus_publish(&endpoint.server, UB_SYS_TOPIC); any = 1; }
  if (serving) while (ub_bus_server_next(&endpoint.server, &bev)) { any = 1; bus_event(&bev); }
  while (kicked_count) {   /* the module passes, outside every handler */
   struct ub_module *m = kicked[--kicked_count];
   m->bus->pass(m);
   any = 1;
  }
  if (!any) break;
 }
 ring_log();
}

void ub_engage_idle(unsigned ms) {
 uint64_t end = clock_ms(0) + ms, now;
 do {
  struct ub_bus_watch w[UB_BUS_WATCH_MAX + 1];
  struct pollfd p[UB_BUS_WATCH_MAX + 1];
  unsigned n = 0, nb = 0;
  uint64_t wait;
  now = clock_ms(0);
  if (!serving && now >= retry_at) server_open();
  wait = now < end ? end - now : 0;
  if ((endpoint.audio.child[0].pid || endpoint.audio.child[1].pid) && wait>100) wait=100;
  if (!serving && retry_at > now && retry_at - now < wait) wait = retry_at - now;   /* wake for the next try */
  if (serving) {
   uint64_t due = ub_bus_server_deadline(&endpoint.server);
   nb = ub_bus_server_watch(&endpoint.server, w, UB_BUS_WATCH_MAX);
   if (due <= now) wait = 0; else if (due - now < wait) wait = due - now;
  }
  n = nb;
  if (store_state > 0) {
   uint64_t due = ub_store_deadline(&store);
   n += ub_store_watch(&store, w + nb, 1);
   if (due <= now) wait = 0; else if (due - now < wait) wait = due - now;
  }
  for (unsigned i = 0; i < n; i++) { p[i].fd = w[i].fd; p[i].events = w[i].events; p[i].revents = 0; }
  if (n) { if (poll(p, n, (int)wait) < 0) for (unsigned i = 0; i < n; i++) p[i].revents = 0; }
  else if (wait) ub_sleep_ms((unsigned)wait);
  for (unsigned i = 0; i < n; i++) {
   if (!p[i].revents) continue;
   if (i < nb) ub_bus_server_dispatch(&endpoint.server, p[i].fd, p[i].revents);
   else ub_store_dispatch(&store, p[i].fd, p[i].revents);
  }
  now = clock_ms(0);
  if (serving && ub_bus_server_deadline(&endpoint.server) <= now) ub_bus_server_tick(&endpoint.server);
  if (store_state > 0 && ub_store_deadline(&store) <= now) ub_store_tick(&store);
  drain();
  now = clock_ms(0);
 } while (now < end);
}
