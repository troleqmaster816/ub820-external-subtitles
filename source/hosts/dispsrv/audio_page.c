/* External Audio in OPTIONS, on the display thread. The engine owns playback and every fact
 * shown here (platform/bus/audio.h); the page owns its focus, its drafts and one SET until that
 * SET's bus outcome. Callbacks record; the tick and the keys draw. A track question for the
 * page's own pick can arrive after the page went away or before the SET's answer: ea_choose is
 * the one place that answers it. */
#include <stdio.h>
#include <string.h>
#include "hosts/dispsrv/dispsrv_internal.h"
#include "features/subtitles/ui/sub_link.h"
#include "platform/ui/ctk_text.h"
#include "platform/os/payload_time.h"

#define EA_PNG "/usr/dtvrec/pixmaps/apl_dispsrv/png/"
#define EA m.audio
#define AUD EA.state
#define VALUE_X 352
#define VALUE_W 264
#define VALUE_H 26
#define NAME_W 330
enum { EA_FILES, EA_NOW };
enum { EA_NONE, EA_CHOOSE, EA_TRACK, EA_PCM, EA_FORGET, EA_LIST };
enum { R_FILE, R_TRACK, R_SYNC, R_LEVEL, R_OUTPUT, R_SPEED, R_PITCH, R_MAP, R_FORGET, R_N };
enum { BAR_SYNC = 1, BAR_LEVEL };

/* What the NOW card shows: the live choice, a pick its .sync refused, the remembered one while
 * off, or the page's own pick before engage names it. Each field is the engine's, never derived. */
struct card {
 const char *path; uint64_t size, token; const uint8_t *track; const uint8_t *v;
 unsigned pcm, route, multi, live, failed, number, map;
};

static void ea_noticed(const struct ub_ai_topic *now);
static int ea_entered(void){return m.active && m.kind==PAGE_AUDIO && !m.preview && owner_alive();}
static int ea_same(const struct ub_ai_scope *h){
 return EA.known && ub_ai_same_load(h,&AUD.h) && h->media==AUD.h.media;
}
int audio_ui_offer(void *ctx){
 unsigned kind=*field(ctx,0x33f8);
 /* 10, 11: the BD family (0x1877c4's content kind, 1.82 and 1.85). A load exists only for a
  * playlist Helper composed. Stereoscopic playlists are excluded. */
 return EA.known && AUD.h.load && (kind==10 || kind==11) && sub_link_up();
}
static const uint8_t *ea_copy(char *buf,const uint8_t *p,unsigned n){
 if(n)memcpy(buf,p,n);
 buf[n]=0;return n?(const uint8_t *)buf:NULL;
}
void audio_ui_topic(const uint8_t *body,uint16_t n){
 struct ub_ai_topic next;
 EA.dirty=1;
 if(!body || !ub_ai_body(&next,UB_AUD_TOPIC,NULL,body,n)){EA.known=0;EA.listed=0;return;}
 if(!ea_same(&next.h) || next.h.rev!=AUD.h.rev){
  EA.error=NULL;
  if((EA.bar || EA.dialog) && (!ea_same(&next.h) || next.action!=UB_AI_EDIT ||
      !next.path || !AUD.path || next.length!=AUD.length || memcmp(next.path,AUD.path,next.length) ||
      next.size!=AUD.size || next.token!=AUD.token))EA.obsolete=1;
 }
 if(!ea_same(&next.h))EA.listed=0;
 ea_noticed(&next);
 next.path=ea_copy(EA.path,next.path,next.length);
 next.view.path=ea_copy(EA.memory,next.view.path,next.view.length);
 next.failed.path=ea_copy(EA.failed,next.failed.path,next.failed.length);
 AUD=next;EA.known=1;
}
void audio_ui_answer(uint32_t ticket,uint8_t state){
 if(!ticket || ticket!=EA.ticket || state==UB_BUS_M_QUEUED || state==UB_BUS_M_SENT ||
    state==UB_BUS_M_UNKNOWN || state==UB_BUS_M_DEFERRED)return;
 EA.ticket=0;EA.dirty=1;
 if(state==UB_BUS_M_DONE){
  /* An admitted SET raises the revision exactly once (engage_bus.c audio_request). Only this
   * acknowledged request owns its question, even when another caller picked the same file. */
  if(EA.action==UB_AI_PICK || EA.action==UB_AI_RECALL){EA.own=EA.sent;EA.own.rev++;EA.go_now=1;EA.cancelled=0;}
  else if(EA.action==UB_AI_CHOOSE || EA.action==UB_AI_CANCEL ||
           (EA.action==UB_AI_OFF && ub_ai_same_load(&EA.own,&EA.sent) && EA.own.rev==EA.sent.rev))EA.own.load=0;
  else if(EA.action==UB_AI_EDIT && EA.fixing){EA.fixed=EA.sent;EA.fixed.rev++;}
 }else if(ea_same(&EA.sent) && AUD.h.rev==EA.sent.rev)EA.error="Not possible right now.";
}
static int ea_send(struct ub_ai_topic *q){
 uint8_t body[UB_BUS_MUTATE_BODY_MAX];
 if(EA.ticket)return 0;
 if(!EA.known || !AUD.h.load || !hl.ready){EA.error="Not possible right now.";return 0;}
 q->h=AUD.h;
 int n=ub_ai_body(q,UB_AUD_SET,body,NULL,sizeof body);
 EA.action=q->action;EA.sent=q->h;EA.error=NULL;
 if(q->action==UB_AI_PICK || q->action==UB_AI_RECALL)EA.leave=0;
 if(n && !helper_link_mutate(&hl,UB_AUD_SET,body,n,0,&EA.ticket))return 1;
 EA.ticket=0;EA.error="Busy. Try again.";return 0;
}
static int ea_pick(const char *rel,uint64_t size,uint64_t token,unsigned pcm,unsigned ignore){
 struct ub_ai_topic q={.action=UB_AI_PICK,.size=size,.token=token,.pcm=pcm,.path=(const uint8_t *)rel,.length=(uint16_t)strlen(rel)};
 q.edit.v[8]=ignore;
 return ea_send(&q);
}
/* ---- the catalogue (bdplay's one listing, audio ops) ---- */
static void ea_list(int flat,const char *path){
 EA.flat=flat;EA.listed=0;EA.error=NULL;EA.list_error[0]=0;m.first=m.selected=0;
 if(!EA.known || !AUD.h.load || !AUD.h.media || !sub_link_up())return;
 EA.listing=AUD.h;EA.epoch=sub_link_status()->play_gen;EA.server=sub_link_server();
 if(sub_link_audio_list(flat,path)){EA.error="Cannot read the USB stick.";EA.listed=3;}
 else EA.listed=1;
}
static const struct ub_sub_cat *ea_files(const struct ub_item **rows){
 if(EA.listed!=2 || !ea_same(&EA.listing) || EA.server!=sub_link_server() ||
    !sub_link_up() || EA.epoch!=sub_link_status()->play_gen)return NULL;
 const struct ub_sub_cat *c=sub_link_audio(rows);
 return c && c->rev==EA.revision && (c->result==UB_OK || c->result==UB_LIMIT)?c:NULL;
}
/* ---- texts: each from one engine field ---- */
static const char *ea_leaf(const char *p){const char *l=strrchr(p,'/');return l?l+1:p;}
static const char *ea_codec(unsigned id){
 static const char *const names[]={"","FLAC","AAC","AAC","MP3","MP2","Opus","Vorbis","ALAC","AC-3","DD+","DTS","TrueHD"};
 return id<13?names[id]:id<17?"PCM":"";
}
/* A native elementary file names its format by its suffix (the engine's one table). */
static unsigned ea_family(const char *path){
 const struct ub_ai_kind *k=ub_ai_kind(path,(unsigned)strlen(path));
 if(!k || k->decode)return 0;
 return k->coding==0x84?10:k->coding==0x83?12:k->coding==0x82?11:!strcmp(k->ext,"ac3")?9:13;
}
static const char *ea_language(const uint8_t *code){
 static const char table[][2][11]={{"eng","English"},{"pol","Polish"},{"ger","German"},{"deu","German"},
  {"fre","French"},{"fra","French"},{"spa","Spanish"},{"ita","Italian"},{"por","Portuguese"},{"rus","Russian"},
  {"ukr","Ukrainian"},{"cze","Czech"},{"ces","Czech"},{"slo","Slovak"},{"slk","Slovak"},{"hun","Hungarian"},
  {"dut","Dutch"},{"nld","Dutch"},{"swe","Swedish"},{"nor","Norwegian"},{"dan","Danish"},{"fin","Finnish"},
  {"jpn","Japanese"},{"kor","Korean"},{"chi","Chinese"},{"zho","Chinese"},{"tur","Turkish"},{"gre","Greek"},
  {"ell","Greek"},{"heb","Hebrew"},{"ara","Arabic"},{"hin","Hindi"},{"tha","Thai"},{"rum","Romanian"},
  {"ron","Romanian"},{"bul","Bulgarian"},{"hrv","Croatian"},{"srp","Serbian"},{"lit","Lithuanian"},
  {"lav","Latvian"},{"est","Estonian"},{"slv","Slovenian"},{"und",""},{"mul",""},{"zxx",""}};
 static char raw[4];
 for(unsigned i=0;i<sizeof table/sizeof *table;i++)if(!memcmp(code,table[i][0],3))return table[i][1];
 memcpy(raw,code,3);raw[3]=0;return raw;
}
/* number · language · title or role · codec · channels; parts the row does not carry are left out
 * (a raw untagged stream: number and codec; never a guessed layout) */
static void ea_track(char *out,unsigned cap,unsigned num,const uint8_t *t){
 char title[38]={0},part[5][48];unsigned n=0,at=0;
 memcpy(title,t+15,t[14]);
 if(num)snprintf(part[n++],48,"%u",num);
 const char *lang=ea_language(t+11),*role=*title?title:t[10]&2?"Commentary":t[10]&4?"Audio description":t[10]&8?"Dub":"";
 if(*lang)snprintf(part[n++],48,"%s",lang);
 if(*role)snprintf(part[n++],48,"%s",role);
 if(*ea_codec(t[8]))snprintf(part[n++],48,"%s",ea_codec(t[8]));
 if(t[9])snprintf(part[n++],48,"%u channel%s",t[9],t[9]==1?"":"s");
 out[0]=0;
 for(unsigned i=0;i<n && at<cap;i++)at+=(unsigned)snprintf(out+at,cap-at,"%s%s",i?" \xc2\xb7 ":"",part[i]);
}
static void ea_sync_text(int32_t ms,char *o,unsigned n){
 int32_t a=ms<0?-ms:ms;
 if(!ms){snprintf(o,n,"As in file");return;}
 if(a<1000){snprintf(o,n,"%d ms %s",(int)a,ms>0?"later":"earlier");return;}
 /* whole seconds without a division helper: exact for |ms| < 2^32 (the payload imports none) */
 uint32_t sec=(uint32_t)(((uint64_t)(uint32_t)a*274877907u)>>38),rest=(uint32_t)a-sec*1000u;
 char s[24];snprintf(s,sizeof s,"%u.%03u",sec,rest);
 size_t l=strlen(s);while(s[l-1]=='0')s[--l]=0;if(s[l-1]=='.')s[--l]=0;
 snprintf(o,n,"%s s %s",s,ms>0?"later":"earlier");
}
static void ea_level_text(int hd,char *o,unsigned n){
 int a=hd<0?-hd:hd;
 if(!hd)snprintf(o,n,"0 dB");else snprintf(o,n,"%c%d.%d dB",hd>0?'+':'-',a>>1,a&1?5:0);
}
static const char *const ea_rates[]={"","23.976","24","25"};
/* ---- the card ---- */
static const uint8_t *ea_row_of(uint64_t token,unsigned *num){
 for(unsigned i=0;i<AUD.tracks.n;i++)if(ub_ai_token(AUD.tracks.row[i])==token){*num=i+1;return AUD.tracks.row[i];}
 if(AUD.tracks.n==1){*num=1;return AUD.tracks.row[0];}
 return NULL;
}
static int ea_card(struct card *c){
 static const uint8_t none[12];
 memset(c,0,sizeof *c);c->v=none;
 if(AUD.path && !AUD.failed.path){
  c->path=(const char *)AUD.path;c->size=AUD.size;c->token=AUD.token;c->pcm=AUD.pcm;c->route=AUD.route;
  c->v=AUD.edit.v;c->live=1;c->multi=AUD.tracks.n>1;c->track=ea_row_of(AUD.token,&c->number);
  c->map=AUD.edit.map[0] || AUD.edit.map[1] || AUD.error_line || AUD.edit.v[8];
 }else if(AUD.failed.path){
  c->path=(const char *)AUD.failed.path;c->size=AUD.failed.size;c->token=AUD.failed.token;c->pcm=AUD.failed.pcm;
  c->failed=c->map=1;
 }else if(AUD.remembered && AUD.view.path){
  c->path=(const char *)AUD.view.path;c->size=AUD.view.size;c->token=AUD.view.token;c->pcm=AUD.view.pcm;
  c->route=AUD.view.route;c->v=AUD.view.edit.v;c->multi=AUD.view.multi;c->map=AUD.view.edit.v[8];
  c->track=ub_ai_token(AUD.view.track)?AUD.view.track:NULL;
 }else return 0;
 return 1;
}
/* What plays out: PCM on the PCM route or for a decoded format; else the original format. */
static unsigned ea_card_family(const struct card *c){return c->track?c->track[8]:ea_family(c->path);}
static int ea_coded(const struct card *c){unsigned f=ea_card_family(c);return f>=9 && f<=12;}
/* A native route that already plays PCM (engage's fact: WAV, W64): its settings go through the decoder unasked. */
static int ea_pcm_route(const struct card *c){return c->live && c->route==2 && (AUD.objects&UB_AI_PCM);}
/* PCM (auto): the choice is the original, and Helper plays PCM because the outputs or this file need it. */
static int ea_sink(const struct card *c){return c->live && !c->pcm && (AUD.objects&UB_AI_AUTO_PCM);}
static int ea_pcm_out(const struct card *c){return c->route?c->route==1 || ea_pcm_route(c):c->pcm || !ea_coded(c);}
static void ea_output(const struct card *c,int pcm,int automatic,char *o,unsigned n){
 const char *codec=pcm?"":ea_codec(ea_card_family(c));
 unsigned at=(unsigned)snprintf(o,n,"%s%s%s",automatic?"PCM (auto)":pcm?"PCM":"Original",*codec?" \xc2\xb7 ":"",codec);
 unsigned ch=c->track?c->track[9]:0;
 if(c->live && pcm==ea_pcm_out(c) && (pcm || !c->track))ch=AUD.channels;
 else if(c->live && pcm && (AUD.objects&UB_AI_FOLD))ch=2;
 else if(c->live && pcm && !c->track)ch=AUD.channels;
 if(ch && at<n)snprintf(o+at,n-at," \xc2\xb7 %u channel%s",ch,ch==1?"":"s");
}
/* A container whose track, route and PCM choice are not stated yet: Original or PCM is unknown. */
static int ea_output_unknown(const struct card *c){
 const struct ub_ai_kind *k=ub_ai_kind(c->path,(unsigned)strlen(c->path));
 return !c->track && !c->route && !c->pcm && k && k->cinema;
}
static unsigned ea_source(const struct card *c){
 unsigned s=c->v[5]?c->v[5]:c->live && !c->v[8]?AUD.edit.map[0]:0;
 return s==4 || s==AUD.disc_rate?0:s;
}
static int ea_rows(const struct card *c,unsigned *rows){
 unsigned n=0;
 for(unsigned r=0;r<R_N;r++){
  if(r==R_TRACK && !c->multi)continue;
  if(r==R_SPEED && (!AUD.disc_rate || AUD.disc_rate>3))continue;
  if(r==R_PITCH && (!AUD.disc_rate || AUD.disc_rate>3 || !ea_source(c) || !ea_pcm_out(c)))continue;
  if(r==R_MAP && !c->map)continue;
  rows[n++]=r;
 }
 return (int)n;
}
static const char *ea_value(const struct card *c,unsigned r,char *b,unsigned n){
 switch(r){
 case R_FILE:return ea_leaf(c->path);
 case R_TRACK:if(!c->track)return "Track";ea_track(b,n,c->number,c->track);return b;
 case R_SYNC:ea_sync_text((int32_t)ub_bus_get32(c->v),b,n);return b;
 case R_LEVEL:ea_level_text((int8_t)c->v[4],b,n);return b;
 case R_OUTPUT:if(ea_output_unknown(c))return "";ea_output(c,ea_pcm_out(c),ea_sink(c),b,n);return b;
 case R_SPEED:if(!ea_source(c))return "Same";snprintf(b,n,"From %s fps",ea_rates[ea_source(c)]);return b;
 case R_PITCH:return c->v[6]?"Keep pitch":"Film pitch";
 case R_MAP:return c->failed || !c->v[8]?"Use":"Ignore";
 default:return NULL;
 }
}
static int ea_on(void){return AUD.state.active || AUD.state.pending==UB_AI_PICK;}
/* EDIT needs the playing revision, nothing pending (engage_bus.c audio_request). */
static int ea_editable(void){return AUD.path && !AUD.failed.path && AUD.pick && AUD.route && ub_ai_plays(&AUD) && !AUD.state.pending;}
static int ea_applying(void){return AUD.state.pending==UB_AI_PICK && AUD.state.actual!=UB_AI_DISC && AUD.keep;}
/* Ours plays, also while a change of it is being applied: the bar and the PCM question have something to adjust. */
static int ea_ours(void){return ea_editable() || ea_applying();}
/* The track before the pick plays on: it can be kept while the new file is prepared, or named again after its sync file
 * was refused. */
static int ea_keepable(void){
 return AUD.keep && AUD.state.active && (AUD.state.pending==UB_AI_PICK?AUD.scan!=0:AUD.failed.path!=NULL);
}
/* Why PCM plays, for a viewer who chose the original, or that an edit of theirs just made PCM the choice. */
static const char *ea_why_pcm(void){
 if(AUD.pcm && EA.fixed.rev==AUD.h.rev && ea_same(&EA.fixed))return "This track now stays on PCM. With a receiver, choose Original.";
 if(!AUD.path || AUD.pcm || !(AUD.objects&UB_AI_AUTO_PCM))return "";
 if(AUD.objects&UB_AI_AUTO_TRACK)return "This track's format or layout plays as PCM.";
 if(!(AUD.objects&UB_AI_AUTO_FILE))return "Original can't be sent on this connection. Playing as PCM.";
 return ub_ai_sync_pcm(&AUD.edit)?"This sync file needs PCM. For Original, set Sync file to Ignore.":
        "Original can't be played from here. Playing as PCM.";
}
/* Only engage knows which choice lost its attachment. STORE describes what is here now. */
static const char *ea_usb(const struct ub_ai_topic *t,int notice){
 const struct ub_store_state_hdr *s=&hl.model.store;
 if(!hl.model.link_up || !(hl.model.fresh&HM_FRESH_STORE) || t->h.boot!=(s->boot_lo|((uint64_t)s->boot_hi<<32)) ||
    t->h.media!=(s->media_state==UB_STORE_M_VERIFIED?s->media_gen:0))
  return notice?"External audio stopped.":"Not possible right now.";
 switch(s->media_state){
 case UB_STORE_M_NONE:return notice?"External audio stopped: USB stick removed":t->usb_lost?"USB stick removed.":"No USB stick.";
 case UB_STORE_M_AMBIGUOUS:return notice?"External audio stopped: more than one USB disk":"More than one USB disk.";
 case UB_STORE_M_UNREADABLE:return notice?"External audio stopped: cannot read the USB stick":"Cannot read the USB stick.";
 case UB_STORE_M_READABLE:
  if(s->media_reason==UB_STORE_W_UNVERIFIABLE)
   return notice?"External audio stopped: can't use this USB stick":"Can't verify this USB stick. Try one FAT32 or exFAT partition.";
  return notice?"External audio stopped: USB stick not ready":"USB stick not ready for audio.";
 default:return notice?"External audio stopped: USB connection lost":"USB connection lost. Pick the file again.";
 }
}
static const char *ea_reason(char *b,unsigned n){
 switch(AUD.state.reason){
 case UB_AI_OK:return AUD.reset?"Settings reset \xe2\x80\x94 the file or its sync file changed":ea_why_pcm();
 case UB_AI_BUSY:return "Audio is stuck. Skipping a chapter may free it.";
 case UB_AI_FORMAT:return "This format is not supported.";
 case UB_AI_LOST:return AUD.usb_lost?ea_usb(&AUD,0):"Cannot read the file.";
 case UB_AI_SLOW:return "The player can't keep up with this file.";
 case UB_AI_STALLED:return AUD.state.actual==UB_AI_DISC?"External audio stopped. The disc's audio plays.":"External audio stopped.";
 case UB_AI_TRACK_LIMIT:return "More than 16 tracks in this file.";
 case UB_AI_SETTING:
  if(AUD.error_line){snprintf(b,n,"Sync file: line %u is wrong",AUD.error_line);return b;}
  if(EA.what){snprintf(b,n,"%s works only with PCM.",EA.what);return b;}
  return "Not possible right now.";
 case UB_AI_DEPARTED:return "Disc audio chosen with AUDIO";
 case UB_AI_ENDED:return "External audio ended";
 default:return "Not possible right now.";
 }
}
/* the line of a pending change: what it does, or how it goes on */
static const char *ea_waits(const char *does){return !AUD.film?does:AUD.film==1?"Paused. Press PLAY to apply.":"Press PLAY to apply.";}
static const char *ea_status(char *b,unsigned n){
 int pick=AUD.state.pending==UB_AI_PICK,ours=AUD.state.actual==UB_AI_EXTERNAL;
 if(!EA.known || !AUD.h.load)return "Not possible right now.";
 if(EA.error)return EA.error;
 if(AUD.choosing)return "";
 if(AUD.scan){
  snprintf(b,n,"Finding your place in the file: %u%%.%s",AUD.scan,
           !pick?"":ours?" The previous track plays until then.":AUD.state.actual==UB_AI_DISC?" The disc plays until then.":"");
  return b;
 }
 if(pick)return ea_waits(AUD.state.reason==UB_AI_STALLED?"Restarting external audio...":ea_applying()?"Applying...":"Preparing...");
 if(AUD.state.pending && AUD.film && !AUD.state.reason)return ea_waits("");   /* Off */
 const char *why=ea_reason(b,n);
 if(!AUD.keep || !ours || !AUD.state.reason)return why;
 char s[64];ui_copy(s,why,sizeof s);
 size_t l=strlen(s);
 snprintf(b,n,"%s%s The previous track plays on.",s,s[l-1]=='.'?"":".");
 return b;
}
/* ---- windows: the question, the value list, the bar ---- */
static void ea_kill(Widget *w){if(*w){unregister_window(*w);gtk_widget_destroy(*w);*w=NULL;}}
/* the window's widgets go with it: nothing of it is written again */
static void ea_close_dialog(void){ea_kill(&EA.question);EA.say=NULL;memset(EA.button,0,sizeof EA.button);EA.shown=EA.dialog=0;}
static void ea_close_bar(void){
 ea_kill(&EA.barw);EA.bar=0;
 if(m.hidden && m.window){m.hidden=0;gtk_widget_show(m.window);}
 if(m.owner)gtk_widget_show(m.owner);
}
/* The page goes with stock's windows (OPTIONS closes, the owner is destroyed): its own windows go, and stock's
 * are never shown again from here. */
void audio_ui_drop(void){EA.leave=1;EA.listed=0;ea_close_dialog();ea_kill(&EA.barw);EA.bar=0;}
static Widget ea_window(Widget *win,const char *name,const char *fixed,int layer,int x,int y,int width,int height){
 Widget w=CTK_window_new(),f;
 if(!w)return NULL;
 gtk_widget_set_name(w,name);CTK_window_set_layer(cast(w,CTK_window_get_type()),layer);
 f=CTK_fixed_new();
 if(!f){gtk_widget_destroy(w);return NULL;}
 gtk_widget_set_name(f,fixed);
 CTK_fixed_set_shape(cast(f,CTK_fixed_get_type()),3);CTK_fixed_set_alpha(cast(f,CTK_fixed_get_type()),255);
 gtk_widget_set_usize(f,width,height);gtk_container_add(cast(w,gtk_container_get_type()),f);gtk_widget_show(f);
 gtk_widget_set_uposition(w,x,y);gtk_widget_set_usize(w,width,height);
 if(ub_register_window && ub_register_window(w)){gtk_widget_destroy(w);return NULL;}
 *win=w;return f;
}
/* The dialog's lines: the question or list the dialog kind asks, from the engine's facts. */
static unsigned ea_lines(char line[6][160],const char **title,const char **say,const char **ok){
 struct card c;unsigned n=0;
 *title=*say="";*ok="OK";
 if(EA.dialog==EA_CHOOSE || EA.dialog==EA_TRACK){
  *title="Choose a track";*ok="Play";
  ea_card(&c);*say=c.path?ea_leaf(c.path):"";
  for(;n<AUD.tracks.n && n<16;n++)if(n>=EA.top && n<EA.top+6)ea_track(line[n-EA.top],160,n+1,AUD.tracks.row[n]);
  return n;
 }
 if(EA.dialog==EA_FORGET){
  *title="Forget this disc?";*say="File, track, sync and level for this disc.";
  snprintf(line[0],160,"Cancel");snprintf(line[1],160,"Forget");return 2;
 }
 if(EA.dialog==EA_PCM){
  static char sentence[120];unsigned f;const char *loss="";
  ea_card(&c);f=ea_card_family(&c);
  if(f==10 || f==12)loss=AUD.objects&UB_AI_OBJECTS_KNOWN?(AUD.objects&UB_AI_OBJECTS?" Atmos height sound is lost.":""):
                      " Atmos height sound, if any, is lost.";
  else if(f==11 && (AUD.objects&UB_AI_DTS_HD))loss=" DTS:X height sound, if any, is lost.";
  snprintf(sentence,sizeof sentence,"%s works only with PCM.%s",EA.what?EA.what:"Level",loss);
  *title="Switch to PCM?";*say=sentence;
  snprintf(line[0],160,"Keep original");snprintf(line[1],160,"Switch to PCM");return 2;
 }
 for(;n<EA.items;n++)snprintf(line[n],160,"%s",EA.item[n]);
 return n;
}
static int ea_dialog(void){
 char line[6][160];const char *title,*say,*ok;
 unsigned n=ea_lines(line,&title,&say,&ok),shown=n>6?6:n;
 if(!n)return 0;
 if(EA.choice<EA.top)EA.top=EA.choice;
 if(EA.choice>=EA.top+shown)EA.top=EA.choice-shown+1;
 if(EA.dialog==EA_CHOOSE || EA.dialog==EA_TRACK)n=ea_lines(line,&title,&say,&ok);
 if(EA.shown!=EA.dialog){
  int list=EA.dialog==EA_LIST,w=list?270:PAGE_W,h=list?(int)shown*35+16:120+(int)shown*35;
  int x=list?PAGE_X+PAGE_W-w:PAGE_X,y=list?PAGE_Y+HELPER_ROW_Y+(int)EA.row*ROW_STRIDE-10:150;
  if(list && y+h>PAGE_Y+PAGE_H)y=PAGE_Y+PAGE_H-h;
  ea_kill(&EA.question);EA.say=NULL;memset(EA.button,0,sizeof EA.button);
  Widget f=ea_window(&EA.question,list?"ub820_list_window_CmnE_18":"ub820_enc_window_CmnE_18",
                     list?"ub820_list_fixed_SWIN_C_18":"ub820_enc_fixed_CmnP_18",list?2:3,x,y,w,h);
  if(!f)return 0;
  if(!list){
   ro_frame(f,w,h);
   rw_text(label(f,"ub820_enc_title_SLBL_A_18",20,12,w-40,28),title);
   EA.say=label(f,"ub820_enc_file_SLBL_A_16",20,42,w-40,24);
  }
  for(unsigned i=0;i<shown;i++)
   if(!(EA.button[i]=rw_button(f,"ub820_enc_row_SBTN_A_18",list?10:20,(list?10:76)+(int)i*35,list?250:w-40,31)))return 0;
  if(!list){
   Widget glyph[24];unsigned count=0;int gx;
   gx=kg_hint(f,glyph,&count,24,20,h-36,KG_UPDOWN,"Choose",1);
   gx=kg_hint(f,glyph,&count,24,gx,h-36,KG_OK,ok,1);
   kg_hint(f,glyph,&count,24,gx,h-36,KG_RETURN,"Cancel",1);
  }
  EA.shown=EA.dialog;
 }
 if(EA.say)rw_text(EA.say,say);
 for(unsigned i=0;i<shown;i++){rw_btext(EA.button[i],line[i]);rw_state(EA.button[i],EA.top+i==EA.choice?2:0);}
 gtk_widget_show(EA.question);return 1;
}
static int32_t ea_applied(void){return EA.bar==BAR_SYNC?(int32_t)ub_bus_get32(AUD.edit.v):(int8_t)AUD.edit.v[4];}
static void ea_bar(void){
 char v[48];
 if(!EA.barw){
  Widget f=ea_window(&EA.barw,"ub820_audio_hud_window_CmnE_18","ub820_brightness_fixed_CmnP_18",3,PAGE_X,18,PAGE_W,HUD_H);
  Widget glyph[32];unsigned count=0;int x;
  if(!f){EA.bar=0;return;}
  rw_text(rw_label(f,"ub820_audio_hud_title_SLBL_A_18",16,6,120,26,0.0f),EA.bar==BAR_SYNC?"Sync":"Level");
  EA.bar_value=EA.bar_fill=EA.bar_text=NULL;
  if(EA.bar==BAR_SYNC){
   EA.bar_value=rw_label(f,"ub820_audio_hud_value_SLBL_A_18",300,6,PAGE_W-316,26,1.0f);
   x=kg_hint(f,glyph,&count,32,16,34,KG_LEFTRIGHT,"10 ms",1);x=kg_hint(f,glyph,&count,32,x,34,KG_UPDOWN,"1 s",1);
  }else{
   Widget box=rw_fixed(f,"ub820_audio_hud_box_SWIN_A_18",120,6,PAGE_W-136,26);
   EA.bar_fill=rw_bar(box,"ub820_audio_hud_bar_PrgA_18",PAGE_W-136-110,&EA.bar_text,PAGE_W-136);
   x=kg_hint(f,glyph,&count,32,16,34,KG_LEFTRIGHT,"0.5 dB",1);
  }
  x=kg_hint(f,glyph,&count,32,x,34,KG_OK,"Done",1);kg_hint(f,glyph,&count,32,x,34,KG_RETURN,"Cancel",1);
  kg_colkey(f,glyph,&count,32,16,64,"colkey_C.png",EA.bar==BAR_SYNC?"As in file":"0 dB",1);
  EA.bar_apply=rw_label(f,"ub820_audio_hud_apply_SLBL_A_16",PAGE_W-256,64,240,24,1.0f);
 }
 if(EA.bar==BAR_SYNC){ea_sync_text(EA.draft,v,sizeof v);rw_text(EA.bar_value,v);}
 else{ea_level_text(EA.draft,v,sizeof v);rw_text(EA.bar_text,v);rw_bar_set(EA.bar_fill,(int)((uint32_t)(EA.draft+24)*25u*2731u>>15));   /* (d+24)*100/48, exact for 0..48 */}
 rw_text(EA.bar_apply,ea_applying()?ea_waits("Applying..."):"");
 if(!m.hidden && m.window){gtk_widget_hide(m.window);m.hidden=1;}
 if(m.owner)gtk_widget_hide(m.owner);
 gtk_widget_show(EA.barw);
}
/* ---- the notice over the film: the overlay's NOTICE (it holds no key, CL0 shows NONE) ---- */
static int ea_notice_opened(void *self,uint32_t gen){
 (void)self;(void)gen;
 Widget f=ea_window(&EA.notice,"ub820_audio_notice_window_CmnE_18","ub820_brightness_fixed_CmnP_18",3,PAGE_X,18,PAGE_W,40);
 if(!f)return -1;
 rw_text(rw_label(f,"ub820_audio_notice_SLBL_A_18",16,6,PAGE_W-32,28,0.0f),EA.note);
 gtk_widget_show(EA.notice);return 0;
}
static void ea_notice_closed(void *self,uint32_t gen,uint32_t end){(void)self;(void)gen;(void)end;ea_kill(&EA.notice);}
static const struct ub_ov_modal ea_notice={UB_OV_KIND_AUDIO,ea_notice_opened,NULL,ea_notice_closed,NULL};
/* Ours stopped by itself: the revision the page saw playing (its own revision active, nothing pending) is still the
 * revision when the same load plays the disc with a stop reason, whatever topics came between (bdv reports its return
 * to the disc as pending OFF first, audio_host.c ub_ah_status). Off, Forget and picks raise the revision; a pick
 * pending ends the claim; AUDIO (DEPARTED) and refusals carry their own reasons: none says anything here. Once. */
static void ea_noticed(const struct ub_ai_topic *now){
 if(now->state.pending==UB_AI_PICK){if(now->state.reason==UB_AI_STALLED)EA.played=now->h;else if(EA.told!=now->h.rev)EA.played.rev=0;return;}
 if(now->keep && now->state.actual==UB_AI_EXTERNAL && now->state.reason && (EA.played.rev!=now->h.rev || EA.told==now->h.rev)){
  EA.told=0;
  EA.note="The new audio file can't be played. The previous track plays on.";
 }
 if(ub_ai_plays(now) && !now->state.pending){EA.played=now->h;return;}
 if(!EA.played.rev || !ub_ai_same_load(&EA.played,&now->h) || now->h.rev!=EA.played.rev ||
    now->state.actual!=UB_AI_DISC || now->state.pending)return;
 EA.played.rev=0;
 switch(now->state.reason){
 case UB_AI_STALLED:EA.note="External audio stopped. The disc's audio plays.";break;
 case UB_AI_LOST:EA.note=now->usb_lost?ea_usb(now,1):"External audio stopped: file cannot be read";break;
 case UB_AI_ENDED:EA.note="External audio ended";break;
 case UB_AI_FORMAT:EA.note="External audio stopped: format not supported";break;
 case UB_AI_SLOW:EA.note="The player can't keep up with this file.";break;
 default:break;
 }
}
/* With stock OPTIONS shown the manager refuses: the page's status line says it there. */
static void ea_notice_tick(void){
 uint64_t now=0;
 if(!AUD.scan){EA.wait_ms=0;if(AUD.state.pending!=UB_AI_PICK)EA.told=0;}
 else if(EA.told!=AUD.h.rev && !EA.note && !ub_ov_busy(&ovm) && !ub_payload_now_ms(&now)){
  /* a wait of three seconds is told once, as soon as the film is in view; a wait that ends without a sound then says why */
  if(!EA.wait_ms)EA.wait_ms=now;
  EA.note=AUD.state.pending==UB_AI_PICK?"Finding your place in the audio file. It starts by itself.":
          "Finding your place in the audio file. The sound returns by itself.";
  if(now-EA.wait_ms>=3000 && ub_ov_notice(&ovm,&ea_notice,UB_OV_NOTICE_MS)){EA.told=AUD.h.rev;EA.played=AUD.h;}
  EA.note=NULL;
 }
 if(!EA.note || ub_ov_busy(&ovm))return;
 (void)ub_ov_notice(&ovm,&ea_notice,UB_OV_NOTICE_MS);   /* once: refused means the page shows it */
 EA.note=NULL;
}
/* ---- the track question of the page's own pick ---- */
static void ea_choose(void){
 if(EA.own.load && EA.known && (!ea_same(&EA.own) || AUD.h.rev>EA.own.rev))EA.own.load=0;
 int own=EA.own.load && ea_same(&EA.own) && EA.own.rev==AUD.h.rev && AUD.choosing;
 if(!own || EA.leave || !ea_entered()){
  if(EA.dialog==EA_CHOOSE){ea_close_dialog();EA.dirty=1;}
  /* If the viewer left before the question arrived, cancel this pick to keep the previous audio. */
  if(own && !EA.ticket && EA.cancelled!=EA.own.rev){
   EA.leave=1;EA.go_now=0;   /* RETURN keeps the page where it was */
   if(ea_send(&(struct ub_ai_topic){.action=UB_AI_CANCEL}))EA.cancelled=EA.own.rev;   /* once; a refusal is settled by the next revision */
  }
 }else if(EA.dialog!=EA_CHOOSE){
  ea_close_dialog();EA.dialog=EA_CHOOSE;EA.dirty=1;EA.choice=EA.top=0;
  for(unsigned i=0;i<AUD.tracks.n;i++)if(AUD.tracks.row[i][10]&1){EA.choice=i;break;}
 }
}
static void ea_discard(void){
 if(!EA.obsolete)return;
 EA.obsolete=0;
 if(EA.bar)ea_close_bar();
 if(EA.dialog)ea_close_dialog();
}
void audio_ui_tick(void){
 ea_discard();
 ea_choose();
 ea_notice_tick();
 if(!m.active || m.kind!=PAGE_AUDIO)return;
 /* the own pick is past its possible track question: chosen, one track, a format without tracks, playing or ended */
 {struct card c;
  if(EA.go_now && !AUD.choosing && ea_card(&c) && (AUD.scan || AUD.action==UB_AI_CHOOSE || AUD.token || AUD.tracks.n==1 ||
     AUD.state.active==AUD.h.rev || !AUD.state.pending || (AUD.path && !AUD.pcm && !ub_ai_decode(AUD.path,AUD.length)))){
   EA.go_now=0;EA.view=EA_NOW;EA.dirty=1;
  }}
 if(EA.view==EA_FILES){
  if(EA.listed && (!ea_same(&EA.listing) || EA.server!=sub_link_server() ||
      !sub_link_up() || EA.epoch!=sub_link_status()->play_gen)){EA.listed=0;EA.dirty=1;}
  if(!EA.listed)ea_list(1,"/mnt/usb");
  if(EA.listed==1){
   int result=sub_link_audio_end();
   if(result){
    const struct ub_item *rows=NULL;
    const struct ub_sub_cat *c=result>0?sub_link_audio(&rows):NULL;
    EA.dirty=1;EA.listed=3;
    if(c && (c->result==UB_OK || c->result==UB_LIMIT)){EA.revision=c->rev;EA.listed=2;EA.flat=c->kind==UB_LIST_AUDIO_FLAT;}
    else{
     const char *why=result==-2?UB_LIST_MEMORY:c && c->message[0]?c->message:"Cannot read the USB stick.";
     ui_copy(EA.list_error,why,sizeof EA.list_error);EA.error=EA.list_error;
    }
   }
  }
 }
 if(EA.bar && !ea_ours())EA.dirty=1;
 if(EA.dirty){EA.dirty=0;render();}
}
int audio_ui_create(void){
 struct card c;
 rw_text(m.title,"External Audio");
 m.info=label(m.fixed,"ub820_audio_info_SLBL_A_16",ROW_X,38,618,22);
 m.footer=label(m.fixed,"ub820_audio_hint_SLBL_A_16",ROW_X,448,618,24);
 m.check=rw_pix(m.fixed,"ub820_audio_check_SLBL_B_18",EA_PNG "chkbox_off_fcsoff.png",400,9,24,24);
 m.check_label=label(m.fixed,"ub820_audio_check_lbl_SLBL_A_18",428,6,150,30);rw_text(m.check_label,"External audio");
 m.counter=rw_label(m.fixed,"ub820_audio_count_SLBL_A_16",566,10,68,24,1.0f);
 m.crumb=label(m.fixed,"ub820_audio_crumb_SLBL_A_16",ROW_X,384,618,20);
 m.tab[0]=rw_tbutton(m.fixed,"ub820_audio_tab_all_BtnHTabA_18","All files",196,6,96,30);
 m.tab[1]=rw_tbutton(m.fixed,"ub820_audio_tab_dir_BtnHTabA_18","Folders",296,6,84,30);
 for(unsigned i=0;i<5;i++)m.tabframe[i]=rw_fixed(m.fixed,"ub820_audio_tabframe_CmnF_18",0,0,2,2);
 static const char *const badge[]={EA_PNG "colkey_A.png",EA_PNG "colkey_B.png",EA_PNG "colkey_C.png"};
 for(unsigned i=0;i<3;i++){
  m.keypix[i]=rw_pix(m.fixed,"ub820_audio_colour_SLBL_B_18",badge[i],ROW_X,450,36,21);
  m.keytext[i]=label(m.fixed,"ub820_audio_word_SLBL_A_16",ROW_X+40,448,150,24);
 }
 for(unsigned i=0;i<VIEW_ROWS;i++){
  m.vbox[i]=rw_vbox(m.fixed,"ub820_audio_value_SWIN_A_18",VALUE_X,HELPER_ROW_Y+(int)i*ROW_STRIDE+(ROW_H-VALUE_H)/2,VALUE_W,VALUE_H,&m.vlabel[i]);
  show_if(m.vbox[i],0);
 }
 EA.view=ea_card(&c)?EA_NOW:EA_FILES;EA.row=0;EA.listed=0;
 return m.info && m.footer && m.counter && m.crumb && m.check && m.tab[0] && m.tab[1]?0:-1;
}
static void ea_footer(int files){
 int x=ROW_X;
 int keep=!files && ea_keepable();
 const char *words[]={"External audio","Sync",keep?"Keep previous track":"View"};
 int on[]={AUD.state.pending!=UB_AI_OFF && (ea_on() || AUD.remembered),!files && ea_editable(),files || keep};
 for(unsigned i=0;i<3;i++){
  int show=!m.preview && on[i];
  show_if(m.keypix[i],show);show_if(m.keytext[i],show);
  if(!show)continue;
  int w=8*(int)strlen(words[i])+8;
  rw_move(m.fixed,m.keypix[i],x,450,36,21);rw_text(m.keytext[i],words[i]);rw_move(m.fixed,m.keytext[i],x+40,448,w,24);x+=54+w;
 }
 rw_text(m.footer,m.preview?"OK: Open   OPTION: Close":"");show_if(m.footer,m.preview);
}
/* The catalogue's rows as shown: bdplay's synthetic parent row (a folder named "..") is never a row; <- goes there. */
static unsigned ea_shown(const struct ub_sub_cat *c,const struct ub_item **rows,const struct ub_item **parent){
 unsigned n=c?c->count:0;
 *parent=n && (*rows)[0].kind==UB_KIND_DIR && !strcmp((*rows)[0].name,"..")?*rows:NULL;
 if(*parent){(*rows)++;n--;}
 return n;
}
static void ea_render_files(void){
 const struct ub_item *rows=NULL,*parent;
 const struct ub_sub_cat *c=ea_files(&rows);
 struct card now;int have=ea_card(&now);
 unsigned n=ea_shown(c,&rows,&parent);
 /* Finish reading the link before GTK can dispatch another catalogue. */
 char label[VIEW_ROWS][264],crumb[300]="",counter[48]="",status[160],b[160];
 int folder[VIEW_ROWS]={0};
 scroll_rows(n);
 unsigned first=m.first,selected=m.selected;
 for(unsigned i=0;i<VIEW_ROWS && first+i<n;i++){
  const struct ub_item *it=rows+first+i;
  char name[256];folder[i]=it->kind==UB_KIND_DIR;
  ui_display(name,sizeof name,folder[i]?it->name:ea_leaf(it->path),68);
  int mine=!folder[i] && have && !strncmp(it->path,"/mnt/usb/",9) && !strcmp(it->path+9,now.path);
  snprintf(label[i],sizeof label[i],"%s%s%s",mine?"\xe2\x97\x8f ":"",name,folder[i]?" /":"");
 }
 if(n && m.preview)snprintf(counter,sizeof counter,n<100?"%u file%s":"%u",n,n==1?"":"s");
 else if(n)snprintf(counter,sizeof counter,n<100?"%u / %u":n<1000?"%u/%u":"%u",selected+1,n);
 if(c){
  char line[UB_PATH_BYTES];ui_copy(line,c->dir,sizeof line);
  if(EA.flat && n){ui_copy(line,rows[selected].path,sizeof line);char *end=strrchr(line,'/');if(end)*end=0;}
  snprintf(crumb,sizeof crumb,"USB%s%s",strlen(line)>8?" > ":"",strlen(line)>8?line+9:"");
 }
 const char *why=ea_status(b,sizeof b);
 if(!*why)why=!AUD.h.media?ea_usb(&AUD,0):EA.listed==3?EA.list_error:!c?"Reading...":
              c->result==UB_LIMIT || c->kind==UB_LIST_AUDIO_FALLBACK?c->message:
              n?"":EA.flat?"No audio files on the USB stick.":"No audio files in this folder.";
 ui_copy(status,why,sizeof status);
 int x=EA.flat?196:296,w=EA.flat?96:84;
 for(unsigned i=0;i<2;i++)show_if(m.tab[i],1);
 for(unsigned i=0;i<5;i++)show_if(m.tabframe[i],1);
 rw_move(m.fixed,m.tabframe[0],x-2,4,w+4,2);rw_move(m.fixed,m.tabframe[1],x-2,4,2,36);
 rw_move(m.fixed,m.tabframe[2],x+w,4,2,36);rw_move(m.fixed,m.tabframe[3],ROW_X,40,x-18,2);
 rw_move(m.fixed,m.tabframe[4],x+w+2,40,PAGE_W-18-x-w,2);
 ui_vscroll_set(m.scroll,first,n,VIEW_ROWS);
 for(unsigned i=0;i<VIEW_ROWS;i++){
  unsigned k=first+i;int dir=folder[i];
  show_if(m.vbox[i],0);show_if(m.rows[i],k<n && !dir);show_if(m.dirrows[i],dir);
  if(k>=n)continue;
  Widget row=dir?m.dirrows[i]:m.rows[i];
  rw_move(m.fixed,row,ROW_X,SUBS_ROW_Y+(int)i*ROW_STRIDE,ROW_W,ROW_H);
  rw_btext(row,label[i]);rw_state(row,k==selected && !m.preview && !EA.dialog?2:0);
 }
 rw_text(m.counter,counter);show_if(m.counter,1);
 rw_text(m.crumb,crumb);show_if(m.crumb,1);
 rw_text(m.info,status);show_if(m.info,*status);rw_move(m.fixed,m.info,ROW_X,408,618,32);
 ea_footer(1);
}
static void ea_render_now(void){
 struct card c;unsigned rows[R_N],n=0;char b[160],v[160];
 static const char *const names[R_N]={"File","Track","Sync","Level","Output","Film speed","Pitch","Sync file","Forget this disc"};
 if(ea_card(&c))n=(unsigned)ea_rows(&c,rows);
 for(unsigned i=0;i<2;i++)show_if(m.tab[i],0);
 for(unsigned i=0;i<5;i++)show_if(m.tabframe[i],0);
 show_if(m.counter,0);show_if(m.crumb,0);show_if(m.scroll,0);
 if(EA.row>=n)EA.row=n?n-1:0;
 for(unsigned i=0;i<VIEW_ROWS;i++){
  show_if(m.dirrows[i],0);
  if(i>=n){show_if(m.rows[i],0);show_if(m.vbox[i],0);continue;}
  const char *val=ea_value(&c,rows[i],v,sizeof v);
  rw_btext(m.rows[i],names[rows[i]]);
  rw_move(m.fixed,m.rows[i],ROW_X,HELPER_ROW_Y+(int)i*ROW_STRIDE,val?NAME_W:ROW_W,ROW_H);
  rw_state(m.rows[i],i==EA.row && !m.preview && EA.dialog!=EA_CHOOSE && EA.dialog!=EA_PCM && EA.dialog!=EA_FORGET && EA.dialog!=EA_TRACK?2:0);
  show_if(m.rows[i],1);
  if(val)rw_text(m.vlabel[i],val);
  show_if(m.vbox[i],val!=NULL);
 }
 const char *status=ea_status(b,sizeof b);
 rw_text(m.info,status);show_if(m.info,*status);rw_move(m.fixed,m.info,ROW_X,38,618,22);
 ea_footer(0);
}
void audio_ui_render(void){
 struct card c;
 if(!EA.known){if(EA.bar)ea_close_bar();if(EA.dialog)ea_close_dialog();}
 if(EA.dialog==EA_PCM && (!ea_ours() || !ea_card(&c)))ea_close_dialog();   /* a new pick has no card until engage names it */
 rw_setpix(m.check,ea_on()?EA_PNG "chkbox_on_fcsoff.png":EA_PNG "chkbox_off_fcsoff.png");
 if(EA.view==EA_NOW)ea_render_now();else ea_render_files();
 if(EA.dialog && !ea_dialog()){ea_close_dialog();EA.error="Not possible right now.";}
 if(EA.bar && !ea_ours())ea_close_bar();
 if(EA.bar)ea_bar();
}
/* ---- keys ---- */
static unsigned ea_move(unsigned at,unsigned n,unsigned key){
 if(!n)return 0;
 if(key==KEY_UP)return at?at-1:n-1;
 return at+1<n?at+1:0;
}
/* fix: a setting only PCM has, made while PCM (auto) plays. PCM becomes the choice, and the page says it once. */
static void ea_edit(const uint8_t *v,unsigned pcm,int fix,const char *what){
 struct ub_ai_topic q={.action=UB_AI_EDIT,.pick=AUD.pick,.token=AUD.token,.pcm=pcm || fix};
 memcpy(q.edit.v,v,12);q.edit.v[9]=0;
 EA.what=what;
 if(ea_editable() && ea_send(&q))EA.fixing=(uint8_t)fix;
}
static void ea_open_list(unsigned r,const struct card *c){
 unsigned d=AUD.disc_rate,k=0;
 EA.items=0;EA.list_row=r;
 if(r==R_OUTPUT && ea_coded(c)){
  ea_output(c,0,0,EA.item[0],sizeof EA.item[0]);ea_output(c,1,0,EA.item[1],sizeof EA.item[1]);EA.items=2;k=c->pcm;   /* the choice */
 }else if(r==R_SPEED){
  snprintf(EA.item[EA.items++],sizeof EA.item[0],"Same (%s fps)",ea_rates[d]);
  for(unsigned s=1;s<=3;s++)if(s!=d){if(ea_source(c)==s)k=EA.items;snprintf(EA.item[EA.items++],sizeof EA.item[0],"From %s fps",ea_rates[s]);EA.rate[EA.items-1]=(uint8_t)s;}
  EA.rate[0]=4;
 }else if(r==R_PITCH){snprintf(EA.item[0],48,"Film pitch");snprintf(EA.item[1],48,"Keep pitch");EA.items=2;k=c->v[6];}
 else if(r==R_MAP){snprintf(EA.item[0],48,"Use");snprintf(EA.item[1],48,"Ignore");EA.items=2;k=!c->failed && c->v[8];}
 if(!EA.items)return;
 EA.dialog=EA_LIST;EA.choice=k;EA.top=0;EA.shown=0;
}
static void ea_take(void){
 struct card c;uint8_t v[12];
 int have=ea_card(&c);
 unsigned dialog=EA.dialog,choice=EA.choice;
 ea_close_dialog();
 if(!have)return;
 memcpy(v,c.v,12);
 if(dialog==EA_FORGET){if(choice==1)ea_send(&(struct ub_ai_topic){.action=UB_AI_FORGET});return;}
 if(dialog==EA_TRACK){   /* the new track's own route comes with its remembered settings; the file's .sync choice stays */
  if(choice<AUD.tracks.n && c.live)ea_pick(c.path,c.size,ub_ai_token(AUD.tracks.row[choice]),0,c.v[8]);
  return;
 }
 if(dialog==EA_CHOOSE){
  if(choice<AUD.tracks.n && AUD.choosing && ea_same(&EA.own) && EA.own.rev==AUD.h.rev)
   ea_send(&(struct ub_ai_topic){.action=UB_AI_CHOOSE,.pick=AUD.pick,.token=ub_ai_token(AUD.tracks.row[choice]),.pcm=AUD.pcm});
  return;
 }
 if(dialog==EA_PCM){if(choice==1){memcpy(v,EA.pending,12);ea_edit(v,1,0,EA.what);}return;}
 if(EA.list_row==R_MAP && c.failed){if(choice==1)ea_pick(c.path,c.size,c.token,c.pcm,4);return;}
 if(EA.list_row==R_OUTPUT){
  if(choice==c.pcm && (choice || !ub_ai_auto_place(&AUD)))return;
  if(!choice){v[4]=v[6]=0;if(v[5]!=4)v[5]=0;}   /* the original has no level, pitch or speed; the sync file stays in use */
  ea_edit(v,choice,0,NULL);return;
 }
 EA.what=NULL;
 if(EA.list_row==R_SPEED){
  unsigned s=EA.rate[choice];
  if((s==4?0:s)==ea_source(&c))return;   /* the shown value again */
  v[5]=(uint8_t)s;EA.what="Film speed";
 }
 if(EA.list_row==R_PITCH)v[6]=(uint8_t)choice;
 if(EA.list_row==R_MAP){v[8]=choice?4:0;EA.what="Sync file";}
 if(!memcmp(v,c.v,12))return;
 /* the original route plays settings only on PCM: ask first (the engine would refuse) */
 if(!ea_pcm_out(&c) && ((EA.list_row==R_SPEED && v[5]!=4) || (EA.list_row==R_MAP && !v[8]))){memcpy(EA.pending,v,12);EA.dialog=EA_PCM;EA.choice=0;return;}
 ea_edit(v,c.pcm || ea_pcm_route(&c),
         ea_sink(&c) && !(EA.list_row==R_SPEED && v[5]==4) && !(EA.list_row==R_MAP && v[8]),EA.what);
}
static int ea_bar_key(unsigned key){
 uint64_t now=0;
 int32_t applied=ea_applied(),lo=EA.bar==BAR_SYNC?-600000:-24,hi=-lo;
 if(key==KEY_LEFT || key==KEY_RIGHT){
  int32_t step=1;
  if(EA.bar==BAR_SYNC){
   /* a held arrow: 10 ms for its first second, then 100 ms per repeat; only the stock event's own
    * repeat class (3) counts as held, never the timing of taps */
   unsigned cls=key_class();
   ub_payload_now_ms(&now);
   if(cls!=3 || key!=EA.press_key){EA.press_key=key;EA.press_ms=now;}
   step=cls==3 && now-EA.press_ms>=1000?100:10;
  }
  EA.draft+=key==KEY_RIGHT?step:-step;
 }else if((key==KEY_UP || key==KEY_DOWN) && EA.bar==BAR_SYNC)EA.draft+=key==KEY_UP?1000:-1000;
 else if(key==KEY_YELLOW)EA.draft=0;
 else if(key==KEY_OK){
  if(ea_applying())return PK_DONE;   /* engage took the value already: the bar stays until it plays */
  if(EA.draft==applied){ea_close_bar();return PK_DONE;}
  uint8_t v[12];memcpy(v,AUD.edit.v,12);
  if(EA.bar==BAR_SYNC)ub_bus_put32(v,(uint32_t)EA.draft);else v[4]=(uint8_t)(int8_t)EA.draft;
  struct card c;
  int level=EA.bar==BAR_LEVEL && ea_card(&c);   /* Sync works natively */
  ea_edit(v,AUD.pcm || (level && ea_pcm_route(&c)),level && ea_sink(&c),EA.bar==BAR_SYNC?NULL:"Level");   /* while Applying nothing goes: the draft waits for the next OK */
 }else if(key==KEY_BACK){
  if(EA.draft!=applied && !ea_applying())EA.draft=applied;else ea_close_bar();
  return PK_DONE;
 }else if(key>=0x90 && (key<KEY_BLUE || key>KEY_YELLOW)){ea_close_bar();return PK_OTHER;}   /* 0x188e4c/0x188dec (1.82, 1.85) */
 else return PK_DONE;
 if(EA.draft<lo)EA.draft=lo;
 if(EA.draft>hi)EA.draft=hi;
 return PK_DONE;
}
static void ea_open_bar(unsigned bar,unsigned key){
 struct card c;
 if(!ea_editable() || !ea_card(&c))return;
 if(bar==BAR_LEVEL && !ea_pcm_out(&c)){
  int8_t level=(int8_t)c.v[4];
  if(key==KEY_LEFT && level>-24)level--;
  if(key==KEY_RIGHT && level<24)level++;
  memcpy(EA.pending,c.v,12);EA.pending[4]=(uint8_t)level;EA.what="Level";EA.dialog=EA_PCM;EA.choice=0;return;
 }
 EA.bar=bar;EA.draft=ea_applied();EA.press_key=0;
 if(key==KEY_LEFT || key==KEY_RIGHT)ea_bar_key(key);
}
static int ea_now_key(unsigned key){
 struct card c;unsigned rows[R_N],n=ea_card(&c)?(unsigned)ea_rows(&c,rows):0,r=EA.row<n?rows[EA.row]:R_N;
 if(key==KEY_UP || key==KEY_DOWN){EA.row=ea_move(EA.row,n,key);return PK_DONE;}
 if(key==KEY_GREEN){ea_open_bar(BAR_SYNC,0);return PK_DONE;}
 if(key==KEY_YELLOW){if(ea_keepable())ea_send(&(struct ub_ai_topic){.action=UB_AI_CANCEL});return PK_DONE;}
 if((r==R_SYNC || r==R_LEVEL) && (key==KEY_LEFT || key==KEY_RIGHT || key==KEY_OK)){ea_open_bar(r==R_SYNC?BAR_SYNC:BAR_LEVEL,key);return PK_DONE;}
 if(key==KEY_LEFT || key==KEY_BACK)return PK_CLOSE;
 if(key!=KEY_OK || r==R_N)return PK_DONE;
 if(r==R_FILE){EA.view=EA_FILES;EA.listed=0;m.first=m.selected=0;}
 else if(r==R_FORGET){EA.dialog=EA_FORGET;EA.choice=EA.top=0;EA.shown=0;}
 else if(r==R_TRACK && c.live && ea_editable() && AUD.tracks.n>1){
  EA.dialog=EA_TRACK;EA.top=0;EA.shown=0;EA.choice=0;
  for(unsigned i=0;i<AUD.tracks.n;i++)if(ub_ai_token(AUD.tracks.row[i])==AUD.token)EA.choice=i;
 }else if((c.failed && r==R_MAP) || ea_editable())ea_open_list(r,&c);
 return PK_DONE;
}
static int ea_files_key(unsigned key){
 const struct ub_item *rows=NULL,*parent;
 const struct ub_sub_cat *c=ea_files(&rows);
 unsigned n=ea_shown(c,&rows,&parent);
 struct card now;
 if(key==KEY_YELLOW)ea_list(!EA.flat,"/mnt/usb");
 else if(key==KEY_LEFT || key==KEY_BACK){
  if(!EA.flat && parent)ea_list(0,parent->path);
  else if(ea_card(&now))EA.view=EA_NOW;
  else return PK_CLOSE;
 }else if(key==KEY_UP || key==KEY_DOWN)m.selected=ea_move(m.selected,n,key);
 else if(key==KEY_OK){
  if(!c || m.selected>=n){ea_list(EA.flat,"/mnt/usb");return PK_DONE;}
  struct ub_item chosen=rows[m.selected];const struct ub_item *it=&chosen;
  if(it->kind==UB_KIND_DIR)ea_list(0,it->path);
  else if(it->kind==UB_KIND_AUDIO && !strncmp(it->path,"/mnt/usb/",9))ea_pick(it->path+9,it->size,0,0,0);
 }
 return PK_DONE;
}
int audio_ui_key(unsigned key){
 int result=PK_DONE;
 if(EA.obsolete){ea_discard();render();return PK_DONE;}
 if(EA.bar)result=ea_bar_key(key);
 else if(key>=0x90 && (key<KEY_BLUE || key>KEY_YELLOW))return PK_OTHER;
 else if(key==KEY_RED){
  if(AUD.state.pending!=UB_AI_OFF && (ea_on() || AUD.remembered))
   ea_send(&(struct ub_ai_topic){.action=ea_on()?UB_AI_OFF:UB_AI_RECALL});
 }else if(EA.dialog){
  if(EA.ticket && key!=KEY_BACK)return PK_DONE;   /* RETURN closes a question also while an answer is out */
  unsigned n=EA.dialog==EA_CHOOSE || EA.dialog==EA_TRACK?AUD.tracks.n:EA.dialog==EA_LIST?EA.items:2;
  if(key==KEY_UP || key==KEY_DOWN)EA.choice=ea_move(EA.choice,n,key);
  else if(key==KEY_BACK){
   if(EA.dialog==EA_CHOOSE){EA.leave=1;ea_choose();}
   else ea_close_dialog();
  }else if(key==KEY_OK)ea_take();
 }else result=EA.view==EA_NOW?ea_now_key(key):ea_files_key(key);
 render();return result;
}
