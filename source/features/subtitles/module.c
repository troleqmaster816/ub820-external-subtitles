/* External subtitles: the shared TEXT and PGS controller in apl_meda_bdplay and apl_meda_dvdv with
 * the disc-like style, the player's own hidden subtitle rows (native_rows.h)
 * and their English text (english_text.h). The OPTIONS file browser is drawn
 * by the ui module, which shows it while this module is enabled. Each is a separate part, so the circuit breaker switches
 * off only the one that coincides with a crash. engage_core.h holds the
 * bdplay memory and evtSend helpers it uses. */
#include "features/subtitles/helper/engage_core.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include "platform/supervisor/ub.h"
#include "generated/payloads.h"
#include "platform/supervisor/system.h"
#include "platform/supervisor/engage_bus.h"
#include "platform/bus/ops.h"
#include "platform/supervisor/ledger.h"
#include "features/subtitles/helper/style.h"
#include "features/subtitles/helper/native_rows.h"
#include "features/subtitles/helper/english_text.h"
#include "features/subtitles/helper/subtitle_memory.h"
#include "features/subtitles/model/bdplay_wire.h"
#include "features/subtitles/helper/disc_id.h"
#include "features/subtitles/helper/disc_title.h"
#include "features/subtitles/helper/opensubtitles.h"
#include "features/subtitles/helper/opensubtitles_worker.h"
#include "features/subtitles/model/opensubtitles_wire.h"
#include "platform/delivery/plan_build.h"
#include "platform/delivery/premain.h"
#include "platform/delivery/native_wait.h"
#include "features/subtitles/model/sub_pref.h"
#include "generated/libraries.h"
#include "generated/assets.h"
#include "features/subtitles/engines/text_handoff.h"
#include "features/subtitles/helper/text_publish.h"
#include "platform/os/sha256.h"
#include "features/subtitles/model/sync_offset.h"
#include "features/subtitles/helper/encoding_memory.h"

#define ID "external_subtitles"
_Static_assert(UB_OS_SUBTITLE_MAX <= UB_UFS_USER_FILE_MAX,
               "OpenSubtitles download limit must fit the Store's generated subtitle read bound");
#include "features/subtitles/helper/picker_prefs.h"
#define UB_STYLE_BRIGHTNESS_GLUE 1
#include "features/subtitles/helper/style_brightness.h"
#include "features/subtitles/helper/style_owner.h"
#include "features/subtitles/helper/user_fonts.h"

static int native_options=1,english_text=1,precision=1,brightness_config=100,disc_memory=1;
/* Helper uses TEXT for .srt and .txt and PGS for .sup.
 * The firmware's ESL never draws. Helper reads text_renderer only so an
 * older modules.cfg (native, shadow) still loads: every value means own, said once in
 * the log (start). tests/features/subtitles/subtitle_startup_test.c pins it. */
static int text_renderer=UB_TEXT_OWN;
static const char *const text_renderer_names[]={"native","shadow","own",0};
/* play_dat byte 2: 0 Normal, 1 Small, 2 Large (esl_tst_conv_fontsizeESL2Val). */
static const char *const onoff_names[]={"off","on",0};
static const char *const size_names[]={"normal","small","large",0};
/* A new incarnation resets only its own watermarks. CONFIG owns the
 * committed values. Pending fields already belong in the next launch. */
struct pref_cursor { uint64_t birth;uint32_t pid,rev[2]; };
static struct {
 struct pref_cursor bdv,bdplay;
 int config[2],next[2];
 unsigned pending,refresh;
} disc_pref={.config={-128,-128}};
enum { DISC_POSITION=12, DISC_LUMINANCE };
static const struct ub_option options[]={
 {"font_percent",90,150,&disc_style.font_percent,0,0},
 /* Classic height is independent of the native BD position. */
 {"position",-32,32,&disc_style.position,0,0},
 {"size",0,2,&disc_style.size,size_names,0},
 {"bottom_align",0,1,&disc_style.bottom_align,0,0},
 {"native_options",0,1,&native_options,0,0},
 {"english_text",0,1,&english_text,0,0},
 {"precision",0,1,&precision,0,0},
 {"brightness",0,100,&brightness_config,0,0},
 /* Per-disc file, sync and visibility (sub/ub820_subtitles.cfg). */
 {"memory",0,1,&disc_memory,onoff_names,0},
 {"picker_view",0,1,&picker_view,picker_view_names,UB_SYS_O_PICKER_VIEW},
 {"picker_folders",0,1,&picker_folders,picker_folders_names,UB_SYS_O_PICKER_FOLDERS},
 {"text_renderer",0,2,&text_renderer,text_renderer_names,0},
 [DISC_POSITION]={"disc_position",-32,32,&disc_pref.config[0],0,0},
 [DISC_LUMINANCE]={"disc_luminance",-12,0,&disc_pref.config[1],0,0},
 {0,0,0,0,0,0}
};
static void native_step(struct ub_part *p,struct ub_target *t){if(native_options)native_rows_step(p,t);}
static void english_prepare(struct ub_part *p,struct ub_target *t){if(!native_options||!english_text){t->failed=1;return;}english_text_prepare(p,t);}
static void english_step(struct ub_part *p,struct ub_target *t){english_text_step(p,t);}
/* Pre-main delivery (precision_source_hooks.json): precision=0 leaves the
 * payload out of apl_bdv's launch plan; the next BD start runs stock. With the
 * payload goes the MM guard (hosts/bdv/mm_guard_patches.json,
 * choice "guard") as its own unit. The loader checks and commits each
 * unit alone, and the payload's MM gate refuses every request while the guard
 * is not in place. The variant and the choice are resolved before the unit is
 * added (an invalid one would poison the whole plan); a build of apl_bdv the
 * guard has no variant for gets neither the unit nor the payload. When the
 * payload has no variant either (an unsupported build), the payload is left to
 * the loader's plan builder, which leaves it out and says so. */
static int precision_plan(struct ub_part *p,struct ub_plan_builder *b,const char *sha){
 const struct ub_patch_variant *v;unsigned char choice[UB_PLAN_MAX_SITES];
 if(!precision)return 0;
 v=ub_patch_variant(&ub_patches_external_subtitles_mm_guard,sha);
 if(ub_plan_patch_choices(v,"guard",choice))return !ub_payload_variant(p->payload,sha);
 /* The clock shares its payload with the playlist reader, which may run
  * before the clock thread or the first connection to engage. */
 if(!ub_module_enabled("external_audio")&&ub_plan_param(b,"ub_audio_off",1))return 0;
 return ub_plan_add_patch(b,"mm_guard",v,choice)>=0;
}
/* ---- subtitle memory: the SUBMEM domain ---------------------------
 * sub/ub820_subtitles.cfg: per disc its file, sync and On/Off, and the last folder. memory is the
 * stick's file as last viewed with this run's changes on top (what playback uses); mem_unsaved is
 * this run's changes no stick has yet (the overlay staged in the domain); a flush writes the stick's
 * file read again with the frozen overlay on top, so another stick's history is never
 * overwritten. This module is the domain's OWNER: the producer is bdplay's controller, which stages the facts it
 * learns (STORE_STAGE_SUBMEM: a selection once its engine read the file, the viewer's On/Off, a row edit of D) and
 * commits the user's sync save (STORE_COMMIT_SUBMEM) on its engage.sock session. The store admits them and calls the
 * hooks below in its handler: admit_check decodes, admit_apply runs the learning rules of
 * subtitle_memory.h on the event the delta carries and reports the units it staged with their new
 * revisions; covered tells the freeze whether a COMMIT's units still hold its revisions. Learned facts come LATER
 * (the domain's debounce), a playback end and a user's sync save NOW. */
static struct sub_memory memory;
static struct sub_unsaved mem_unsaved,mem_frozen;
static struct ub_ledger_unit mem_unit;
static struct ub_ledger mem_ledger;
static int engine_pid;static unsigned long long engine_born,engine_seen_ms;
/* This playback process's disc (empty: none or memory=off): the remembered file moves up at its first sight. */
static char disc_cur[33];
static void mem_changed(unsigned urgency){ub_ledger_stage(&mem_ledger,0,0);ub_engage_changed(UB_STORE_D_SUBMEM,urgency);}
/* The freeze moves this run's pending changes into the frozen delta the flush writes; changes made
 * meanwhile collect again in mem_unsaved. SAVED retires only the frozen delta; any other outcome
 * puts it back under the newer changes. A change saved on stick A must never
 * be carried over to stick B. */
static void mem_freeze_one(void *user,unsigned i){(void)user;(void)i;mem_frozen=mem_unsaved;memset(&mem_unsaved,0,sizeof mem_unsaved);}
static void mem_settled_delta(int saved){
 static struct sub_unsaved merged;
 if(saved!=UB_STORE_SAVED){merged=mem_frozen;sub_unsaved_merge(&merged,&mem_unsaved);mem_unsaved=merged;}
 memset(&mem_frozen,0,sizeof mem_frozen);
}
static uint32_t mem_freeze(void *user){(void)user;return ub_ledger_freeze(&mem_ledger,mem_freeze_one,0);}
static int mem_compose(void *user,uint32_t mark,const uint8_t *base,uint32_t n,int source,uint8_t *out,uint32_t cap,uint32_t *used){
 static char text[UB_STORE_DOMAIN_MAX+1],again[UB_STORE_DOMAIN_MAX];static struct sub_memory file,merged;
 size_t k,f;(void)user;(void)mark;
 if(n>=sizeof text)return -1;
 memcpy(text,base,n);text[n]=0;
 memset(&file,0,sizeof file);if(n)sub_memory_parse(&file,text);
 if(file.rejected)ub_log(ID,UB_ALWAYS,"sub/%s: %u malformed line(s) ignored",UB_SUB_MEMORY_NAME,file.rejected);
 sub_memory_compose(&merged,&file,&mem_frozen);
 if(!(k=sub_memory_format(&merged,(char *)out,cap)))return -1;
 *used=(uint32_t)k;
 f=sub_memory_format(&file,again,sizeof again);   /* the stick's own, as this build writes it */
 return source==UB_STORE_SRC_TARGET&&f==k&&!memcmp(again,out,k)?1:0;
}
static struct ub_store_domain mem_domain;
/* memory = file with the pending deltas on top, merged first (the frozen under the newer, as a
 * failed flush merges them) and projected once: a FILE change resolves D against file itself,
 * never against a D the frozen delta projected (else X's old D would revive after X, Y, X). */
static void memory_project(const struct sub_memory *file){
 static struct sub_unsaved merged;
 merged=mem_frozen;sub_unsaved_merge(&merged,&mem_unsaved);
 sub_memory_compose(&memory,file,&merged);
}
/* The generation memory's stick part was viewed on: a playback starts from it only
 * while that is the stick in now; otherwise from this run's own changes alone (the stick's history
 * unknown, never another stick's). */
static uint32_t mem_view_gen;
static void memory_current(void){
 static struct sub_memory empty;
 if(!memory.known||ub_engage_gen_current(mem_view_gen))return;
 memset(&empty,0,sizeof empty);
 memory_project(&empty);
 memory.known=0;mem_view_gen=0;
 ub_log(ID,UB_INFO,"sub/%s was read from another USB attachment; this playback starts without it",UB_SUB_MEMORY_NAME);
}
static void mem_event(void *user,const struct ub_store_event *ev){
 static char text[UB_STORE_DOMAIN_MAX+1];static struct sub_memory file;
 (void)user;
 if(ev->kind==UB_STORE_EV_DOMAIN_SETTLED){
  ub_ledger_settled(&mem_ledger,ev->u.settled.mark,ev->u.settled.saved,ev->u.settled.reason,ev->u.settled.media_gen);
  if(ev->u.settled.mark)mem_settled_delta(ev->u.settled.saved);   /* the frozen delta: on this stick now, or back under the newer ones */
  if(ev->u.settled.mark&&ev->u.settled.saved!=UB_STORE_SAVED)ub_log(ID,UB_ALWAYS,"subtitle memory not saved to USB (%s)",ub_store_reason_name((uint32_t)ev->u.settled.reason));
  return;
 }
 if(ev->kind!=UB_STORE_EV_DOMAIN_VIEWED||!ev->u.view.media_gen||ev->u.view.n>=sizeof text)return;
 /* the stick's file, this run's changes on top: what playback uses from now on */
 memcpy(text,ev->u.view.bytes,ev->u.view.n);text[ev->u.view.n]=0;
 memset(&file,0,sizeof file);if(ev->u.view.n)sub_memory_parse(&file,text);
 if(file.rejected)ub_log(ID,UB_ALWAYS,"sub/%s: %u malformed line(s) ignored",UB_SUB_MEMORY_NAME,file.rejected);
 memory_project(&file);   /* in flight, then since */
 memory.known=1;mem_view_gen=ev->u.view.media_gen;
}

/* ---- coverage: the revision of every unit this owner staged ----
 * One counter per owner (never 0, never reused within this engage); a unit is FNV-1a of (domain tag, disc id or file
 * key, field). The newest REV_UNITS units keep their revision, the least recently staged goes first: a COMMIT whose
 * unit was evicted (or collides) reads as replaced, so it settles NOT_SAVED W_SUPERSEDED, never SAVED (fail closed). */
#define REV_UNITS 128u
struct rev_table { uint32_t next,clock; struct { uint32_t unit,rev,used; } e[REV_UNITS]; };
static uint32_t rev_unit(uint32_t tag,const void *id,size_t n,uint32_t field){
 const unsigned char *p=id;uint32_t h=2166136261u;
 h=(h^tag)*16777619u;
 for(size_t i=0;i<n;i++)h=(h^p[i])*16777619u;
 return (h^field)*16777619u;
}
static uint32_t rev_bump(struct rev_table *t,uint32_t unit){
 unsigned i,slot=0;
 if(!++t->next)t->next=1;
 if(!++t->clock)t->clock=1;
 for(i=0;i<REV_UNITS;i++){
  if(t->e[i].used&&t->e[i].unit==unit){slot=i;break;}
  if(t->e[i].used<t->e[slot].used)slot=i;   /* a free entry (0) or the least recently staged */
 }
 t->e[slot].unit=unit;t->e[slot].rev=t->next;t->e[slot].used=t->clock;
 return t->next;
}
static int rev_is(const struct rev_table *t,uint32_t unit,uint32_t rev){
 for(unsigned i=0;i<REV_UNITS;i++)if(t->e[i].used&&t->e[i].unit==unit)return t->e[i].rev==rev;
 return 0;
}
/* covered (pure): 1 when every pair still holds its revision */
static int rev_covered(const struct rev_table *t,const struct ub_store_cover *c,unsigned n){
 if(!n||n>UB_STORE_COVER_MAX)return 0;
 for(unsigned i=0;i<n;i++)if(!rev_is(t,c[i].unit,c[i].revision))return 0;
 return 1;
}
enum { MEM_U_FILE=1, MEM_U_ORDER=2, MEM_U_DISPLAY=3, MEM_U_LAST_DIR=4 };
#define MEM_TAG 0x4d454d53u   /* "SMEM" */
#define ENC_TAG 0x434e4553u   /* "SENC" */
static struct rev_table mem_revs,enc_revs;
static void mem_cover(struct ub_store_cover *c,unsigned *n,const char *id,uint32_t field){
 c[*n].unit=rev_unit(MEM_TAG,id,strlen(id),field);c[*n].revision=rev_bump(&mem_revs,c[*n].unit);(*n)++;
}
/* The delta admit_check decoded, applied by admit_apply in the same store handler. */
static struct ub_submem_delta mem_admit;
static int mem_admit_check(void *user,const uint8_t *delta,uint16_t len,const struct ub_bus_media_ref *origin){
 (void)user;(void)origin;
 if(ub_submem_delta_get(delta,len,&mem_admit))return UB_STORE_R_DELTA;
 if((mem_admit.set&UB_SUBMEM_SEL)&&mem_admit.kind==UB_SUB_KIND_DEFAULT)return UB_STORE_R_DELTA;   /* sub.srt opened is no fact of the disc */
 if((mem_admit.set&UB_SUBMEM_DISC_BITS)&&!disc_memory)return UB_STORE_R_DELTA;   /* memory=off: nothing per disc is kept */
 if((mem_admit.set&(UB_SUBMEM_SEL|UB_SUBMEM_SYNC))&&!ub_sub_file_kept(mem_admit.file,sizeof mem_admit.file))return UB_STORE_R_DELTA;   /* a
                                                         * file the memory cannot keep: refused before any revision */
 return 0;
}
/* Apply the event in this order: SEL, then SYNC, then DISPLAY, then LAST_DIR. Every unit of
 * the delta is staged and gets a new revision, whether or not RAM had the value (the stick the save reads may not). */
static unsigned mem_admit_apply(void *user,struct ub_store_cover cover[UB_STORE_COVER_MAX]){
 const struct ub_submem_delta *d=&mem_admit;const char *id=d->disc_id;unsigned n=0,file=0;
 (void)user;
 if(d->set&UB_SUBMEM_SEL){
  /* a chosen file is the disc's file; the remembered file opened only moves its entry up */
  if(disc_learn_selection(&memory,id,d->kind,d->file)){
   sub_unsaved_note(&mem_unsaved,&memory,id,d->kind==UB_SUB_KIND_REMEMBERED?SUB_CHG_ORDER:SUB_CHG_FILE);
   if(d->kind==UB_SUB_KIND_CHOSEN)ub_log(ID,UB_INFO,"disc %.8s: remembering %s",id,d->file);
  }
  if(d->kind==UB_SUB_KIND_CHOSEN)file=1;else mem_cover(cover,&n,id,MEM_U_ORDER);
 }
 if(d->set&UB_SUBMEM_SYNC){
  if(disc_learn_sync(&memory,id,d->file,d->sync_ms)>=0){
   sub_unsaved_note(&mem_unsaved,&memory,id,SUB_CHG_FILE|SUB_CHG_SYNC);   /* the user's own D */
   ub_log(ID,UB_INFO,"disc %.8s: synchronization %+d ms for %s",id,(int)d->sync_ms,d->file);
  }
  file=1;
 }
 if(file)mem_cover(cover,&n,id,MEM_U_FILE);
 if(d->set&UB_SUBMEM_DISPLAY){
  if(disc_learn_display(&memory,id,d->display))ub_log(ID,UB_INFO,"disc %.8s: external subtitles %s",id,d->display?"On":"Off (kept for this disc)");
  sub_unsaved_note(&mem_unsaved,&memory,id,SUB_CHG_DISPLAY);
  mem_cover(cover,&n,id,MEM_U_DISPLAY);
 }
 if(d->set&UB_SUBMEM_LAST_DIR){
  if(strcmp(d->last_dir,memory.last_dir))ub_log(ID,UB_INFO,"subtitle browser will start in %s",d->last_dir);
  snprintf(memory.last_dir,sizeof memory.last_dir,"%s",d->last_dir);sub_unsaved_dir(&mem_unsaved,d->last_dir);
  mem_cover(cover,&n,"",MEM_U_LAST_DIR);
 }
 ub_ledger_stage(&mem_ledger,0,0);   /* dirty (the store marks the domain changed with the delta's urgency) */
 return n;
}
static int mem_covered(void *user,const struct ub_store_cover *c,unsigned n){(void)user;return rev_covered(&mem_revs,c,n);}
static void memory_start(void){
 ub_ledger_init(&mem_ledger,&mem_unit,1);
 memset(&mem_domain,0,sizeof mem_domain);
 mem_domain.id=UB_STORE_D_SUBMEM;mem_domain.kind=UB_STORE_K_OVERLAY;mem_domain.target=UB_UFS_STICK_PREFIX "sub/" UB_SUB_MEMORY_NAME;
 mem_domain.max_bytes=UB_STORE_DOMAIN_MAX;mem_domain.debounce_ms=(uint32_t)SAVE_DEBOUNCE_MS;
 mem_domain.freeze=mem_freeze;mem_domain.compose=mem_compose;
 mem_domain.admit_check=mem_admit_check;mem_domain.admit_apply=mem_admit_apply;mem_domain.covered=mem_covered;
 if(ub_engage_domain(&mem_domain,mem_event))ub_log(ID,UB_ALWAYS,"subtitle memory is kept in RAM only (no store)");
}
/* Every tick (the "load event" part): a playback that ended makes pending changes NOW. */
static void memory_tick(void){
 unsigned long long now=ub_now_ms();
 if(engine_seen_ms&&now-engine_seen_ms>2000){engine_seen_ms=0;if(ub_ledger_dirty(&mem_ledger,0))ub_engage_changed(UB_STORE_D_SUBMEM,UB_STORE_NOW);}
}
static uint32_t disc_seed(void){
 return ub_pref_seed(disc_pref.pending&1?disc_pref.next[0]:disc_pref.config[0],
                     disc_pref.pending&2?disc_pref.next[1]:disc_pref.config[1]);
}
static int disc_plan(struct ub_part *p,struct ub_plan_builder *b,const char *sha){
 (void)p;(void)sha;
 return !ub_plan_param(b,"ub_disc",disc_seed());
}
/* One absolute value per field per core tick, even across a child exit. */
static void disc_stage(void){
 for(unsigned i=0;i<2;i++)if((disc_pref.pending&(1u<<i))&&
    ub_config_stage(&options[DISC_POSITION+i],disc_pref.next[i],UB_STORE_NOW,0))
  disc_pref.pending&=~(1u<<i);
}
/* ---- the encoding chosen per file: the ENCODINGS domain (encoding_memory.h) ----
 * sub/ub820_encodings.cfg on the stick. encodings is the stick's file as last viewed with this run's choices on top;
 * enc_unsaved this run's choices no stick has yet (the overlay; a flush lays its frozen copy on a fresh read of the
 * file). The producer is bdplay's controller (STORE_STAGE_ENC, once TEXT read the file that way); the consumer is
 * the same controller, which asks STORE_GET(ENCODINGS, key) before it starts TEXT (enc_lookup): no copy in /tmp. */
static struct enc_memory encodings,enc_unsaved,enc_frozen;
static struct ub_ledger_unit enc_unit;
static struct ub_ledger enc_ledger;
static struct ub_store_domain enc_domain;
/* the stick's file with these choices on top (oldest first: the newest ends first) */
static void enc_compose_into(struct enc_memory *out,const struct enc_memory *file,const struct enc_memory *u){
 *out=*file;
 for(unsigned i=u->count;i-->0;)(void)enc_memory_put(out,u->e[i].key,u->e[i].enc);
}
static void enc_freeze_one(void *user,unsigned i){(void)user;(void)i;enc_frozen=enc_unsaved;memset(&enc_unsaved,0,sizeof enc_unsaved);}
/* as mem_settled_delta: SAVED retires the frozen choices, else they go back under the newer ones */
static void enc_settled_delta(int saved){
 static struct enc_memory merged;
 if(saved!=UB_STORE_SAVED){enc_compose_into(&merged,&enc_frozen,&enc_unsaved);enc_unsaved=merged;}
 memset(&enc_frozen,0,sizeof enc_frozen);
}
static uint32_t enc_freeze(void *user){(void)user;return ub_ledger_freeze(&enc_ledger,enc_freeze_one,0);}
static int enc_parse_bytes(struct enc_memory *into,const uint8_t *b,uint32_t n){
 static char text[64*1024+1];
 memset(into,0,sizeof *into);
 if(n>=sizeof text)return -1;
 memcpy(text,b,n);text[n]=0;
 if(n)enc_memory_parse(into,text);
 into->known=1;
 if(into->rejected)ub_log(ID,UB_ALWAYS,"sub/%s: %u malformed line(s) ignored",UB_ENC_MEMORY_NAME,into->rejected);
 return 0;
}
static int enc_compose(void *user,uint32_t mark,const uint8_t *base,uint32_t n,int source,uint8_t *out,uint32_t cap,uint32_t *used){
 static struct enc_memory file,merged;size_t k;(void)user;(void)mark;
 if(enc_parse_bytes(&file,base,n))return -1;
 enc_compose_into(&merged,&file,&enc_frozen);
 if(!(k=enc_memory_format(&merged,(char *)out,cap)))return -1;
 *used=(uint32_t)k;
 return source==UB_STORE_SRC_TARGET&&merged.count==file.count&&!memcmp(merged.e,file.e,merged.count*sizeof *merged.e)?1:0;
}
static void enc_event(void *user,const struct ub_store_event *ev){
 static struct enc_memory file;
 (void)user;
 if(ev->kind==UB_STORE_EV_DOMAIN_SETTLED){
  ub_ledger_settled(&enc_ledger,ev->u.settled.mark,ev->u.settled.saved,ev->u.settled.reason,ev->u.settled.media_gen);
  if(ev->u.settled.mark)enc_settled_delta(ev->u.settled.saved);
  return;
 }
 if(ev->kind==UB_STORE_EV_DOMAIN_VIEWED&&!ev->u.view.media_gen){
  /* the stale notice: the stick's part is withdrawn now; this run's own choices stay; the new
   * stick's view follows */
  static struct enc_memory empty;
  memset(&empty,0,sizeof empty);
  enc_compose_into(&encodings,&empty,&enc_frozen);enc_compose_into(&encodings,&encodings,&enc_unsaved);encodings.known=0;
  return;
 }
 if(ev->kind!=UB_STORE_EV_DOMAIN_VIEWED||enc_parse_bytes(&file,ev->u.view.bytes,ev->u.view.n))return;
 enc_compose_into(&encodings,&file,&enc_frozen);enc_compose_into(&encodings,&encodings,&enc_unsaved);encodings.known=1;
}
static struct ub_enc_delta enc_admit;
static int enc_admit_check(void *user,const uint8_t *delta,uint16_t len,const struct ub_bus_media_ref *origin){
 (void)user;(void)origin;
 if(ub_enc_delta_get(delta,len,&enc_admit))return UB_STORE_R_DELTA;
 if(!ub_enc_name(enc_admit.enc))return UB_STORE_R_DELTA;   /* a choice the stick's file cannot name (a newer build's): applied by TEXT, not kept */
 return 0;
}
/* in the view and the overlay at once; on the stick with the next flush */
static unsigned enc_admit_apply(void *user,struct ub_store_cover cover[UB_STORE_COVER_MAX]){
 (void)user;
 (void)enc_memory_put(&encodings,enc_admit.key,enc_admit.enc);(void)enc_memory_put(&enc_unsaved,enc_admit.key,enc_admit.enc);
 ub_ledger_stage(&enc_ledger,0,0);
 ub_log(ID,UB_INFO,"encoding %s kept for a subtitle file",ub_enc_name(enc_admit.enc));
 cover[0].unit=rev_unit(ENC_TAG,enc_admit.key,32,0);cover[0].revision=rev_bump(&enc_revs,cover[0].unit);
 return 1;
}
static int enc_covered(void *user,const struct ub_store_cover *c,unsigned n){(void)user;return rev_covered(&enc_revs,c,n);}
/* STORE_GET(ENCODINGS, key) (pure): the view with this run's choices on top while it is current, else this run's
 * choices alone (a V_NOT_CURRENT answer still carries them); 4 bytes, or none for a key never chosen */
static int enc_lookup(void *user,const uint8_t *key,uint16_t key_len,int current,uint8_t *out,uint16_t cap){
 const struct enc_memory *m[2];unsigned k=0;
 (void)user;
 if(key_len!=32u||cap<UB_ENC_GET_VALUE_BYTES)return -1;
 if(current)m[k++]=&encodings;
 else{m[k++]=&enc_unsaved;m[k++]=&enc_frozen;}
 for(unsigned i=0;i<k;i++){
  int at=enc_memory_find(m[i],key);
  if(at>=0){ub_bus_put32(out,m[i]->e[at].enc);return (int)UB_ENC_GET_VALUE_BYTES;}
 }
 return 0;
}
static void enc_start(void){
 ub_ledger_init(&enc_ledger,&enc_unit,1);
 memset(&enc_domain,0,sizeof enc_domain);
 enc_domain.id=UB_STORE_D_ENCODINGS;enc_domain.kind=UB_STORE_K_OVERLAY;enc_domain.target=UB_UFS_STICK_PREFIX "sub/" UB_ENC_MEMORY_NAME;
 enc_domain.max_bytes=64u*1024u;enc_domain.freeze=enc_freeze;enc_domain.compose=enc_compose;enc_domain.lookup=enc_lookup;
 enc_domain.admit_check=enc_admit_check;enc_domain.admit_apply=enc_admit_apply;enc_domain.covered=enc_covered;
 if(ub_engage_domain(&enc_domain,enc_event))ub_log(ID,UB_ALWAYS,"encodings are kept in RAM only (no store)");
}
/* ---- TEXT mode: the engine library and the handoff (engines/text_handoff.h) ---- */
/* The handoff each bdplay TEXT session reads (written only when it changes). */
static void text_globals(void){
 static struct ub_text_handoff last;static int lib_state;
 struct ub_text_handoff h;char path[UB_TEXT_PATH_BYTES];
 if(lib_state<=0){
  if(ub_text_publish_library(UB_TEXT_DIR,ub_library_subtext_file,ub_library_subtext,ub_library_subtext_size,ub_library_subtext_sha256,path,sizeof path)){
   if(!lib_state--)ub_log(ID,UB_ALWAYS,"the text subtitle engine could not be written to RAM; .srt files cannot be shown (.sup can)");
   return;
  }
  lib_state=1;
 }
 /* the look itself is the Subtitle Configurator's, on the STYLE topic (style_owner.h): bdplay's
  * controller reads it and hands it to the engine by generation: no copy here */
 snprintf(path,sizeof path,"%s/%s",UB_TEXT_DIR,ub_library_subtext_file);
 ub_text_handoff_make(&h,text_renderer,path,ub_library_subtext_sha256,ub_library_subtext_size,disc_style.font_percent,disc_style.bottom_align,0);
 if(!memcmp(&h,&last,sizeof h))return;
 if(ub_br_private_write(UB_TEXT_HANDOFF,&h,sizeof h)){ub_log(ID,UB_ALWAYS,"TEXT handoff not written; retrying");return;}
 last=h;
 ub_log(ID,UB_ALWAYS,"text engine %s published (%u bytes); the look follows the STYLE topic",ub_library_subtext_file,h.library_bytes);
}
/* apl_meda_bdplay's launch plan: the engine payload (added by the core).
 * libubsubtext needs no plan unit: text_globals publishes it with
 * the handoff, whose SHA-256 the payload checks itself before dlopen from its own
 * thread. The clock lane takes its precision setting from precision_on in
 * the start-up hint. */
static int engine_plan(struct ub_part *p,struct ub_plan_builder *b,const char *sha){
 (void)p;(void)b;(void)sha;
 text_globals();
 return 1;
}
/* apl_meda_dvdv's launch plan: as bdplay's, and the X bridge its presenter opens (present/x_bridge.c,
 * davex_x_late.h) written to RAM first, so a process started from this plan finds it. Written once; if it cannot
 * be, the presenter logs the loader's reason and stays without a window (said here once). */
static int dvd_engine_plan(struct ub_part *p,struct ub_plan_builder *b,const char *sha){
 static int bridge_state;char path[UB_TEXT_PATH_BYTES];
 if(bridge_state<=0){
  if(ub_text_publish_library(UB_TEXT_DIR,UB_X_BRIDGE_FILE,ub_asset_external_subtitles_x_bridge,ub_asset_external_subtitles_x_bridge_size,
                             ub_asset_external_subtitles_x_bridge_sha256,path,sizeof path)){
   if(!bridge_state--)ub_log(ID,UB_ALWAYS,"the DVD presenter's X bridge could not be written to RAM: no subtitle can be shown on a DVD");
  }else bridge_state=1;
 }
 return engine_plan(p,b,sha);
}

/* ---- the disc's identity ----------------------------------------
 * ub_disc_id() and ub_dvd_disc_id() read the optical disc, so they run in the module's pass and 1 s step whenever
 * a disc root appears or changes in the mount table, never in a bus handler: the hint's handler compares the mount
 * table (procfs, RAM) with the key the identities were computed for and answers BUSY(100 ms) while it is not. key:
 * the disc lines of the mount table (udf, iso9660 or /mnt/odd) when the identities were computed, 0 none mounted;
 * per kind, state 0 not computed, 1 identified, -1 none or failed. Which kind a playback's disc has is the player's
 * fact: the requester's authenticated role (apl_meda_bdplay: a Blu-ray's identity, apl_meda_dvdv: a DVD's), never
 * the disc's files. A tray cycle takes seconds, so the 1 s step sees the table without the disc between two discs
 * at the same mount point. Only the disc memory needs it (memory=off: none). */
#ifndef UB_SUB_MOUNTS
#define UB_SUB_MOUNTS "/proc/mounts"
#endif
enum { DISC_BD, DISC_DVD, DISC_KINDS };
static struct { uint32_t key; int state[DISC_KINDS]; char id[DISC_KINDS][33]; } disc_cache;
static struct { uint32_t key; int state; char title[128]; } disc_title_cache;
enum { OS_WORK_NONE, OS_WORK_SEARCH, OS_WORK_LANGUAGES, OS_WORK_DOWNLOAD };
extern const unsigned char ub_os_curl_worker_elf[];
extern const size_t ub_os_curl_worker_elf_size;
static struct {
 pid_t pid;
 int fd;
 unsigned kind, pending, sequence;
 uint32_t download_id, search_pending_seq, search_result_seq;
 char temp[UB_UFS_PATH_MAX + 1u],worker_path[UB_UFS_PATH_MAX + 1u];
 int worker_ready;
 char title[UB_OS_TITLE_BYTES], language[UB_OS_LANGUAGE_BYTES];
 char work_title[UB_OS_TITLE_BYTES], work_language[UB_OS_LANGUAGE_BYTES];
 char result_title[UB_OS_TITLE_BYTES], result_language[UB_OS_LANGUAGE_BYTES];
 char result_message[256],languages_message[256];
 int result_state,result_error;
 struct ub_os_result results[UB_OS_RESULTS_MAX];
 unsigned result_count;
 int languages_state,languages_error;
 struct ub_os_language languages[UB_OS_LANGUAGES_MAX];
 unsigned language_count;
} os;
static struct {
 struct ub_engage_job hook;
 struct ub_bus_ref ref;
 uint32_t file_id, job_id;
 int active, exists;
 char filename[UB_OS_FILENAME_COMPONENT_BYTES];
 char source[UB_UFS_PATH_MAX + 1u];
 char probe[UB_UFS_PATH_MAX + 1u];
 char destination[UB_UFS_PATH_MAX + 1u];
} os_download;
static unsigned disc_kind_of(uint32_t role){return role==UB_BUS_ROLE_DVDV?DISC_DVD:DISC_BD;}   /* CTL: diagnostic, BD */
static uint32_t disc_mount_key(void){
 static char text[16384];
 char *line,*save,dev[200],dir[200],type[40];uint32_t h=2166136261u;int any=0;
 if(ub_read_file(UB_SUB_MOUNTS,text,sizeof text)<0)return 0;
 for(line=strtok_r(text,"\n",&save);line;line=strtok_r(0,"\n",&save)){
  if(sscanf(line,"%199s %199s %39s",dev,dir,type)!=3)continue;
  if(strcmp(type,"udf")&&strcmp(type,"iso9660")&&strcmp(dir,"/mnt/odd"))continue;
  for(const char *c=line;*c;c++){h^=(unsigned char)*c;h*=16777619u;}
  h^=0xffu;h*=16777619u;any=1;
 }
 return any?(h?h:1u):0u;
}
/* the handler's question: the identity of this kind it would answer is not the mounted disc's (yet) */
static int disc_cache_pending(unsigned kind){return disc_memory&&(!disc_cache.state[kind]||disc_mount_key()!=disc_cache.key);}
static int disc_title_pending(void){return !disc_title_cache.state||disc_mount_key()!=disc_title_cache.key;}
/* Cache the volume label independently of disc memory, then compute both playback identities when memory is enabled. */
static void disc_cache_step(void){
 static const char *const name[DISC_KINDS]={"Blu-ray","DVD"};
 char root[200];uint32_t key;unsigned long long began;
 key=disc_mount_key();
 if(!disc_title_cache.state||key!=disc_title_cache.key){
  disc_title_cache.key=key;disc_title_cache.state=-1;disc_title_cache.title[0]=0;
  if(key&&((ub_disc_root(root,sizeof root)||ub_dvd_disc_root(root,sizeof root))&&
           !ub_disc_title(root,disc_title_cache.title,sizeof disc_title_cache.title)))
   disc_title_cache.state=1;
 }
 if(!disc_memory){memset(&disc_cache,0,sizeof disc_cache);return;}
 if(disc_cache.state[DISC_BD]&&disc_cache.state[DISC_DVD]&&key==disc_cache.key)return;
 memset(&disc_cache,0,sizeof disc_cache);disc_cache.key=key;
 for(unsigned k=0;k<DISC_KINDS;k++){
  char *id=disc_cache.id[k];
  disc_cache.state[k]=-1;
  if(!key)continue;
  began=ub_now_ms();
  if((k==DISC_BD?ub_disc_root(root,sizeof root)&&!ub_disc_id(root,id):ub_dvd_disc_root(root,sizeof root)&&!ub_dvd_disc_id(root,id))&&
     sub_disc_id_ok(id)){
   disc_cache.state[k]=1;ub_log(ID,UB_INFO,"%s disc %.8s (%s, %llu ms)",name[k],id,root,ub_now_ms()-began);
  }else id[0]=0;
 }
 if(key&&disc_cache.state[DISC_BD]!=1&&disc_cache.state[DISC_DVD]!=1)
  ub_log(ID,UB_INFO,"no Blu-ray or DVD identifier for the mounted disc; disc memory inactive");
}
static void disc_step(struct ub_part *p,struct ub_target *t){(void)p;(void)t;disc_cache_step();}

/* ---- the start-up hint (SYS_BDPLAY_HINT) ------------------------------------------
 * What bdplay's controller starts a playback with, composed in RAM from this module's state: the disc memory's
 * view (the stick that is in only, memory_current), the disc's identity (disc_cache), the options. The
 * controller writes play_dat's start bytes from it at the natural Open; engage writes no play_dat. */
static void hint_compose(struct ub_bdplay_hint *h,uint32_t life_gen,unsigned kind){
 int entry=-1;
 memset(h,0,sizeof *h);
 memory_current();
 h->life_gen=life_gen;h->start_on=1;
 h->start_position=disc_style.position;h->start_size=disc_style.size;h->precision_on=precision!=0;
 /* the level the engines start with (the CONFIG key GREEN saves): bit 3 */
 if(brightness_config>=0&&brightness_config<=100){h->brightness_percent=(uint32_t)brightness_config;h->known|=UB_HINT_K_BRIGHTNESS;}
 if(memory.known)h->known|=UB_HINT_K_SUBMEM;
 if(ub_menu_known_at_start())h->known|=UB_HINT_K_CONFIG;
 if(memory.last_dir[0]&&strlen(memory.last_dir)<=UB_HINT_PATH_LIMIT){h->disc_flags|=UB_HINT_D_START_DIR;snprintf(h->start_dir,sizeof h->start_dir,"%s",memory.last_dir);}
 if(disc_memory&&disc_cache.state[kind]==1){
  const char *id=disc_cache.id[kind];
  memcpy(h->disc_id,id,sizeof h->disc_id);h->known|=UB_HINT_K_DISC;h->disc_flags|=UB_HINT_D_MEMORY;
  entry=sub_memory_find(&memory,id);
  /* the disc's On/Off: play_dat b5 of this playback's start write; no entry: On */
  h->start_on=disc_display_on(&memory,id);
 }
 if(entry>=0&&memory.disc[entry].path[0]&&strlen(memory.disc[entry].path)<=UB_HINT_PATH_LIMIT){
  const struct sub_disc *d=&memory.disc[entry];
  h->disc_flags|=UB_HINT_D_AUTOLOAD;snprintf(h->autoload,sizeof h->autoload,"%s",d->path);
  /* play_dat b3 as the controller keeps it (sync_playdat_mirror): the nearest seconds of D (no window edit is
   * open at a playback's start); b4 0 */
  h->sync_ms=d->sync_ms;h->start_sync=ub_sync_legacy(d->sync_ms);h->start_code=0;
 }
}

/* ---- Initial On: the native autostart lane, once per bdplay incarnation ------
 * One record per incarnation (pid, birth), created by whichever comes first, the core's scan of the engine's
 * target or a hint request from that peer (a request can come before the scan), and kept here, not by a bus
 * session. gen_seen: the highest life_gen any hint request of that incarnation carried (claim or refresh).
 *   NONE   gen_seen >= 1: an Open already ran in that process (before this engage, or an rc 3 Open): DONE.
 *          Else the post (the stock gate 0x43504 through /proc/<pid>/mem, then 0xb233 with evtSend): POSTED,
 *          gen_at_post = gen_seen.
 *   POSTED evtSend exited nonzero (positive evidence the event did not run): NONE again, at most 15 posts. An
 *          event of unknown outcome is never followed by another while its effect may come: no evidence within
 *          UB_ION_EVIDENCE_MS ends it (one ALWAYS line), because a second post could start a second stock Open.
 *   DONE   loaded reads 1, or a hint request with Open evidence and life_gen > gen_at_post (an Open the event can
 *          have caused), or the records above; never again for that incarnation (SessionEnd(1) included).
 * A CTL request is diagnostic and never evidence. Known limit: an engage restarted while bdplay
 * lives with loaded 0 may post once before bdplay's refresh arrives; that starts at most one stock Open. */
#define UB_ION_RECORDS 4u
#define UB_ION_EVIDENCE_MS 10000u
#define UB_ION_POSTS_MAX 15
#ifndef UB_ION_NOW
#define UB_ION_NOW() ub_now_ms()
#endif
enum { ION_NONE=0, ION_POSTED=1, ION_DONE=2 };
static struct ion { int pid; unsigned long long born,posted_at; int state,posts,gate_fails; uint32_t gen_seen,gen_at_post,touched; } ion[UB_ION_RECORDS];
static uint32_t ion_clock;
static const char *const ion_state_names[]={"none","posted","done"};
/* the record of an incarnation; a new one replaces the least recently used */
static struct ion *ion_find(int pid,unsigned long long born){
 for(unsigned i=0;i<UB_ION_RECORDS;i++)if(ion[i].pid==pid&&ion[i].born==born)return &ion[i];
 return 0;
}
static struct ion *ion_of(int pid,unsigned long long born){
 struct ion *r=&ion[0];
 for(unsigned i=0;i<UB_ION_RECORDS;i++){
  if(ion[i].pid==pid&&ion[i].born==born){r=&ion[i];goto found;}
  if(ion[i].touched<r->touched)r=&ion[i];
 }
 memset(r,0,sizeof *r);r->pid=pid;r->born=born;
found:
 if(!++ion_clock)ion_clock=1;
 r->touched=ion_clock;return r;
}
static void ion_done(struct ion *r,const char *why){
 if(r->state==ION_DONE)return;
 r->state=ION_DONE;
 ub_log(ID,UB_INFO,"automatic subtitle start for process %d: %s",r->pid,why);
}
/* a hint request of role BDPLAY from incarnation (pid, born): its generation and whether it claims an Open */
static void ion_evidence(int pid,unsigned long long born,uint32_t life_gen,int open){
 struct ion *r=ion_of(pid,born);
 if(life_gen>r->gen_seen)r->gen_seen=life_gen;
 if(r->state==ION_NONE&&r->gen_seen>=1)ion_done(r,"an Open already ran in that process");
 else if(r->state==ION_POSTED&&open&&life_gen>r->gen_at_post)ion_done(r,"the player's Open came");
}

/* The evtSend child posts to the vendor EV queue, not to one PID, so a single
 * slot serves every bdplay instance. It is never waited for: later ticks reap
 * it with WNOHANG, and no second load event starts while it runs. The engine
 * step polls it while its playback runs; the "load event" part (no process,
 * so it runs on every tick) polls it otherwise, e.g. after STOP ended that
 * playback. A result belongs to the instance that sent the event. */
#define EVT_DEADLINE 5
enum { EVT_OK, EVT_UNKNOWN, EVT_FAILED };
static pid_t evt_child;static int evt_ticks,evt_polled,evt_owner,evt_result;
static unsigned long long evt_owner_born;
static void evt_poll(void){
 int code=0,rc;
 evt_polled=1;
 if(!evt_child)return;
 rc=evt_reap(evt_child,&code);
 if(!rc){
  if(++evt_ticks==EVT_DEADLINE){kill(evt_child,SIGKILL);ub_log(ID,UB_ALWAYS,"Initial subtitle load event did not finish; stopped");}
  return;
 }
 if(rc<0||code<0){evt_result=EVT_UNKNOWN;ub_log(ID,UB_ALWAYS,"Initial subtitle load event result unknown; no second event while it may still take effect");}
 else if(code){evt_result=EVT_FAILED;ub_log(ID,UB_ALWAYS,"Initial subtitle load event failed");}
 else evt_result=EVT_OK;
 evt_child=0;evt_ticks=0;
}
/* Results belong to the playback that sent the event, including when the
 * every-tick part reaped the child after STOP: EVT_FAILED takes that record back to NONE. */
static int evt_busy(void){
 evt_poll();
 if(!evt_child&&evt_owner){
  struct ion *r=ion_find(evt_owner,evt_owner_born);
  if(r&&evt_result==EVT_FAILED&&r->state==ION_POSTED)r->state=ION_NONE;
  evt_owner=0;
 }
 return evt_child!=0;
}
static void evt_step(struct ub_part *p,struct ub_target *t){
 (void)p;(void)t;
 if(!evt_polled)(void)evt_busy();
 evt_polled=0;
 memory_tick();disc_stage();
}
/* Initial On of the target's incarnation (above). Nothing here waits: a running child defers to a later tick. */
static void initial_on_step(struct ub_target *t){
 struct ion *r=ion_find(t->pid,t->born);unsigned char loaded=0;pid_t child;
 /* 10 s without evidence ends it whatever the child and the loaded byte do (a running or unreapable evtSend, an
  * unreadable /proc): checked first */
 if(r&&r->state==ION_POSTED&&UB_ION_NOW()-r->posted_at>=UB_ION_EVIDENCE_MS){r->state=ION_DONE;ub_log(ID,UB_ALWAYS,"automatic subtitle start not observed");}
 if(evt_busy())return;
 r=ion_of(t->pid,t->born);
 if(r->state==ION_DONE)return;
 if(mem_read(t->pid,LOADED_ADDR,&loaded,1))return;
 if(loaded){ion_done(r,"an engine is loaded");return;}
 if(r->state==ION_POSTED)return;   /* its 10 s are checked above */
 if(r->gen_seen>=1){ion_done(r,"an Open already ran in that process");return;}
 if(r->posts>=UB_ION_POSTS_MAX){r->state=ION_DONE;ub_log(ID,UB_ALWAYS,"Initial subtitle load event failed %d times; automatic subtitle startup skipped",r->posts);return;}
 if(mem_write_u32(t->pid,GATE_ADDR,1)){
  if(++r->gate_fails>=UB_ION_POSTS_MAX){r->state=ION_DONE;ub_log(ID,UB_ALWAYS,"Initial subtitle gate unavailable; automatic subtitle startup skipped");}
  else ub_log(ID,UB_ALWAYS,"Initial subtitle gate unavailable; load event deferred");
  return;
 }
 child=evt_start(evt_load_argv);r->posts++;
 if(child<0){ub_log(ID,UB_ALWAYS,"Initial subtitle load event failed");return;}   /* not sent: NONE, tried again */
 evt_child=child;evt_ticks=0;evt_owner=t->pid;evt_owner_born=t->born;evt_result=EVT_OK;
 r->state=ION_POSTED;r->posted_at=UB_ION_NOW();r->gen_at_post=r->gen_seen;
}

/* A new engine instance, first seen by the helper (its hooks have been live since its first instruction): this
 * process's learning state from nothing, the disc it plays (the cached identity of the kind its part states: a
 * Blu-ray's for apl_meda_bdplay, a DVD's for apl_meda_dvdv). The remembered file of the disc moves up in the memory. */
static void engine_instance(struct ub_target *t,unsigned kind){
 int entry;
 engine_pid=t->pid;engine_born=t->born;
 disc_cur[0]=0;
 memory_current();
 if(!memory.known)ub_log(ID,UB_INFO,"sub/%s not read yet; this playback starts without it",UB_SUB_MEMORY_NAME);
 if(disc_memory){
  disc_cache_step();
  if(disc_cache.state[kind]==1){
   memcpy(disc_cur,disc_cache.id[kind],sizeof disc_cur);
   entry=sub_memory_find(&memory,disc_cur);
   ub_log(ID,UB_INFO,"disc %.8s plays%s",disc_cur,entry>=0?": remembered subtitle file":"");
   if(entry>=0&&memory.disc[entry].path[0]&&sub_memory_front(&memory,(unsigned)entry))
    sub_unsaved_note(&mem_unsaved,&memory,disc_cur,SUB_CHG_ORDER); /* saved with the next change */
  }else ub_log(ID,UB_INFO,"no %s identifier for this playback; disc memory inactive",kind==DISC_DVD?"DVD":"Blu-ray");
 }
 text_globals();
}
/* Initial On is established once per playback process; subsequent Off/On belongs to the custom menu. */
static void engine_step(struct ub_part *p,struct ub_target *t){
 (void)p;
 if(t->pid!=engine_pid||t->born!=engine_born)engine_instance(t,DISC_BD);   /* apl_meda_bdplay's part */
 engine_seen_ms=ub_now_ms();
 text_globals();   /* a Classic size the look changed: in the handoff for TEXT's next session */
 initial_on_step(t);
}

/* apl_meda_dvdv's part: a new process is a new engine instance with the DVD's identity. It has no stock subtitle
 * record or loaded byte to follow (the engine keeps play_dat in its own memory) and no Initial On to establish. */
static void dvd_engine_step(struct ub_part *p,struct ub_target *t){
 (void)p;
 if(t->pid!=engine_pid||t->born!=engine_born)engine_instance(t,DISC_DVD);
 text_globals();   /* a Classic size the look changed: in the handoff for TEXT's next session */
}

/* apl_bdv normally exits between discs. The core breaker cannot distinguish
 * that from a crash, so keep this per-disc source unguarded like the engine.
 * Each new process still requires its exact firmware and validated install. */
/* every second, with or without a playback: the bundled fonts (style_owner.h style_step) */
/* OpenSubtitles networking is isolated in a short-lived child. Its private scratch file is
 * consumed only by this main-thread poller; network and USB work never run in a bus handler. */
static void os_download_finish(int32_t result);
static int os_download_submit(void);
static void os_download_store_event(struct ub_engage_job *job,const struct ub_store_event *ev);
static int os_read_body(int fd,char *out,size_t cap,size_t *used){
 struct stat st;
 size_t done=0;
 if(fstat(fd,&st)||st.st_size<=0||(uint64_t)st.st_size>cap)return -1;
 while(done<(size_t)st.st_size){
  ssize_t n=pread(fd,out+done,(size_t)st.st_size-done,(off_t)done);
  if(n<0&&errno==EINTR)continue;
  if(n<=0)return -1;
  done+=(size_t)n;
 }
 *used=done;
 return 0;
}
static void os_download_finish(int32_t result){
 if(!os_download.active)return;
 if(result==UB_BUS_OK)
  (void)ub_engage_settle(&os_download.ref,UB_BUS_O_APPLIED,UB_BUS_OK,0,(int32_t)os_download.file_id);
 else
  (void)ub_engage_settle(&os_download.ref,UB_BUS_O_REFUSED,result,0,0);
 if(os_download.source[0])unlink(os_download.source);
 memset(&os_download,0,sizeof os_download);
}
static void os_download_store_event(struct ub_engage_job *job,const struct ub_store_event *ev){
 struct ub_store *store=ub_engage_store();
 (void)job;
 if(!store||!os_download.active||ev->u.job.job_id!=os_download.job_id)return;
 if(ev->kind==UB_STORE_EV_JOB_BETWEEN){
  uint8_t cls=ev->u.job.res.op_class[0][0];
  if(cls==UB_UFS_DONE){
   os_download.exists=1;
   int rc=ub_store_continue(store,ev->u.job.job_id,UB_STORE_CONT_DONE,0,0);
   if(rc){
    ub_log(ID,UB_ALWAYS,"OpenSubtitles download: store could not finish the existence check (result %d)",rc);
    os_download_finish(UB_OS_E_STORAGE);
   }
  }else if(cls==UB_UFS_ABSENT){
   struct ub_store_op op={0};
   if(rename(os_download.source,os_download.probe)){
    ub_log(ID,UB_ALWAYS,"OpenSubtitles download: cannot stage subtitle for USB write (errno %d)",errno);
    os_download_finish(UB_OS_E_STORAGE);return;
   }
   memcpy(os_download.source,os_download.probe,strlen(os_download.probe)+1u);
   op.op=UB_UFS_OP_WRITE;op.stick=os_download.destination;op.ram=os_download.source;
   int rc=ub_store_continue(store,ev->u.job.job_id,UB_STORE_CONT_RUN,&op,1);
   if(rc){
    ub_log(ID,UB_ALWAYS,"OpenSubtitles download: store could not start the USB write (result %d)",rc);
    os_download_finish(UB_OS_E_STORAGE);
   }
  }else if(ub_store_continue(store,ev->u.job.job_id,UB_STORE_CONT_ABORT,0,0)){
   ub_log(ID,UB_ALWAYS,"OpenSubtitles download: store could not abort the existence check");
   os_download_finish(UB_OS_E_STORAGE);
  }
  return;
 }
 if(ev->kind==UB_STORE_EV_JOB_DONE){
  const struct ub_store_result *res=&ev->u.job.res;
  if(os_download.exists&&res->cls==UB_STORE_C_DURABLE){os_download_finish(UB_OS_E_EXISTS);return;}
  if(!os_download.exists&&res->cls==UB_STORE_C_DURABLE&&res->runs==2&&
     res->op_class[1][0]==UB_UFS_DONE){os_download_finish(UB_BUS_OK);return;}
  {
   unsigned run=res->runs?res->runs-1u:0u;
   ub_log(ID,UB_ALWAYS,"OpenSubtitles subtitle not saved to USB: %s (class %u, run %u, op %u, phase %u)",
          ub_store_reason_name(res->reason),res->cls,res->runs,
          res->op_class[run][0],res->op_phase[run][0]);
  }
  os_download_finish(UB_OS_E_STORAGE);
 }
}
static int os_download_submit(void){
 struct ub_store_job_spec spec={0};struct ub_store *store=ub_engage_store();
 int n,rc;
 if(!store){ub_log(ID,UB_ALWAYS,"OpenSubtitles download: USB store became unavailable");return -1;}
 if(!ub_engage_write_enabled()){ub_log(ID,UB_ALWAYS,"OpenSubtitles download: USB writes became unavailable");return -1;}
 if(!++os.sequence)os.sequence=1;
 n=snprintf(os_download.probe,sizeof os_download.probe,UB_UFS_RAM_PREFIX "oscheck_%ld_%u",
            (long)getpid(),os.sequence);
 if(n<0||(size_t)n>=sizeof os_download.probe)return -1;
 n=snprintf(os_download.destination,sizeof os_download.destination,
            UB_UFS_STICK_PREFIX "sub/%s",os_download.filename);
 if(n<0||(size_t)n>=sizeof os_download.destination||
    !ub_ufs_stick_path_ok(UB_UFS_OP_WRITE,os_download.destination))return -1;
 spec.kind=UB_STORE_J_COMPOSED;spec.run_count=2;spec.op_count=1;spec.user=&os_download.hook;
 spec.ops[0].op=UB_UFS_OP_READ;spec.ops[0].stick=os_download.destination;spec.ops[0].ram=os_download.probe;
 os_download.hook.on_event=os_download_store_event;
 rc=ub_engage_submit(&spec,&os_download.hook,&os_download.job_id);
 if(rc)ub_log(ID,UB_ALWAYS,"OpenSubtitles download: USB store refused the write job (result %d)",rc);
 return rc;
}
static int os_worker_log_failure(unsigned kind,int wait_failed,char *detail,size_t detail_cap){
 char err[256]={0};ssize_t n=pread(os.fd,err,sizeof err-1u,0);
 int failure=0;
 if(n>0){
  err[n]=0;
  for(ssize_t i=0;i<n;i++)if((unsigned char)err[i]<0x20u)err[i]=' ';
  if(strstr(err,"NTP_TIME_SYNC_FAILED:"))failure=UB_OS_E_TIME;
  else if(kind==OS_WORK_DOWNLOAD&&strstr(err,"OpenSubtitles anonymous download quota reached:"))
   failure=UB_OS_E_QUOTA;
  else if(kind==OS_WORK_DOWNLOAD&&
          (strstr(err,"HTTP 401")||strstr(err,"username and password must both be set")))
   failure=UB_OS_E_AUTH;
 }
 if(detail&&detail_cap)
  snprintf(detail,detail_cap,"%s",err[0]?err:wait_failed?"OpenSubtitles worker wait failed":
           "OpenSubtitles worker failed without details");
 if(kind==OS_WORK_LANGUAGES||kind==OS_WORK_SEARCH||kind==OS_WORK_DOWNLOAD)
  ub_log(ID,UB_ALWAYS,"OpenSubtitles %s request failed: %s",
         kind==OS_WORK_LANGUAGES?"languages":kind==OS_WORK_DOWNLOAD?"download":"search",
         err[0]?err:wait_failed?"worker wait failed":"invalid response or worker exited without details");
 return failure;
}
static int os_write_all(int fd,const void *data,size_t len){
 const unsigned char *p=data;
 while(len){
  ssize_t n=write(fd,p,len);
  if(n<0&&errno==EINTR)continue;
  if(n<=0)return -1;
  p+=(size_t)n;len-=(size_t)n;
 }
 return 0;
}
static int os_worker_materialize(unsigned sequence){
 int fd,n;
 if(os.worker_ready)return 0;
 n=snprintf(os.worker_path,sizeof os.worker_path,"/tmp/ub820_os_worker_%ld_%u",(long)getpid(),sequence);
 if(n<0||(size_t)n>=sizeof os.worker_path)return -1;
 fd=open(os.worker_path,O_WRONLY|O_CREAT|O_EXCL|O_CLOEXEC,0700);
 if(fd<0)return -1;
 if(fchmod(fd,0700)||os_write_all(fd,ub_os_curl_worker_elf,ub_os_curl_worker_elf_size)||close(fd)){
  (void)close(fd);unlink(os.worker_path);os.worker_path[0]=0;return -1;
 }
 os.worker_ready=1;
 return 0;
}
static void os_worker_start(void){
 unsigned kind=os.pending;int fd,request_pipe[2];pid_t pid;int n;
 const char *key=ub_config_external_api_key();
 const char *username=ub_config_external_username(),*password=ub_config_external_password();
 struct ub_os_worker_request request;
 if(!kind||os.pid)return;
 os.pending=OS_WORK_NONE;
 if(!key[0]){
  if(kind==OS_WORK_SEARCH)os.result_state=-1;
  else if(kind==OS_WORK_LANGUAGES)os.languages_state=-1;
  else os_download_finish(UB_OS_E_API_KEY);
  return;
 }
 if(kind==OS_WORK_SEARCH){
  os.search_result_seq=os.search_pending_seq;os.search_pending_seq=0;
  os.result_message[0]=0;
  memcpy(os.work_title,os.title,sizeof os.work_title);
  memcpy(os.work_language,os.language,sizeof os.work_language);
  memcpy(os.result_title,os.work_title,sizeof os.result_title);
  memcpy(os.result_language,os.work_language,sizeof os.result_language);
  os.result_state=0;os.result_error=0;
 }else if(kind==OS_WORK_LANGUAGES){os.languages_state=0;os.languages_error=0;os.languages_message[0]=0;}
 memset(&request,0,sizeof request);
 request.magic=UB_OS_WORKER_MAGIC;
 request.operation=kind==OS_WORK_SEARCH?UB_OS_WORKER_SEARCH:
                   kind==OS_WORK_LANGUAGES?UB_OS_WORKER_LANGUAGES:UB_OS_WORKER_DOWNLOAD;
 if(strlen(key)>=sizeof request.api_key){
  if(kind==OS_WORK_SEARCH)os.result_state=-1;
  else if(kind==OS_WORK_LANGUAGES)os.languages_state=-1;
  else os_download_finish(UB_OS_E_API_KEY);
  return;
 }
 memcpy(request.api_key,key,strlen(key)+1u);
 if(kind==OS_WORK_DOWNLOAD){
  size_t username_len=strlen(username),password_len=strlen(password);
  if(username_len>=sizeof request.username||password_len>=sizeof request.password){
   os_download_finish(UB_OS_E_AUTH);return;
  }
  memcpy(request.username,username,username_len+1u);
  memcpy(request.password,password,password_len+1u);
 }
 if(kind==OS_WORK_SEARCH){
  memcpy(request.title,os.work_title,sizeof request.title);
  memcpy(request.language,os.work_language,sizeof request.language);
 }else if(kind==OS_WORK_DOWNLOAD)request.file_id=os.download_id;
 if(!++os.sequence)os.sequence=1;
 if(kind==OS_WORK_DOWNLOAD)
  n=snprintf(os.temp,sizeof os.temp,"/tmp/ub820_osnet_%ld_%u",(long)getpid(),os.sequence);
 else
  n=snprintf(os.temp,sizeof os.temp,UB_UFS_RAM_PREFIX "osnet_%ld_%u",(long)getpid(),os.sequence);
 if(n<0||(size_t)n>=sizeof os.temp){
  if(kind==OS_WORK_SEARCH)os.result_state=-1;
  else if(kind==OS_WORK_LANGUAGES)os.languages_state=-1;
  else os_download_finish(UB_OS_E_DOWNLOAD);
  return;
 }
 fd=open(os.temp,O_RDWR|O_CREAT|O_EXCL|O_CLOEXEC,0600);
 if(fd<0){
  if(kind==OS_WORK_SEARCH)os.result_state=-1;
  else if(kind==OS_WORK_LANGUAGES)os.languages_state=-1;
  else os_download_finish(UB_OS_E_DOWNLOAD);
  return;
 }
 if(pipe(request_pipe)){
  close(fd);unlink(os.temp);os.temp[0]=0;
  if(kind==OS_WORK_SEARCH)os.result_state=-1;
  else if(kind==OS_WORK_LANGUAGES)os.languages_state=-1;
  else os_download_finish(UB_OS_E_DOWNLOAD);
  return;
 }
 if(os_write_all(request_pipe[1],&request,sizeof request)){
  close(request_pipe[0]);close(request_pipe[1]);close(fd);unlink(os.temp);os.temp[0]=0;
  if(kind==OS_WORK_SEARCH)os.result_state=-1;
  else if(kind==OS_WORK_LANGUAGES)os.languages_state=-1;
  else os_download_finish(UB_OS_E_DOWNLOAD);
  return;
 }
 close(request_pipe[1]);
 if(os_worker_materialize(os.sequence)){
  close(request_pipe[0]);close(fd);unlink(os.temp);os.temp[0]=0;
  if(kind==OS_WORK_SEARCH)os.result_state=-1;
  else if(kind==OS_WORK_LANGUAGES)os.languages_state=-1;
  else os_download_finish(UB_OS_E_DOWNLOAD);
  return;
 }
 pid=fork();
 if(pid<0){
  close(request_pipe[0]);close(fd);unlink(os.temp);os.temp[0]=0;
  unlink(os.worker_path);os.worker_path[0]=0;os.worker_ready=0;
  if(kind==OS_WORK_SEARCH)os.result_state=-1;
  else if(kind==OS_WORK_LANGUAGES)os.languages_state=-1;
  else os_download_finish(UB_OS_E_DOWNLOAD);
  return;
 }
 if(!pid){
  char *const argv[]={os.worker_path,0};
  char *const envp[]={"PATH=/usr/bin:/bin",0};
  if(dup2(request_pipe[0],STDIN_FILENO)<0||dup2(fd,STDOUT_FILENO)<0||
     ub_child_sanitize(7u)||setsid()<0)_exit(126);
  execve(os.worker_path,argv,envp);
  _exit(127);
 }
 close(request_pipe[0]);
 os.pid=pid;os.fd=fd;os.kind=kind;
 if(kind==OS_WORK_SEARCH)os.result_state=0;
 else if(kind==OS_WORK_LANGUAGES)os.languages_state=0;
}
static void os_worker_poll(void){
 static char search_body[UB_OS_SEARCH_BODY_MAX],language_body[UB_OS_LANGUAGES_BODY_MAX];
 int status=0,ok=0,too_large=0,worker_error=0;size_t used=0;pid_t waited;
 if(!os.pid)return;
 do waited=waitpid(os.pid,&status,WNOHANG);while(waited<0&&errno==EINTR);
 if(!waited)return;
 if(waited==os.pid&&WIFEXITED(status)&&WEXITSTATUS(status)==0){
  if(os.kind==OS_WORK_DOWNLOAD){
   struct stat st;
   if(!fstat(os.fd,&st)&&st.st_size>0){
    too_large=(uint64_t)st.st_size>UB_UFS_FILE_MAX;
    ok=!too_large&&(uint64_t)st.st_size<=UB_OS_SUBTITLE_MAX;
   }
  }else if(!os_read_body(os.fd,os.kind==OS_WORK_SEARCH?search_body:language_body,
                         os.kind==OS_WORK_SEARCH?sizeof search_body:sizeof language_body,&used)){
   if(os.kind==OS_WORK_SEARCH)
   ok=!ub_os_search_parse(search_body,used,os.results,UB_OS_RESULTS_MAX,&os.result_count);
   else
    ok=!ub_os_languages_parse(language_body,used,os.languages,UB_OS_LANGUAGES_MAX,&os.language_count);
  }
 }
 if(!ok&&(os.kind==OS_WORK_LANGUAGES||os.kind==OS_WORK_SEARCH||os.kind==OS_WORK_DOWNLOAD))
  worker_error=os_worker_log_failure(os.kind,waited!=os.pid,
   os.kind==OS_WORK_SEARCH?os.result_message:os.kind==OS_WORK_LANGUAGES?os.languages_message:0,
   os.kind==OS_WORK_SEARCH?sizeof os.result_message:
   os.kind==OS_WORK_LANGUAGES?sizeof os.languages_message:0);
 close(os.fd);os.fd=-1;
 if(os.worker_path[0])unlink(os.worker_path);
 os.worker_path[0]=0;os.worker_ready=0;
 if(os.kind==OS_WORK_DOWNLOAD){
  os.pid=0;os.kind=OS_WORK_NONE;
  if(ok){
   memcpy(os_download.source,os.temp,strlen(os.temp)+1u);
   os.temp[0]=0;
   if(os_download_submit())os_download_finish(UB_OS_E_STORAGE);
  }else{
   if(os.temp[0])unlink(os.temp);
   os.temp[0]=0;
   os_download_finish(worker_error?worker_error:too_large?UB_OS_E_TOO_LARGE:UB_OS_E_DOWNLOAD);
  }
  if(os.pending)ub_engage_kick(style_module());
  return;
 }
 unlink(os.temp);os.temp[0]=0;
 if(os.kind==OS_WORK_SEARCH){
  memcpy(os.result_title,os.work_title,sizeof os.result_title);
  memcpy(os.result_language,os.work_language,sizeof os.result_language);
  os.result_state=ok?1:-1;os.result_error=ok?0:worker_error?worker_error:UB_OS_E_NETWORK;
 }
 else{os.languages_state=ok?1:-1;os.languages_error=ok?0:worker_error?worker_error:UB_OS_E_NETWORK;}
 os.pid=0;os.kind=OS_WORK_NONE;
 if(os.pending)ub_engage_kick(style_module());
}

/* every second: the engine library published before any bdplay runs (the user fonts' checker loads it) */
static void look_step(struct ub_part *p,struct ub_target *t){text_globals();style_step(p,t);os_worker_poll();}
static struct ub_part parts[]={
 {"precise clock","apl_bdv",UB_SHA256_APL_BDV,&ub_payload_external_subtitles_precision_source,0,0,0,{0},0,0,precision_plan},
 {"engine","apl_meda_bdplay",UB_SHA256_APL_MEDA_BDPLAY,&ub_payload_external_subtitles_engine,0,0,engine_step,{0},0,0,engine_plan},
 {"dvd engine","apl_meda_dvdv",UB_SHA256_APL_MEDA_DVDV,&ub_payload_external_subtitles_dvd_engine,0,0,dvd_engine_step,{0},0,0,dvd_engine_plan},
 {"native rows","apl_dispsrv",UB_SHA256_APL_DISPSRV,0,0,0,native_step,{0},0,0,0},
 {"english text","apl_dispsrv",UB_SHA256_APL_DISPSRV,&ub_payload_external_subtitles_native_text,1,english_prepare,english_step,{0},0,0,0},
 {"load event",0,0,0,0,0,evt_step,{0},0,0,0}, /* after the engine: see evt_poll */
 {"subtitle look",0,0,0,0,0,look_step,{0},0,0,0},
 {"native disc subtitles","apl_bdv",UB_SHA256_APL_BDV,&ub_payload_external_subtitles_disc,0,0,0,{0},0,0,disc_plan},
 {"disc identity",0,0,0,0,0,disc_step,{0},0,0,0},   /* every second: the mounted disc's identity for the hint */
};
/* an older modules.cfg's text_renderer=native or shadow: own, said once */
static void text_renderer_retire(void){
 if(text_renderer!=UB_TEXT_OWN){ub_log(ID,UB_ALWAYS,"text_renderer=%s is retired: subtitles are shown by Helper's own engine",text_renderer_names[text_renderer]);text_renderer=UB_TEXT_OWN;}
}
static int module_started;   /* start() ran: the hint answers from this module's state */
static void start(struct ub_module *m){
 (void)m;
 text_renderer_retire();
 if(ub_config_external_api_key()[0])ub_log(ID,UB_INFO,"External subtitles: OpenSubtitles API key included in build");
 else ub_log(ID,UB_ALWAYS,"External subtitles: no OpenSubtitles API key included in build (set OPENSUBTITLES_API_KEY when building)");
 ub_sys_flag(UB_SYS_F_EXTSUB,1);
 ub_sys_avail(UB_SYS_O_PICKER_VIEW,1);ub_sys_avail(UB_SYS_O_PICKER_FOLDERS,1);
 memory_start();enc_start();style_start();
 text_globals();   /* the engine library at start, not only at bdplay's launch: the user fonts' checker needs it */
 module_started=1;
}
/* SYS_BDPLAY_HINT: answered here from RAM, never with disc I/O. A request of role BDPLAY is
 * Initial On's evidence; one of role DVDV gets the DVD's identity (no Initial On: apl_meda_dvdv has no stock
 * subtitle Open to post); a CTL request is diagnostic (the Blu-ray's). While the mounted disc's identity is not computed yet
 * the module pass is kicked and the request answered BUSY(100 ms); the client asks again. A module switched off
 * or not started answers R_UNAVAILABLE ("no hint" for the controller). */
#define UB_HINT_BUSY_MS 100u
static void hint_request(struct ub_bus_call *c){
 uint16_t len=0;const uint8_t *body=ub_bus_call_body(c,&len);const struct ub_bus_peer *peer=ub_bus_call_peer(c);
 struct ub_bdplay_hint_req q;struct ub_bdplay_hint h;uint8_t out[UB_BDPLAY_HINT_BYTES];int rc=ub_bdplay_hint_req_get(body,len,&q);
 if(rc){(void)ub_bus_answer(c,rc<0&&rc!=-1?rc:UB_SYS_R_VALUE,0,0,0);return;}
 if(!module_started||!style_module()->enabled){(void)ub_bus_answer(c,UB_SYS_R_UNAVAILABLE,0,0,0);return;}
 if(peer->role==UB_BUS_ROLE_BDPLAY)ion_evidence((int)peer->pid,peer->birth,q.life_gen,(q.flags&UB_BDPLAY_HINT_F_OPEN)!=0);
 if(disc_cache_pending(disc_kind_of(peer->role))){ub_engage_kick(style_module());(void)ub_bus_busy(c,UB_HINT_BUSY_MS);return;}
 hint_compose(&h,q.life_gen,disc_kind_of(peer->role));
 ub_bdplay_hint_put(out,&h);
 (void)ub_bus_answer(c,UB_BUS_OK,0,out,sizeof out);
}
static void disc_title_request(struct ub_bus_call *c){
 uint16_t len=0;
 (void)ub_bus_call_body(c,&len);
 if(len){(void)ub_bus_answer(c,UB_SYS_R_VALUE,0,0,0);return;}
 if(!module_started||!style_module()->enabled){(void)ub_bus_answer(c,UB_SYS_R_UNAVAILABLE,0,0,0);return;}
 if(disc_title_pending()){ub_engage_kick(style_module());(void)ub_bus_busy(c,UB_HINT_BUSY_MS);return;}
 if(disc_title_cache.state!=1){(void)ub_bus_answer(c,UB_SYS_R_UNAVAILABLE,0,0,0);return;}
 (void)ub_bus_answer(c,UB_BUS_OK,0,disc_title_cache.title,(uint16_t)(strlen(disc_title_cache.title)+1u));
}
static int os_pending_is(unsigned kind,const char *title,const char *language){
 return os.pending==kind&&(kind!=OS_WORK_SEARCH||
        (!strcmp(os.title,title)&&!strcmp(os.language,language)));
}
static int os_worker_is(unsigned kind,const char *title,const char *language){
 return os.pid&&os.kind==kind&&(kind!=OS_WORK_SEARCH||
        (!strcmp(os.work_title,title)&&!strcmp(os.work_language,language)));
}
static void os_search_request(struct ub_bus_call *c){
 uint16_t len=0,n;const uint8_t *body=ub_bus_call_body(c,&len);
 uint32_t seq=ub_bus_call_seq(c);
 char title[UB_OS_TITLE_BYTES],language[UB_OS_LANGUAGE_BYTES];uint8_t reply[UB_OS_REPLY_MAX];
 if(ub_os_search_get(body,len,title,sizeof title,language,sizeof language)){
  (void)ub_bus_answer(c,UB_SYS_R_VALUE,0,0,0);return;
 }
 if(!ub_config_external_api_key()[0]){(void)ub_bus_answer(c,UB_OS_E_API_KEY,0,0,0);return;}
 if(os.result_state==1&&os.search_result_seq==seq&&
    !strcmp(os.result_title,title)&&!strcmp(os.result_language,language)){
  n=ub_os_reply_put(reply,os.results,os.result_count);
  if(n)(void)ub_bus_answer(c,UB_BUS_OK,0,reply,n);
  else (void)ub_bus_answer(c,UB_SYS_R_UNAVAILABLE,0,0,0);
  return;
 }
 if(os.result_state<0&&os.search_result_seq==seq&&
    !strcmp(os.result_title,title)&&!strcmp(os.result_language,language)){
  int32_t result=os.result_error?os.result_error:UB_OS_E_NETWORK;
  n=ub_os_error_reply_put(reply,sizeof reply,os.result_message);
  if(n){(void)ub_bus_answer(c,UB_BUS_OK,0,reply,n);return;}
  (void)ub_bus_answer(c,result,0,0,0);return;
 }
 if(!os_pending_is(OS_WORK_SEARCH,title,language)&&!os_worker_is(OS_WORK_SEARCH,title,language)&&!os.pending){
  os.pending=OS_WORK_SEARCH;
  os.search_pending_seq=seq;
  memcpy(os.title,title,sizeof os.title);memcpy(os.language,language,sizeof os.language);
 }
 if(os_pending_is(OS_WORK_SEARCH,title,language)||os_worker_is(OS_WORK_SEARCH,title,language)||
    os.pending||os.pid){
  ub_engage_kick(style_module());(void)ub_bus_busy(c,UB_HINT_BUSY_MS);return;
 }
 (void)ub_bus_answer(c,UB_SYS_R_UNAVAILABLE,0,0,0);
}
static void os_languages_request(struct ub_bus_call *c){
 uint16_t len=0,n;const uint8_t *body=ub_bus_call_body(c,&len);unsigned page;
 uint8_t reply[UB_OS_LANG_REPLY_MAX];
 if(len!=1||!body||body[0]>=((UB_OS_LANGUAGES_MAX+UB_OS_LANG_PAGE_SIZE-1u)/UB_OS_LANG_PAGE_SIZE)){
  (void)ub_bus_answer(c,UB_SYS_R_VALUE,0,0,0);return;
 }
 page=body[0];
 if(!ub_config_external_api_key()[0]){(void)ub_bus_answer(c,UB_OS_E_API_KEY,0,0,0);return;}
 if(os.languages_state==1){
  n=ub_os_lang_reply_put(reply,page,os.languages,os.language_count,os.language_count,
                         ub_config_external_language());
  if(n)(void)ub_bus_answer(c,UB_BUS_OK,0,reply,n);
  else{
   os.languages_state=0;os.language_count=0;
   (void)ub_bus_answer(c,UB_SYS_R_VALUE,0,0,0);
  }
  return;
 }
 if(os.languages_state<0){
  int32_t result=os.languages_error?os.languages_error:UB_OS_E_NETWORK;
  n=ub_os_error_reply_put(reply,sizeof reply,os.languages_message);
  os.languages_state=0;
  os.languages_error=0;
  if(n)(void)ub_bus_answer(c,UB_BUS_OK,0,reply,n);
  else (void)ub_bus_answer(c,result,0,0,0);
  return;
 }
 if(!os.pending&&!os_worker_is(OS_WORK_LANGUAGES,0,0))os.pending=OS_WORK_LANGUAGES;
 if(os.pending||os_worker_is(OS_WORK_LANGUAGES,0,0)||os.pid){
  ub_engage_kick(style_module());(void)ub_bus_busy(c,UB_HINT_BUSY_MS);return;
 }
 (void)ub_bus_answer(c,UB_SYS_R_UNAVAILABLE,0,0,0);
}
static void os_download_request(struct ub_bus_call *c){
 uint16_t len=0;const uint8_t *body=ub_bus_call_body(c,&len);uint32_t file_id;int rc;
 const struct ub_os_result *selected=0;
 char filename[UB_OS_FILENAME_COMPONENT_BYTES];
 if(len!=4||!body){(void)ub_bus_refuse(c,UB_OS_E_DOWNLOAD);return;}
 file_id=ub_bus_get32(body);
 if(!file_id||os.result_state!=1){(void)ub_bus_refuse(c,UB_OS_E_DOWNLOAD);return;}
 for(unsigned i=0;i<os.result_count;i++)if(os.results[i].file_id==file_id){selected=&os.results[i];break;}
 if(!selected){(void)ub_bus_refuse(c,UB_OS_E_DOWNLOAD);return;}
 if(os_download.active||os.pending||os.pid){(void)ub_bus_busy(c,UB_HINT_BUSY_MS);return;}
 if(!ub_config_external_api_key()[0]){
  (void)ub_bus_refuse(c,UB_OS_E_API_KEY);return;
 }
 if(ub_os_make_filename(filename,sizeof filename,
                         selected->file_name[0]?selected->file_name:os.title,file_id)){
  ub_log(ID,UB_ALWAYS,"OpenSubtitles download refused: subtitle filename is invalid");
  (void)ub_bus_refuse(c,UB_OS_E_DOWNLOAD);return;
 }
 if(!ub_engage_store()){
  ub_log(ID,UB_ALWAYS,"OpenSubtitles download refused: USB store is unavailable");
  (void)ub_bus_refuse(c,UB_OS_E_STORAGE);return;
 }
 if(!ub_engage_write_enabled()){
  ub_log(ID,UB_ALWAYS,"OpenSubtitles download refused: USB writes are not enabled on this firmware");
  (void)ub_bus_refuse(c,UB_OS_E_STORAGE);return;
 }
 rc=ub_bus_defer(c,UB_OS_DOWNLOAD_DEFER_MS,&os_download.ref);
 if(rc==1){(void)ub_bus_busy(c,UB_HINT_BUSY_MS);return;}
 if(rc){(void)ub_bus_refuse(c,UB_OS_E_DOWNLOAD);return;}
 os_download.active=1;os_download.file_id=file_id;os.download_id=file_id;os.pending=OS_WORK_DOWNLOAD;
 memcpy(os_download.filename,filename,strlen(filename)+1u);
 ub_engage_kick(style_module());
}
/* A REPORT has no session. Use the peer authenticated at accept, even if
 * the child has since exited. Never let a late frame lower either cursor. */
static void pref_report(struct ub_module *m,struct ub_bus_call *c){
 const struct ub_bus_peer *peer=ub_bus_call_peer(c);
 uint16_t n;const uint8_t *body=ub_bus_call_body(c,&n);struct ub_sub_pref p;
 if(!module_started||!m->enabled||!peer->pid||!peer->birth||ub_pref_get(&p,peer->role,body,n))return;
 int size=p.mask==UB_PREF_SIZE;
 struct pref_cursor *cursor=size?&disc_pref.bdplay:&disc_pref.bdv;
 if(peer->birth>cursor->birth)*cursor=(struct pref_cursor){.birth=peer->birth,.pid=peer->pid};
 if(peer->birth!=cursor->birth||peer->pid!=cursor->pid)return;
 uint32_t before=disc_seed();
 for(unsigned i=0;i<2;i++)if(p.rev[i]>cursor->rev[i]){
  cursor->rev[i]=p.rev[i];
  if(size){ub_config_stage(&options[2],p.value[i],UB_STORE_NOW,0);return;}
  disc_pref.next[i]=p.value[i];disc_pref.pending|=1u<<i;
 }
 if(before!=disc_seed()){disc_pref.refresh=1;ub_engage_kick(m);}
}
static void bus_request(struct ub_module *m,struct ub_bus_call *c){
 uint16_t op=ub_bus_call_op(c)->op;
 if(op==UB_STYLE_SAVE)style_request(c);
 else if(op==UB_STYLE_GREEN_COMMIT)style_green_request(c);
 else if(op==UB_SYS_BDPLAY_HINT)hint_request(c);
 else if(op==UB_OS_DISC_TITLE)disc_title_request(c);
 else if(op==UB_OS_SEARCH)os_search_request(c);
 else if(op==UB_OS_DOWNLOAD)os_download_request(c);
 else if(op==UB_OS_LANGUAGES)os_languages_request(c);
 else if(op==UB_SYS_SUB_PREF_REPORT)pref_report(m,c);
}
static void bus_dump(struct ub_module *m,struct ub_bus_json *j){
 (void)m;
 ub_bus_json_u32(j,"style_generation",style_generation);
 ub_bus_json_u32(j,"look_version",style_docs[0].version);
 ub_bus_json_u32(j,"yours_version",style_docs[1].version);
 ub_bus_json_u32(j,"classic_version",style_classic_version);
 ub_bus_json_bool(j,"memory_unsaved",ub_ledger_dirty(&mem_ledger,0));
 ub_bus_json_bool(j,"encodings_unsaved",ub_ledger_dirty(&enc_ledger,0));
 uf_dump(j);   /* the user fonts' owner: its rows and their evidence (user_fonts.h) */
 ub_bus_json_i32(j,"disc_identity",disc_cache.state[DISC_BD]);
 if(disc_cache.state[DISC_BD]==1)ub_bus_json_str(j,"disc",disc_cache.id[DISC_BD]);
 ub_bus_json_i32(j,"dvd_identity",disc_cache.state[DISC_DVD]);
 if(disc_cache.state[DISC_DVD]==1)ub_bus_json_str(j,"dvd",disc_cache.id[DISC_DVD]);
 ub_bus_json_i32(j,"disc_title_state",disc_title_cache.state);
 if(disc_title_cache.state==1)ub_bus_json_str(j,"disc_title",disc_title_cache.title);
 ub_bus_json_array(j,"initial_on");
 for(unsigned i=0;i<UB_ION_RECORDS;i++){
  if(!ion[i].pid)continue;
  ub_bus_json_begin(j,0);
  ub_bus_json_i32(j,"pid",ion[i].pid);ub_bus_json_u64(j,"birth",ion[i].born);
  ub_bus_json_str(j,"state",ion_state_names[ion[i].state]);ub_bus_json_u32(j,"gen_seen",ion[i].gen_seen);ub_bus_json_i32(j,"posts",ion[i].posts);
  ub_bus_json_end(j);
 }
 ub_bus_json_end(j);
}
static void bus_pass(struct ub_module *m){
 (void)m;style_classic_follow();style_green_pass();disc_cache_step();os_worker_start();
 if(disc_pref.refresh){disc_pref.refresh=0;(void)ub_native_plans_refresh();}
}
static const struct ub_bus_op bus_ops[]={
 {UB_STYLE_SAVE,UB_BUS_K_MUTATE,0,UB_STYLE_SAVE_BYTES,UB_STYLE_SAVE_BYTES,UB_BUS_ROLE_BIT(UB_BUS_ROLE_DISPSRV),0},
 {UB_SYS_SUB_PREF_REPORT,UB_BUS_K_REPORT,0,UB_PREF_BYTES,UB_PREF_BYTES,UB_BUS_ROLE_BIT(UB_BUS_ROLE_BDV)|UB_BUS_ROLE_BIT(UB_BUS_ROLE_BDPLAY),0},
 {UB_SYS_BDPLAY_HINT,UB_BUS_K_QUERY,0,UB_BDPLAY_HINT_REQ_BYTES,UB_BDPLAY_HINT_REQ_BYTES,UB_BUS_ROLES_SUBTITLE_HOST|UB_BUS_ROLE_BIT(UB_BUS_ROLE_CTL),0},
 {UB_OS_DISC_TITLE,UB_BUS_K_QUERY,0,0,0,UB_BUS_ROLE_BIT(UB_BUS_ROLE_DISPSRV),0},
 {UB_OS_SEARCH,UB_BUS_K_QUERY,0,UB_OS_SEARCH_HEADER+2u,UB_OS_SEARCH_REQUEST_MAX,
  UB_BUS_ROLE_BIT(UB_BUS_ROLE_DISPSRV),0},
 {UB_OS_DOWNLOAD,UB_BUS_K_MUTATE,UB_OS_DOWNLOAD_FAMILY,4,4,
  UB_BUS_ROLE_BIT(UB_BUS_ROLE_DISPSRV),UB_OS_DOWNLOAD_DEFER_MS},
 {UB_OS_LANGUAGES,UB_BUS_K_QUERY,0,1,1,UB_BUS_ROLE_BIT(UB_BUS_ROLE_DISPSRV),0},
 {UB_STYLE_GREEN_COMMIT,UB_BUS_K_MUTATE,UB_STYLE_FAMILY_G,UB_STYLE_GREEN_BYTES,UB_STYLE_GREEN_BYTES,UB_BUS_ROLES_SUBTITLE_HOST,UB_STYLE_GREEN_DEFER_MS},
};
/* SYSTEM action FONTS_REFRESH (the room's font list opened): a re-list of the stick's fonts, ended at once (the list
 * itself arrives on the STYLE topic). */
static const uint16_t sub_actions[]={UB_SYS_A_FONTS_REFRESH};
static int sub_action(struct ub_module *m,uint16_t id,uint32_t act_chg,uint32_t *retry_ms){
 (void)m;(void)retry_ms;
 if(id!=UB_SYS_A_FONTS_REFRESH)return UB_SYS_R_ACTION;
 if(!act_chg)return uf.started?0:UB_SYS_R_UNAVAILABLE;
 uf_refresh();
 ub_sys_action_end(UB_SYS_A_FONTS_REFRESH,act_chg,UB_SYS_OC_OK,UB_SYS_SAVED_NONE,0,0,0);
 return 0;
}
static const struct ub_module_bus bus={bus_ops,sizeof bus_ops/sizeof *bus_ops,bus_request,bus_dump,sub_actions,1,sub_action,UB_STYLE_TOPIC,style_render,bus_pass};
struct ub_module ub_module_external_subtitles={
 ID,"External .srt and .sup subtitles: Helper's TEXT and PGS engines, the player's subtitle rows (file browser in the ui module)",
 1,options,start,parts,sizeof parts/sizeof *parts,0,0,&bus,0,0
};
static struct ub_module *style_module(void){return &ub_module_external_subtitles;}
