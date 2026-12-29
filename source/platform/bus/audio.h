/* Shared, length-delimited audio bodies. A path is borrowed until the next pull. */
#ifndef UB_BUS_AUDIO_H
#define UB_BUS_AUDIO_H
#include "platform/bus/ops.h"
#include <string.h>

enum { UB_AI_PATH_MAX = 896 };
/* One action on SET and TOPIC, stated by the page or CTL, then by engage. FORGET (SET only): Off that also drops the
 * remembered settings. PICK may name a track and ignore its companion. CANCEL ends a pending choice. */
enum { UB_AI_NONE, UB_AI_PICK, UB_AI_OFF, UB_AI_FORGET, UB_AI_RECALL, UB_AI_CHOOSE, UB_AI_EDIT, UB_AI_CANCEL };
static inline int ub_ai_is_pick(unsigned action) { return action == UB_AI_PICK || (action >= UB_AI_RECALL && action <= UB_AI_EDIT); }
enum { UB_AI_UNKNOWN, UB_AI_DISC, UB_AI_EXTERNAL };
/* DEPARTED: the viewer's AUDIO key left the external track for a disc track. ENDED: the file ends
 * before the title's position. */
enum { UB_AI_OK, UB_AI_BUSY, UB_AI_FORMAT, UB_AI_LOST, UB_AI_STALLED, UB_AI_REFUSED, UB_AI_TRACK_LIMIT, UB_AI_SETTING,
       UB_AI_DEPARTED, UB_AI_ENDED, UB_AI_RESERVED_RECALL, UB_AI_SLOW };   /* SLOW: the film overtook this pick three times */
/* The active native route's own first-AU parse (E-AC-3 JOC, TrueHD substreams, DTS core or HD). */
/* Route bits; PCM: the route plays PCM (a native WAV or W64, or the decoder's), so settings need no question. */
/* AUTO_PCM: the choice is the original and Helper plays PCM, because the outputs do not take the original; with AUTO_FILE
 * because of this file here (its sync file's cuts, or a place the original cannot start from), whatever the outputs take. */
enum { UB_AI_OBJECTS = 1, UB_AI_OBJECTS_KNOWN = 2, UB_AI_DTS_HD = 4, UB_AI_PCM = 8, UB_AI_AUTO_PCM = 16, UB_AI_AUTO_FILE = 32,
       UB_AI_AUTO_TRACK = 128, /* with AUTO_FILE: this format needs PCM everywhere */
       UB_AI_FOLD = 64 };   /* PCM of this track, playing or chosen next, is Helper's own stereo: it has more channels than the outputs take */
struct ub_ai_scope {
 uint64_t boot, birth;
 uint32_t pid, load, media, rev;
 uint8_t disc[16], edition[16];
};
struct ub_ai_status {
 uint32_t active; /* external revision held through claim, START and gaps */
 uint8_t actual, pending, reason, reserved;
};
/* Last 12 bytes of the 24-byte options block, then the full sync map. The route is
 * supplied by the caller so the same encoding serves both lanes. */
struct ub_ai_edit { uint8_t v[12],map[514]; };
static inline unsigned ub_ai_mapsize(const struct ub_ai_edit *e) { return 2+8u*e->map[1]; }
static inline int ub_ai_valid(const uint8_t *v) {
 int32_t ms=(int32_t)ub_bus_get32(v);
 return ms>=-600000 && ms<=600000 && (int8_t)v[4]>=-24 && (int8_t)v[4]<=24 &&
        v[5]<=4 && v[6]<=1 && v[7]<=1 && !(v[8]&~4) && v[9]<=3 && !v[10] && !v[11];
}
static inline void ub_ai_options(uint8_t *b,uint32_t pick,uint64_t token,unsigned pcm,const struct ub_ai_edit *e) {
 ub_bus_put32(b,pick); ub_bus_put32(b+4,(uint32_t)token); ub_bus_put32(b+8,(uint32_t)(token>>32));
 memcpy(b+12,e->v,12); b[19]=pcm;
}
/* Primary video codes 1..3 stand for 24000/1001, 24 and 25.
 * A source of 4 explicitly overrides the companion with Same. */
static inline int ub_ai_rows(const struct ub_ai_edit *e) { return e->v[8]?0:e->map[1]; }
static inline uint32_t ub_ai_at(const struct ub_ai_edit *e,int i) {
 return ub_bus_get32(e->map+2+8*i);
}
static inline int32_t ub_ai_offset(const struct ub_ai_edit *e,int i) {
 return i<0?0:(int32_t)ub_bus_get32(e->map+6+8*i);
}
static inline int ub_ai_row_ok(const struct ub_ai_edit *e,int i) {
 int off=ub_ai_offset(e,i);
 if (off < -600000 || off>600000) return 0;
 if (!i) return 1;
 int gap=ub_ai_at(e,i-1)?ub_ai_offset(e,i-1)-ub_ai_offset(e,i-2):0;
 return ub_ai_at(e,i)>=(uint64_t)ub_ai_at(e,i-1)+1000+(gap>0?gap:0);
}
static inline int ub_ai_map_ok(const struct ub_ai_edit *e) {
 if (e->map[0]>3 || e->map[1]>64) return 0;
 for (int i=0;i<e->map[1];i++) if (!ub_ai_row_ok(e,i)) return 0;
 return 1;
}
static inline int64_t ub_ai_native_shift(const struct ub_ai_edit *e) {
 int offset=ub_ai_rows(e)==1 && !ub_ai_at(e,0)?ub_ai_offset(e,0):0;
 return 90LL*((int32_t)ub_bus_get32(e->v)+offset);
}
static inline unsigned ub_ai_source(const struct ub_ai_edit *e) {
 return e->v[5]?e->v[5]:(e->v[8]?0:e->map[0]);
}
static inline void ub_ai_ratio(const struct ub_ai_edit *e,int *num,int *den) {
 static const uint16_t n[3][3]={{1,1000,960},{1001,1,24},{1001,25,1}};
 unsigned src=ub_ai_source(e)-1,disc=e->v[9]-1;
 *num=src<3 && disc<3?n[disc][src]:1;
 *den=src<3 && disc<3?n[src][disc]:1;
}
static inline int ub_ai_adjust(struct ub_ai_edit *e,int native) {
 unsigned src=ub_ai_source(e),bad=0;
 if (native && (e->v[4] || e->v[6])) { e->v[4]=e->v[6]=0; bad=1; }
 if (src && src!=4 && (!e->v[9] || (native && e->v[5] && src!=e->v[9]))) {
  e->v[5]=4; e->v[6]=0; bad=1;
 }
 return bad;
}
/* The sync file in use needs PCM: cuts (more than one line, or a first one past the start), or made for another frame
 * rate than the disc's known one, unless the viewer set Film speed. A fixed offset alone plays in the original. */
static inline int ub_ai_sync_pcm(const struct ub_ai_edit *e) {
 return ub_ai_rows(e)>1 || (ub_ai_rows(e) && ub_ai_at(e,0)) ||
        (!e->v[8] && !e->v[5] && e->map[0] && e->v[9] && e->map[0]!=e->v[9]);
}
/* Titles in 56-byte track rows must be valid UTF-8 without ASCII control bytes. */
static inline int ub_ai_title(const uint8_t *p,size_t n) {
 for (size_t i=0;i<n;) {
  unsigned c=p[i++];
  if (c<32 || c==127 || (c>=128 && c<194) || c>244) return 0;
  if (c<128) continue;
  unsigned k=c<224?1:c<240?2:3;
  if (n-i<k || (c==224 && p[i]<160) || (c==237 && p[i]>=160) ||
      (c==240 && p[i]<144) || (c==244 && p[i]>=144)) return 0;
  while (k--) if ((p[i++]&192)!=128) return 0;
 }
 return 1;
}
struct ub_ai_tracks { uint8_t n,row[16][56]; };
static inline uint64_t ub_ai_token(const uint8_t *t) {
 return ub_bus_get32(t) | ((uint64_t)ub_bus_get32(t+4)<<32);
}
static inline int ub_ai_tracks_valid(const struct ub_ai_tracks *list) {
 if (list->n>16) return 0;
 for (unsigned j=0;j<list->n;j++) {
  const uint8_t *t=list->row[j];
  if (!ub_ai_token(t) || t[8]>16 || t[10]>15 || t[14]>37 || !ub_ai_title(t+15,t[14])) return 0;
  for (unsigned k=11;k<=13;k++) if (t[k]<'a' || t[k]>'z') return 0;
  for (unsigned k=15+t[14];k<52;k++) if (t[k]) return 0;
  for (unsigned k=0;k<j;k++) if (!memcmp(t,list->row[k],8)) return 0;
 }
 return 1;
}
/* The disc's newest remembered file while off: never the live choice's fields. */
struct ub_ai_view {
 uint64_t size,token; const uint8_t *path; uint16_t length; uint8_t pcm,route,multi,track[56]; struct ub_ai_edit edit;
};
struct ub_ai_topic {
 struct ub_ai_scope h;
 struct ub_ai_status state;
 uint8_t action, volume[32], digest[32];
 uint8_t pcm,disc_rate,route,saved; /* saved: the current revision's memory change is durable */
 uint8_t objects,remembered;       /* route bits; the topic names the disc's newest remembered file */
 uint8_t reset,choosing;           /* settings reset on this revision, worker is waiting for CHOOSE/CANCEL */
 struct { const uint8_t *path; uint16_t length; uint64_t size,token; uint8_t pcm; } failed; /* bad companion */
 uint8_t again;      /* again (REPORT): the outputs now call for the other form of the playing original */
 uint8_t film;                     /* the pending change waits only for the film to run: 1 it is paused, 2 it is off normal speed */
 /* scan: percent of the file's own index up to the film's place, 0: nothing waits for it. keep: while a pick is pending, a
  * track of ours plays before it and goes on until the pick is ready or needs the decoder (over the disc: 0); after it, the
  * pick ended and that track goes on. */
 uint8_t usb_lost;                /* TOPIC only: this LOST was an interrupted attachment */
 uint8_t scan,keep,channels;       /* channels: the playing output count, 0 unknown */
 uint16_t error_line;
 struct ub_ai_edit edit;
 uint32_t pick;
 uint64_t token;
 struct ub_ai_tracks tracks;
 struct ub_ai_view view;
 uint64_t size;
 const uint8_t *path;
 uint16_t length;
};

/* The original is the choice, and only the place it was asked from makes PCM play. Choosing the original once more, from
 * another place, is then a new question. */
static inline int ub_ai_auto_place(const struct ub_ai_topic *t) {
 return !t->pcm && (t->objects&(UB_AI_AUTO_FILE|UB_AI_AUTO_TRACK))==UB_AI_AUTO_FILE && !ub_ai_sync_pcm(&t->edit);
}

/* The one table of suffixes Helper plays. decode: the decoder child (cinema: a container that may also pass
 * a cinema stream through); coding: a native coded family needing both installation receipts, DD+ too;
 * plain: native PCM (1) or AC-3 (2) without them; raw: the child's raw grammar (1 ADTS, 2 LOAS, 3 MPEG audio). */
struct ub_ai_kind { char ext[7]; uint8_t decode, cinema, coding, plain, raw; };
static inline const struct ub_ai_kind *ub_ai_kind(const void *path, unsigned n) {
 static const struct ub_ai_kind kinds[] = {
  {"eac3",0,0,0x84,0,0}, {"ec3",0,0,0x84,0,0}, {"thd",0,0,0x83,0,0}, {"dts",0,0,0x82,0,0},
  {"truehd",0,0,0x83,0,0}, {"dtshd",0,0,0x82,0,0}, {"dtsma",0,0,0x82,0,0}, {"dtshr",0,0,0x82,0,0},
  {"wav",0,0,0,1,0}, {"w64",0,0,0,1,0}, {"ac3",0,0,0,2,0},
  {"flac",1,0,0,0,0}, {"mp3",1,0,0,0,3}, {"mp2",1,0,0,0,3}, {"mpa",1,0,0,0,3}, {"aac",1,0,0,0,1}, {"loas",1,0,0,0,2},
  {"latm",1,0,0,0,2}, {"ogg",1,0,0,0,0}, {"oga",1,0,0,0,0}, {"opus",1,0,0,0,0}, {"mka",1,1,0,0,0},
  {"mkv",1,1,0,0,0}, {"webm",1,1,0,0,0}, {"mp4",1,1,0,0,0}, {"m4a",1,1,0,0,0}, {"m4b",1,1,0,0,0}, {"mov",1,1,0,0,0},
  {"aif",1,0,0,0,0}, {"aiff",1,0,0,0,0},
 };
 const uint8_t *p = path;
 for (unsigned i = 0; i < sizeof kinds/sizeof *kinds; i++) {
  unsigned k = (unsigned)strlen(kinds[i].ext), j = 0;
  if (n <= k+1 || p[n-k-1] != '.') continue;
  for (; j < k; j++) {
   unsigned c = p[n-k+j];
   if (c - 'A' < 26u) c |= 32;   /* letters fold; digits match exactly */
   if (c != (unsigned char)kinds[i].ext[j]) break;
  }
  if (j == k) return &kinds[i];
 }
 return 0;
}
/* An elementary Dolby or DTS file: coded frames without a container, never a WAV or W64. */
static inline int ub_ai_elementary(const void *path,unsigned n) {
 const struct ub_ai_kind *k = ub_ai_kind(path,n);
 return k && (k->coding || k->plain==2);
}
/* A file whose first frame says how long all of them last: Helper finds the film's place in it before any decoder. */
static inline int ub_ai_scanned(const void *path,unsigned n) {
 const struct ub_ai_kind *k = ub_ai_kind(path,n);
 return k && (k->coding || k->plain==2 || k->raw==1 || k->raw==3);
}
static inline int ub_ai_decode(const void *path,unsigned n) { const struct ub_ai_kind *k = ub_ai_kind(path,n); return k && k->decode; }
static inline unsigned ub_ai_filter_coding(const void *path, unsigned n) {
 const struct ub_ai_kind *k = ub_ai_kind(path,n);
 return k ? k->coding : 0;
}

static inline int ub_ai_same_load(const struct ub_ai_scope *a, const struct ub_ai_scope *b) {
 return a->boot == b->boot && a->pid == b->pid && a->birth == b->birth &&
        a->load == b->load && !memcmp(a->disc,b->disc,16) && !memcmp(a->edition,b->edition,16);
}

/* The current revision's own file sounds. active alone says only that it is held. */
static inline int ub_ai_plays(const struct ub_ai_topic *t) { return t->h.rev && t->state.actual==UB_AI_EXTERNAL && t->state.active==t->h.rev; }

/* SET and REPORT are mutations. The AUD snapshot combines their fields,
 * adding the pinned volume and head digest only on a verified PICK. */
static inline int ub_ai_body(struct ub_ai_topic *t, unsigned op, uint8_t *out,
                             const uint8_t *in, unsigned n) {
 unsigned i = 0;
 struct ub_ai_scope *h = &t->h;
 if (op != UB_AUD_SET && op != UB_AUD_REPORT && op != UB_AUD_TOPIC) return 0;
 if (!out && !in) return 0;
 if (!out) *t = (struct ub_ai_topic){0};
 if (n < (op == UB_AUD_SET ? 65u : op == UB_AUD_REPORT ? 72u : 73u)) return 0;
#define U32(x) do { if (out) ub_bus_put32(out+i,x); else (x)=ub_bus_get32(in+i); i+=4; } while (0)
#define U64(x) do { if (out) { ub_bus_put32(out+i,(uint32_t)(x)); ub_bus_put32(out+i+4,(uint32_t)((x)>>32)); } \
                    else { (x)=ub_bus_get32(in+i) | ((uint64_t)ub_bus_get32(in+i+4)<<32); } i+=8; } while (0)
#define BYTE(x) do { if (out) out[i]=(x); else (x)=in[i]; i++; } while (0)
#define FIELD(x) do { if (out) memcpy(out+i,x,sizeof(x)); else memcpy(x,in+i,sizeof(x)); i+=sizeof(x); } while (0)
 U64(h->boot); U64(h->birth); U32(h->pid); U32(h->load); U32(h->media); U32(h->rev);
 FIELD(h->disc); FIELD(h->edition);
 if (op != UB_AUD_SET) {
  BYTE(t->state.actual); BYTE(t->state.pending); BYTE(t->state.reason); BYTE(t->state.reserved);
  U32(t->state.active);
  if (t->state.actual > UB_AI_EXTERNAL || t->state.pending > UB_AI_OFF ||
      t->state.reason == UB_AI_RESERVED_RECALL || t->state.reason > UB_AI_SLOW || t->state.reserved ||
      (t->state.actual == UB_AI_EXTERNAL && !t->state.active) || (t->state.actual == UB_AI_DISC && t->state.active)) return 0;
  if (n-i<16u+(op==UB_AUD_TOPIC) || t->reset>1 || t->view.multi>1) return 0;
  unsigned failed=t->failed.length && t->error_line;   /* a pick the companion's error line refused */
  for (unsigned j=0;j<16;j++) {
   uint8_t v=!j?(uint8_t)(t->again|t->film<<1):j==1?t->scan:j==2?t->keep:j==3?t->channels:j==4?t->disc_rate:j==5?t->route:j==6?(uint8_t)t->error_line:
             j==7?t->error_line>>8:j==8?t->tracks.n:j==9?t->saved:j==10?t->objects:j==11?t->remembered:j==12?t->usb_lost:
             j==14?t->reset|((t->remembered && t->view.multi)<<1)|(failed<<2):
             j==15?t->choosing && t->state.pending==UB_AI_PICK:0;   /* a wait for a choice is a pending pick's */
   BYTE(v);
   if (!j && t->again<=1 && v<=5 && (op==UB_AUD_REPORT || !(v&1))) { t->again=v&1; t->film=v>>1; }
   else if (j==1 && v<=99) t->scan=v;
   else if (j==2 && v<=1) t->keep=v;
   else if (j==3 && v<=8) t->channels=v;
   else if (j==4 && v<=3) t->disc_rate=v;
   else if (j==5 && v<=2) t->route=v;
   else if (j==6 && !out) t->error_line=v;
   else if (j==7 && !out) t->error_line|=(uint16_t)v<<8;
   else if (j==6 || j==7) continue;
   else if (j==8) t->tracks.n=v;
   else if (j==9 && v<=1 && op==UB_AUD_TOPIC) t->saved=v;
   else if (j==10 && (!(v&UB_AI_AUTO_TRACK) || (v&UB_AI_AUTO_FILE)) && (v&(UB_AI_AUTO_PCM|UB_AI_AUTO_FILE))!=UB_AI_AUTO_FILE) t->objects=v;
   else if (j==11 && v<=1 && op==UB_AUD_TOPIC) t->remembered=v;
   else if (j==12 && v==1 && op==UB_AUD_TOPIC && t->state.reason==UB_AI_LOST) t->usb_lost=1;
   else if (j==14 && op==UB_AUD_TOPIC && v<=7) {
    if ((v&2) && !t->remembered) return 0;
    if (!out) { t->reset=v&1; t->view.multi=(v>>1)&1; failed=v>>2; }
   }
   else if (j==15 && v<=1 && (!v || t->state.pending==UB_AI_PICK)) t->choosing=v;
   else if (v) return 0;
  }
  unsigned count=t->tracks.n*56u;
  if (t->tracks.n>16 || n-i<count+(op==UB_AUD_TOPIC)) return 0;
  if (out) memcpy(out+i,t->tracks.row,count);
  else memcpy(t->tracks.row,in+i,count);
  if (!ub_ai_tracks_valid(&t->tracks)) return 0;
  i+=count;
  /* The failed file can coexist with a different remembered choice. */
  if (failed) {
   if (n-i<20 || !h->media || !t->error_line) return 0;
   U64(t->failed.size); U64(t->failed.token); BYTE(t->failed.pcm);
   if (out) ub_bus_put16(out+i,t->failed.length); else t->failed.length=ub_bus_get16(in+i);
   i+=2;
   unsigned len=t->failed.length;
   if (!t->failed.size || t->failed.pcm>1 || !len || len>UB_AI_PATH_MAX || n-i<=len || (out && !t->failed.path)) return 0;
   if (out) memcpy(out+i,t->failed.path,len); else t->failed.path=in+i;
   i+=len;
  }
 }
 if (op != UB_AUD_REPORT) {
  BYTE(t->action);
  unsigned top = UB_AI_FORGET;
  top = UB_AI_CANCEL;
  if (t->action > top || (op == UB_AUD_SET ? !t->action : t->action == UB_AI_FORGET)) return 0;
  /* full: options, size and path. A SET CHOOSE or EDIT carries options only (the topic's revision pins the file);
   * a SET RECALL nothing. */
  int full = op == UB_AUD_SET ? t->action == UB_AI_PICK : ub_ai_is_pick(t->action)
      || (!t->action && (out ? h->media && t->path && t->length &&
          (t->remembered ? !t->state.pending : t->state.pending==UB_AI_PICK || (h->rev && t->state.active==h->rev))
          : i<n));
  int options = full;
  options |= op == UB_AUD_SET && (t->action == UB_AI_CHOOSE || t->action == UB_AI_EDIT);
  if (options) {
   if (full && n-i < (op == UB_AUD_TOPIC ? 73u : 9u)) return 0;
   /* A choice repeats the pinned pick with a listed token. */
   if (n-i < (op==UB_AUD_TOPIC ? 99u : full ? 35u : 24u)) return 0;
   if (out) ub_ai_options(out+i,t->pick,t->token,t->pcm,&t->edit);
   else {
    t->pick=ub_bus_get32(in+i); t->token=ub_ai_token(in+i+4);
    memcpy(t->edit.v,in+i+12,12); t->pcm=t->edit.v[7];
   }
   const uint8_t *v=out?out+i+12:in+i+12;
   /* Ignore must be available before admission of a malformed companion. */
   if (!ub_ai_valid(v) || (op==UB_AUD_SET && t->action==UB_AI_PICK && (memcmp(v,(uint8_t[7]){0},7) || v[9]))) return 0;
   i+=24;
   if (!full) goto done;
   U64(t->size);
   if (op == UB_AUD_TOPIC) { FIELD(t->volume); FIELD(t->digest); }
   if (out) ub_bus_put16(out+i,t->length);
   else t->length=ub_bus_get16(in+i);
   i+=2;
   unsigned len = out ? t->length : n-i;
   len=t->length;
   if (!t->size || !h->media || !len || len > UB_AI_PATH_MAX || len > n-i) return 0;
   if (out && !t->path) return 0;
   if (out) memcpy(out+i,t->path,len);
   else { t->path=in+i; t->length=(uint16_t)len; }
   i += len;
   if (op==UB_AUD_TOPIC) {
    if (n-i<2) return 0;
    unsigned m=out?ub_ai_mapsize(&t->edit):2+8u*in[i+1];
    if (m>sizeof t->edit.map || n-i<m) return 0;
    if (out) memcpy(out+i,t->edit.map,m);
    else memcpy(t->edit.map,in+i,m);
    if (!ub_ai_map_ok(&t->edit)) return 0;
    i+=m;
   }
  }
 }
done:
#undef U32
#undef U64
#undef FIELD
#undef BYTE
 /* Without a live choice the path block carries the remembered view (the owner encodes it from
  * view); a reader keeps it apart from the live choice the same way. */
 if (!out && i == n && op == UB_AUD_TOPIC && t->remembered && t->path && !t->state.active && !t->action) {
  if (t->tracks.n>1 || (t->tracks.n && ub_ai_token(t->tracks.row[0])!=t->token)) return 0;
  t->view = (struct ub_ai_view){.size=t->size,.path=t->path,.length=t->length,.pcm=t->pcm,.edit=t->edit,
                                .token=t->token,.route=t->route,.multi=t->view.multi};
  if (t->tracks.n) memcpy(t->view.track,t->tracks.row[0],56);
  t->route=t->tracks.n=0;
  t->size = t->pick = 0; t->token = 0; t->path = NULL; t->length = 0; t->pcm = 0;
  memset(&t->edit,0,sizeof t->edit);
 }
 return out || i == n ? (int)i : 0;
}
#endif
