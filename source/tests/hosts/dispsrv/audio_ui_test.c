/* Playback and listings enter the actual codecs. The only SET seam records
 * the encoded mutation and returns a ticket, settled separately in each case. */
#define UB_MENU_OWN_AUDIO_PAGE
#include "tests/hosts/dispsrv/menu_fixture.h"
#include "tests/hosts/dispsrv/sub_link_fake.h"
#define UB_CASE_TEST "audio_ui_test"
#include "tests/ub_test_case.h"
static int failures;
#define CHECK(x) do { if(!(x)){failures++;printf("FAIL audio_ui_test: case %s: %d %s\n",ub_case_now,__LINE__,#x);if(getenv("UB820_TEST_FAILFAST"))exit(1);} } while(0)
static uint8_t sent[1024];
static struct ub_ai_topic received;
static unsigned sends,refuse_set;
static int capture(struct helper_link *link,uint16_t op,const void *body,uint16_t len,uint32_t key,uint32_t *id){
 CHECK(link==&hl && op==UB_AUD_SET && len<=sizeof sent && !key);
 if(refuse_set)return -1;
 memcpy(sent,body,len);
 CHECK(ub_ai_body(&received,op,NULL,sent,len)==len);
 *id=++sends;return 0;
}
/* The film in view or not (the manager's answer), and the page's clock when a case sets one. */
static int film_in_view;
static uint64_t clock_at;
static char told[96];
static uint32_t notice_seam(struct ub_ov *ov,const struct ub_ov_modal *modal,uint32_t ms);
static int page_clock(uint64_t *ms){if(!clock_at)return ub_payload_now_ms(ms);*ms=clock_at;return 0;}
#define helper_link_mutate capture
static char last_text[96];   /* the bar writes its state last */
static char count_text[48],first_text[256],info_text[160];
static int replace_list,first_button;
static void nested_show(Widget w,int on){
 if(replace_list){
  replace_list=0;
  struct ub_item it={.kind=UB_KIND_AUDIO,.path="/mnt/usb/other.mka",.size=9};
  fl_catalogue_kind(UB_LIST_AUDIO_FOLDER,UB_LIMIT,1,&it,"/mnt/usb","replacement");
 }
 show_if(w,on);
}
static void button_seam(Widget w,const char *t){if(!first_button++)ui_copy(first_text,t,sizeof first_text);rw_btext(w,t);}
#define rw_btext button_seam
#define show_if nested_show
static void text_seam(Widget w,const char *t){
 if(w==m.counter)ui_copy(count_text,t,sizeof count_text);
 if(w==m.info)ui_copy(info_text,t,sizeof info_text);
 snprintf(last_text,sizeof last_text,"%s",t);rw_text(w,t);}
#define rw_text text_seam
#define ub_ov_notice notice_seam
#define ub_payload_now_ms page_clock
#include "hosts/dispsrv/audio_page.c"
#undef helper_link_mutate
#undef ub_ov_notice
#undef rw_text
#undef show_if
#undef rw_btext
#undef ub_payload_now_ms
static uint32_t notice_seam(struct ub_ov *ov,const struct ub_ov_modal *modal,uint32_t ms){
 if(!film_in_view)return ub_ov_notice(ov,modal,ms);
 snprintf(told,sizeof told,"%s",EA.note);return 1;
}
static uint32_t context[0x4000/4];
static void *context_get(int n){return n==0x27?context:NULL;}
static struct ub_ai_topic fact;
static void publish_audio(void){
 uint8_t body[4096];
 int n=ub_ai_body(&fact,UB_AUD_TOPIC,body,NULL,sizeof body);
 CHECK(n);
 hl_on_topic(NULL,UB_AUD_TOPIC,body,n);
 memset(body,0,sizeof body);
}
static void begin_page(void){
 memset(&m,0,sizeof m);memset(context,0,sizeof context);
 sends=0;fl_reset();fl_up(8);hl.ready=1;
 fact=(struct ub_ai_topic){.h={.boot=7,.pid=1,.birth=2,.load=3,.media=4,.rev=5},.state={.actual=UB_AI_DISC}};
 publish_audio();ub_get_ctx=context_get;m.ctx=context;
 *field(context,ROOT_WINDOW_OFF)=1;*field(context,SHOWN_OFF)=1;*field(context,0x33f8)=m.media_kind=10;
 m.owner=root_window(context);m.kind=PAGE_AUDIO;m.active=1;
}
static void listed(void){
 struct ub_item entry={.kind=UB_KIND_AUDIO,.path="/mnt/usb/dub/Film.mka",.size=UINT64_C(0x20000000d)};
 ea_list(1,"/mnt/usb");
 fl_catalogue_kind(UB_LIST_AUDIO_FLAT,UB_OK,1,&entry,"/mnt/usb","");
 CHECK(!sub_link_listed());
 audio_ui_tick();
}
static void picker_scope(void){
 begin_page();listed();
 CHECK(audio_ui_offer(context));
 struct sub_view old;sub_link_view(&old);CHECK(!old.count);
 page_key(KEY_OK);
 CHECK(sends==1 && received.action==UB_AI_PICK && received.size==UINT64_C(0x20000000d) &&
       received.length==12 && !memcmp(received.path,"dub/Film.mka",12));
 page_key(KEY_OK);CHECK(sends==1);
 begin_page();listed();fact.h.media++;publish_audio();page_key(KEY_OK);CHECK(!sends);
 begin_page();listed();fl_new_engine(8);page_key(KEY_OK);CHECK(!sends);
 begin_page();listed();sl.st.play_gen++;page_key(KEY_OK);CHECK(!sends);
 const struct ub_item *rows=NULL;
 begin_page();listed();sl.cat.rev++;CHECK(!sub_link_audio(&rows));page_key(KEY_OK);CHECK(!sends&&fl_lists==2);
 begin_page();listed();
 struct ub_item newer={.kind=UB_KIND_AUDIO,.path="/mnt/usb/new.mka",.size=9};
 CHECK(!sub_link_audio_list(0,"/mnt/usb"));fl_catalogue_kind(UB_LIST_AUDIO_FOLDER,UB_OK,1,&newer,"/mnt/usb","");
 page_key(KEY_OK);CHECK(!sends&&fl_lists==3);
 begin_page();listed();page_key(KEY_YELLOW);CHECK(!fl_listing.flat && fl_lists==2);
}
static void list_workers(void){
 fact.h.rev++;fact.pick=fact.h.rev;fact.action=UB_AI_PICK;fact.choosing=1;fact.state.pending=UB_AI_PICK;
 fact.size=9;fact.path=(const uint8_t *)"dub/Film.mka";fact.length=12;fact.tracks.n=2;
 for(int i=0;i<2;i++){
  uint8_t *t=fact.tracks.row[i];t[0]=i+1;t[8]=9;t[9]=6;t[10]=i;memcpy(t+11,"pol",3);
 }
 publish_audio();
}
static void late_cancel(void){
 for(int early=0;early<2;early++){
  begin_page();listed();page_key(KEY_OK);
  if(early)hl_on_answer(NULL,1,UB_BUS_M_DONE,0,NULL,0);
  close_child(0);list_workers();audio_ui_tick();
  if(!early){CHECK(sends==1);hl_on_answer(NULL,1,UB_BUS_M_DONE,0,NULL,0);}
  audio_ui_tick();audio_ui_tick();
  CHECK(sends==2 && received.action==UB_AI_CANCEL && received.h.rev==6);
 }
 begin_page();listed();page_key(KEY_OK);
 close_child(0);list_workers();hl_on_answer(NULL,1,UB_BUS_M_REFUSED,0,NULL,0);audio_ui_tick();
 CHECK(sends==1);
}
static void track_answer(void){
 begin_page();listed();page_key(KEY_OK);list_workers();
 CHECK(!strcmp(EA.path,"dub/Film.mka"));
 hl_on_answer(NULL,1,UB_BUS_M_DONE,0,NULL,0);audio_ui_tick();
 CHECK(EA.dialog==EA_CHOOSE && EA.choice==1);
 page_key(KEY_OK);
 CHECK(sends==2 && received.action==UB_AI_CHOOSE && received.token==2 && received.pick==6);
 begin_page();listed();page_key(KEY_OK);list_workers();hl_on_answer(NULL,1,UB_BUS_M_DONE,0,NULL,0);audio_ui_tick();
 page_key(KEY_BACK);
 CHECK(sends==2 && received.action==UB_AI_CANCEL);
}
/* Ours plays: dub/Film.mka, track 1 of 2 (Polish Lektor AC-3, 6 channels), on route route. */
static void playing(unsigned route){
 begin_page();
 fact.h.rev=9;fact.pick=9;fact.token=11;fact.route=(uint8_t)route;fact.size=9;fact.disc_rate=3;
 fact.path=(const uint8_t *)"dub/Film.mka";fact.length=12;fact.tracks.n=2;
 fact.state=(struct ub_ai_status){.actual=UB_AI_EXTERNAL,.active=9};
 for(int i=0;i<2;i++){
  uint8_t *t=fact.tracks.row[i];memset(t,0,56);t[0]=(uint8_t)(11+i);t[8]=i?12:9;t[9]=i?8:6;t[10]=!i;
  memcpy(t+11,i?"eng":"pol",3);if(!i){t[14]=6;memcpy(t+15,"Lektor",6);}
 }
 ub_bus_put32(fact.edit.v,120);fact.edit.v[4]=4;
 publish_audio();
 audio_ui_create();
}
/* The disc's remembered file while off, encoded as engage's render does: the path block carries it. */
static void remembered(const char *path,uint64_t token,unsigned route,unsigned multi){
 begin_page();
 fact.remembered=1;fact.path=(const uint8_t *)path;fact.length=(uint16_t)strlen(path);fact.size=9;fact.token=token;
 fact.route=(uint8_t)route;fact.view.multi=(uint8_t)multi;
 publish_audio();audio_ui_create();
}
static const char *row_value(unsigned r){
 static char b[160];struct card c;CHECK(ea_card(&c));
 const char *v=ea_value(&c,r,b,sizeof b);return v?v:"";
}
static unsigned shown_rows(unsigned *rows){struct card c;return ea_card(&c)?(unsigned)ea_rows(&c,rows):0;}
static void card_texts(void){
 unsigned rows[R_N];char b[160];
 playing(1);fact.channels=6;publish_audio();
 CHECK(EA.view==EA_NOW && shown_rows(rows)==7 && rows[1]==R_TRACK && rows[5]==R_SPEED && rows[6]==R_FORGET);
 CHECK(!strcmp(row_value(R_FILE),"Film.mka") && !strcmp(row_value(R_SYNC),"120 ms later") && !strcmp(row_value(R_LEVEL),"+2.0 dB"));
 CHECK(!strcmp(row_value(R_TRACK),"1 \xc2\xb7 Polish \xc2\xb7 Lektor \xc2\xb7 AC-3 \xc2\xb7 6 channels"));
 CHECK(!strcmp(row_value(R_OUTPUT),"PCM \xc2\xb7 6 channels") && !strcmp(row_value(R_SPEED),"Same"));
 playing(2);CHECK(!strcmp(row_value(R_OUTPUT),"Original \xc2\xb7 AC-3 \xc2\xb7 6 channels"));
 /* From 23.976 fps on a 25 fps disc: Pitch shows on PCM */
 fact.edit.v[5]=1;fact.route=1;publish_audio();
 CHECK(shown_rows(rows)==8 && rows[6]==R_PITCH && !strcmp(row_value(R_SPEED),"From 23.976 fps") && !strcmp(row_value(R_PITCH),"Film pitch"));
 ub_bus_put32(fact.edit.v,(uint32_t)-1250);publish_audio();CHECK(!strcmp(row_value(R_SYNC),"1.25 s earlier"));
 /* a raw untagged stream: number and codec, never a guessed layout */
 uint8_t *t=fact.tracks.row[1];memset(t+11,0,41);memcpy(t+11,"und",3);t[8]=2;t[9]=2;
 ea_track(b,sizeof b,2,t);CHECK(!strcmp(b,"2 \xc2\xb7 AAC \xc2\xb7 2 channels"));
 /* off: the remembered view; a row older than the description shows "Track" */
 remembered("dub/Film.mka",11,1,1);
 CHECK(AUD.view.token==11 && EA.view==EA_NOW && !strcmp(row_value(R_TRACK),"Track") && !strcmp(row_value(R_FILE),"Film.mka"));
 /* reasons from their own facts */
 begin_page();fact.h.media=0;fact.state.reason=UB_AI_LOST;publish_audio();CHECK(!strcmp(ea_status(b,sizeof b),"Cannot read the file."));
 hl.model.link_up=1;hl.model.fresh=HM_FRESH_STORE;hl.model.store=(struct ub_store_state_hdr){.boot_lo=7};
 fact.usb_lost=1;publish_audio();CHECK(!strcmp(ea_status(b,sizeof b),"USB stick removed."));
 fact.usb_lost=0;fact.h.media=4;
 fact.state.reason=UB_AI_OK;fact.reset=1;publish_audio();
 CHECK(!strcmp(ea_status(b,sizeof b),"Settings reset \xe2\x80\x94 the file or its sync file changed"));
 fact.reset=0;fact.state.reason=UB_AI_SETTING;fact.error_line=4;fact.failed.path=(const uint8_t *)"Film.ac3";fact.failed.length=8;
 fact.failed.size=5;publish_audio();
 CHECK(!strcmp(ea_status(b,sizeof b),"Sync file: line 4 is wrong") && !strcmp(row_value(R_MAP),"Use") && !strcmp(row_value(R_FILE),"Film.ac3"));
}
static void press(unsigned key,unsigned cls);
static void playing_auto(unsigned file);
/* One track in the file, as picked again: its format and channels are named and Output opens Original and PCM. */
static void output_single(void){
 playing(2);fact.tracks.n=1;fact.tracks.row[0][8]=12;fact.tracks.row[0][9]=8;publish_audio();
 CHECK(!strcmp(row_value(R_OUTPUT),"Original \xc2\xb7 TrueHD \xc2\xb7 8 channels"));
 EA.row=3;press(KEY_OK,1);
 CHECK(EA.dialog==EA_LIST && EA.items==2 && !EA.choice && !strcmp(EA.item[1],"PCM \xc2\xb7 8 channels"));
 press(KEY_DOWN,1);press(KEY_OK,1);
 CHECK(sends==1 && received.action==UB_AI_EDIT && received.pcm==1 && received.token==11);
 /* picked again, before apl_bdv opened it: no format and no route stated yet, so none is named */
 fact.h.rev=10;fact.pick=10;fact.channels=0;fact.action=UB_AI_PICK;fact.route=0;fact.tracks.n=0;fact.state=(struct ub_ai_status){.pending=UB_AI_PICK};
 publish_audio();CHECK(!*row_value(R_OUTPUT));
 fact.action=UB_AI_RECALL;fact.route=2;publish_audio();CHECK(!strcmp(row_value(R_OUTPUT),"Original"));   /* a recall states its route */
 fact.route=1;publish_audio();CHECK(!strcmp(row_value(R_OUTPUT),"PCM"));
 /* Without a track list, only the original route states the source count. */
 for(unsigned fold=0;fold<2;fold++){
  playing(2);fact.path=(const uint8_t *)"dub/Film.ac3";fact.tracks.n=0;fact.channels=6;fact.objects=fold?UB_AI_FOLD:0;publish_audio();
  EA.row=3;press(KEY_OK,1);
  CHECK(EA.dialog==EA_LIST && !strcmp(EA.item[0],"Original \xc2\xb7 AC-3 \xc2\xb7 6 channels"));
  CHECK(!strcmp(EA.item[1],fold?"PCM \xc2\xb7 2 channels":"PCM \xc2\xb7 6 channels"));
 }
 playing(1);fact.path=(const uint8_t *)"dub/Film.thd";fact.tracks.n=0;fact.objects=UB_AI_AUTO_PCM;fact.channels=8;publish_audio();
 CHECK(!strcmp(row_value(R_OUTPUT),"PCM (auto) \xc2\xb7 8 channels"));
 EA.row=3;press(KEY_OK,1);CHECK(EA.dialog==EA_LIST && !strcmp(EA.item[0],"Original \xc2\xb7 TrueHD"));
 /* Helper's own stereo plays; the original keeps the file's count */
 playing_auto(UB_AI_FOLD);CHECK(!strcmp(row_value(R_OUTPUT),"PCM (auto) \xc2\xb7 2 channels"));
 fact.pcm=1;fact.objects=UB_AI_PCM|UB_AI_FOLD;publish_audio();CHECK(!strcmp(row_value(R_OUTPUT),"PCM \xc2\xb7 2 channels"));
 EA.row=3;press(KEY_OK,1);CHECK(!strcmp(EA.item[0],"Original \xc2\xb7 TrueHD \xc2\xb7 8 channels"));
 /* the original plays: the list says what its PCM will be on these outputs */
 playing(2);fact.tracks.n=1;fact.tracks.row[0][8]=9;fact.tracks.row[0][9]=6;fact.objects=UB_AI_FOLD;publish_audio();
 CHECK(!strcmp(row_value(R_OUTPUT),"Original \xc2\xb7 AC-3 \xc2\xb7 6 channels"));
 EA.row=3;press(KEY_OK,1);CHECK(!strcmp(EA.item[1],"PCM \xc2\xb7 2 channels"));
}
static uint32_t evbuf[16]={[0x1c/4]=2,[0x20/4]=0x36};
static uint32_t *evp=evbuf;
static void press(unsigned key,unsigned cls){evbuf[0x24/4]=cls;evbuf[0x30/4]=key;ub_event=&evp;page_key(key);}
static void bar_keys(void){
 playing(1);
 press(KEY_GREEN,1);CHECK(EA.bar==BAR_SYNC && EA.draft==120);
 press(KEY_RIGHT,1);press(KEY_RIGHT,3);CHECK(EA.draft==140);           /* a repeat in its first second: 10 ms */
 EA.press_ms-=1000;press(KEY_RIGHT,3);CHECK(EA.draft==240);            /* held past a second: 100 ms */
 press(KEY_RIGHT,1);CHECK(EA.draft==250);                              /* a new press starts again */
 press(KEY_UP,1);CHECK(EA.draft==1250);
 /* the page dropped with the bar open (OPTIONS closes): stock's windows are never shown again from here */
 m.hidden=1;m.window=(Widget)&evp;audio_ui_drop();CHECK(!EA.bar && m.hidden);m.window=NULL;
 m.hidden=0;m.active=1;press(KEY_GREEN,1);EA.draft=1250;
 press(KEY_OK,1);
 CHECK(sends==1 && received.action==UB_AI_EDIT && ub_bus_get32(received.edit.v)==1250 && received.edit.v[4]==4 &&
       received.token==11 && received.pick==9 && EA.bar);
 /* Applying: the next OK is held, the nudges stay the viewer's */
 hl_on_answer(NULL,1,UB_BUS_M_DONE,0,NULL,0);
 fact.h.rev=10;fact.state.pending=UB_AI_PICK;fact.route=0;fact.action=UB_AI_EDIT;publish_audio();   /* as engage publishes an admitted EDIT */
 press(KEY_LEFT,1);press(KEY_OK,1);CHECK(sends==1 && EA.draft==1240 && EA.bar);
 /* RETURN drops what is not applied, then closes */
 fact.state=(struct ub_ai_status){.actual=UB_AI_EXTERNAL,.active=10};fact.route=1;fact.action=UB_AI_NONE;ub_bus_put32(fact.edit.v,1250);publish_audio();
 press(KEY_BACK,1);CHECK(EA.draft==1250 && EA.bar);
 press(KEY_BACK,1);CHECK(!EA.bar && sends==1);
 /* Level: half-dB steps, clamped at +12 dB */
 EA.row=3;press(KEY_RIGHT,1);CHECK(EA.bar==BAR_LEVEL && EA.draft==5);
 for(int i=0;i<40;i++)press(KEY_RIGHT,1);
 CHECK(EA.draft==24);press(KEY_YELLOW,1);CHECK(!EA.draft);
}
/* The original is the choice and PCM plays: one TrueHD track, its outputs (0) or this file (UB_AI_AUTO_FILE) need it. */
static const char *status_text(void){static char b[160];return ea_status(b,sizeof b);}
static void playing_auto(unsigned file){
 playing(1);fact.tracks.n=1;fact.tracks.row[0][8]=12;fact.tracks.row[0][9]=8;fact.edit.v[4]=0;
 fact.channels=file&UB_AI_FOLD?2:8;
 fact.objects=(uint8_t)(UB_AI_PCM|UB_AI_AUTO_PCM|file);publish_audio();
}
static void take(unsigned row,unsigned down){   /* OK on a row, the list's choice, OK */
 unsigned rows[R_N],n=shown_rows(rows);
 for(unsigned i=0;i<n;i++)if(rows[i]==row)EA.row=i;
 press(KEY_OK,1);CHECK(EA.dialog==EA_LIST);
 while(down--)press(KEY_DOWN,1);
 press(KEY_OK,1);
}
static void page_auto(void){
 playing_auto(UB_AI_AUTO_FILE|UB_AI_AUTO_TRACK);
 fact.channels=6;publish_audio();
 CHECK(!strcmp(row_value(R_OUTPUT),"PCM (auto) \xc2\xb7 6 channels") && !ub_ai_auto_place(&fact));
 CHECK(!strcmp(status_text(),"This track's format or layout plays as PCM."));
 playing_auto(0);
 CHECK(!strcmp(row_value(R_OUTPUT),"PCM (auto) \xc2\xb7 8 channels"));
 CHECK(!strcmp(status_text(),"Original can't be sent on this connection. Playing as PCM."));
 EA.row=3;press(KEY_OK,1);   /* the list names the choice, not what plays */
 CHECK(EA.dialog==EA_LIST && !EA.choice && !strcmp(EA.item[0],"Original \xc2\xb7 TrueHD \xc2\xb7 8 channels") && !strcmp(EA.item[1],"PCM \xc2\xb7 8 channels"));
 press(KEY_OK,1);CHECK(!sends && !EA.dialog);
 playing_auto(UB_AI_AUTO_FILE);
 CHECK(!strcmp(status_text(),"Original can't be played from here. Playing as PCM."));
 fact.objects=UB_AI_OBJECTS_KNOWN;fact.route=2;publish_audio();
 CHECK(!strcmp(row_value(R_OUTPUT),"Original \xc2\xb7 TrueHD \xc2\xb7 8 channels") && !*status_text());
}
/* Original chosen again: sent when only the place made PCM play, never for the sync file's cuts. */
static void page_original_again(void){
 playing_auto(UB_AI_AUTO_FILE);take(R_OUTPUT,0);
 CHECK(sends==1 && received.action==UB_AI_EDIT && !received.pcm && !memcmp(received.edit.v,AUD.edit.v,7));
 hl_on_answer(NULL,1,UB_BUS_M_DONE,0,NULL,0);
 CHECK(!strcmp(status_text(),"Original can't be played from here. Playing as PCM."));
 fact.edit.map[1]=2;ub_bus_put32(fact.edit.map+10,60000);publish_audio();take(R_OUTPUT,0);
 CHECK(sends==1 && !EA.dialog);
}
static void page_pick_pcm_from_auto(void){
 playing_auto(0);take(R_OUTPUT,1);
 CHECK(sends==1 && received.action==UB_AI_EDIT && received.pcm==1);
 hl_on_answer(NULL,1,UB_BUS_M_DONE,0,NULL,0);
 fact.h.rev=10;fact.pick=10;fact.pcm=1;fact.edit.v[7]=1;fact.objects=UB_AI_PCM;fact.state.active=10;publish_audio();
 CHECK(!strcmp(row_value(R_OUTPUT),"PCM \xc2\xb7 8 channels") && !*status_text());   /* asked for by name: nothing to explain */
 /* Original again: what only PCM has goes, the sync file and its Same stay */
 fact.edit.v[4]=6;fact.edit.v[5]=1;fact.edit.v[6]=1;fact.edit.map[1]=2;ub_bus_put32(fact.edit.map+10,60000);publish_audio();
 take(R_OUTPUT,1);
 CHECK(sends==2 && !received.pcm && !received.edit.v[4] && !received.edit.v[5] && !received.edit.v[6] && !received.edit.v[8] &&
       ub_bus_get32(received.edit.v)==120);
 hl_on_answer(NULL,2,UB_BUS_M_DONE,0,NULL,0);
 fact.edit.v[4]=fact.edit.v[6]=0;fact.edit.v[5]=4;publish_audio();take(R_OUTPUT,1);CHECK(sends==3 && received.edit.v[5]==4);
}
static void page_sync_keeps_auto(void){
 playing_auto(0);press(KEY_GREEN,1);CHECK(EA.bar==BAR_SYNC);press(KEY_RIGHT,1);press(KEY_OK,1);
 CHECK(sends==1 && !received.pcm && ub_bus_get32(received.edit.v)==130);
}
static void page_ignore_keeps_auto(void){
 playing_auto(UB_AI_AUTO_FILE);fact.edit.map[1]=2;ub_bus_put32(fact.edit.map+10,60000);publish_audio();
 take(R_MAP,1);CHECK(sends==1 && !received.pcm && received.edit.v[8]==4);
 playing_auto(0);fact.edit.v[5]=1;publish_audio();
 take(R_SPEED,2);                                                      /* Same: past the last row to the first */
 CHECK(sends==1 && !received.pcm && received.edit.v[5]==4);
}
/* A setting only PCM has makes PCM the choice, without a question, and the page says so until the next revision. */
static void page_auto_to_pcm_says(void){
 static const char says[]="This track now stays on PCM. With a receiver, choose Original.";
 for(int k=0;k<3;k++){
  playing_auto(0);
  if(k==2){fact.edit.map[1]=1;fact.edit.v[8]=4;publish_audio();}
  if(!k){EA.row=2;press(KEY_RIGHT,1);CHECK(EA.bar==BAR_LEVEL && !EA.dialog);press(KEY_OK,1);}
  else take(k==1?R_SPEED:R_MAP,1);
  CHECK(sends==1 && received.pcm==1 && !EA.dialog);
  CHECK(k?k==1?received.edit.v[5]==1:!received.edit.v[8]:received.edit.v[4]==1);
  hl_on_answer(NULL,1,UB_BUS_M_DONE,0,NULL,0);
  fact.h.rev=10;fact.pick=10;fact.pcm=1;fact.edit.v[7]=1;fact.objects=UB_AI_PCM;fact.state.active=10;publish_audio();
  CHECK(!strcmp(status_text(),says));
  fact.h.rev=11;fact.pick=11;fact.state.active=11;publish_audio();CHECK(!*status_text());
 }
 /* the engine refused the edit: nothing was stored, nothing is said */
 playing_auto(0);EA.row=2;press(KEY_RIGHT,1);press(KEY_OK,1);hl_on_answer(NULL,1,UB_BUS_M_REFUSED,0,NULL,0);
 fact.h.rev=10;fact.pick=10;fact.pcm=1;fact.edit.v[7]=1;fact.objects=UB_AI_PCM;fact.state.active=10;publish_audio();CHECK(!*status_text());
}
static void page_cuts_text(void){
 playing_auto(UB_AI_AUTO_FILE);fact.edit.map[1]=2;ub_bus_put32(fact.edit.map+10,60000);publish_audio();
 CHECK(!strcmp(status_text(),"This sync file needs PCM. For Original, set Sync file to Ignore."));
 fact.reset=1;publish_audio();CHECK(!strncmp(status_text(),"Settings reset",14));
}
static void pcm_question(void){
 char line[6][160];const char *title,*say,*ok;
 playing(2);EA.row=3;press(KEY_RIGHT,1);
 CHECK(!EA.bar && EA.dialog==EA_PCM && ea_lines(line,&title,&say,&ok)==2 && !strcmp(say,"Level works only with PCM."));
 press(KEY_OK,1);CHECK(!EA.dialog && !sends);                          /* Keep original: nothing sent */
 press(KEY_RIGHT,1);press(KEY_DOWN,1);press(KEY_OK,1);
 CHECK(sends==1 && received.action==UB_AI_EDIT && received.pcm==1 && received.edit.v[4]==5);
 fact.token=12;fact.objects=UB_AI_OBJECTS_KNOWN|UB_AI_OBJECTS;publish_audio();hl_on_answer(NULL,1,UB_BUS_M_DONE,0,NULL,0);
 EA.row=3;press(KEY_RIGHT,1);ea_lines(line,&title,&say,&ok);
 CHECK(!strcmp(say,"Level works only with PCM. Atmos height sound is lost."));
 ea_close_dialog();fact.objects=0;publish_audio();EA.row=3;press(KEY_RIGHT,1);ea_lines(line,&title,&say,&ok);
 CHECK(!strcmp(say,"Level works only with PCM. Atmos height sound, if any, is lost."));
}
/* The question is about the track that plays. It goes when ours stops, however that comes and whatever card is left, stays while an edit is
 * applied, and is never drawn without a card. */
static void question_open(void){
 playing(2);EA.row=3;press(KEY_RIGHT,1);
 m.window=(Widget)&evp;EA.shown=EA.dialog;   /* no real window: as if this one were up */
 CHECK(EA.dialog==EA_PCM && !sends);
}
static void question_gone(void){publish_audio();audio_ui_tick();CHECK(!EA.dialog && !EA.error && !sends);m.window=NULL;}
static void question_nothing_plays(uint8_t reason){
 fact.pick=0;fact.token=0;fact.route=0;fact.path=NULL;fact.length=0;fact.size=0;fact.tracks.n=0;
 fact.state=(struct ub_ai_status){.actual=UB_AI_DISC,.reason=reason};
}
static void pcm_question_end(void){          /* as notice_recorded: a pending Off, then the disc */
 question_open();question_nothing_plays(0);fact.state=(struct ub_ai_status){.actual=UB_AI_UNKNOWN,.pending=UB_AI_OFF};question_gone();
}
static void pcm_question_lost(void){         /* the file cannot be read, and the stick is pulled */
 question_open();question_nothing_plays(UB_AI_LOST);question_gone();
 question_open();question_nothing_plays(UB_AI_LOST);fact.h.media=0;question_gone();
}
static void pcm_question_remembered(void){   /* the disc plays, and the card is the remembered file's */
 struct card c;
 question_open();question_nothing_plays(UB_AI_ENDED);
 fact.remembered=1;fact.path=(const uint8_t *)"dub/Film.mka";fact.length=12;fact.size=9;fact.route=2;
 question_gone();CHECK(ea_card(&c) && !c.live);
}
static void pcm_question_applying(void){     /* an edit: engage keeps the file and says no route until it plays */
 question_open();
 fact.keep=1;fact.h.rev=fact.pick=10;fact.action=UB_AI_EDIT;fact.route=0;fact.state.pending=UB_AI_PICK;publish_audio();audio_ui_tick();
 CHECK(ea_applying() && EA.dialog==EA_PCM);
 fact.action=0;fact.route=2;fact.state=(struct ub_ai_status){.actual=UB_AI_EXTERNAL,.active=10};publish_audio();audio_ui_tick();
 CHECK(EA.dialog==EA_PCM);press(KEY_DOWN,1);press(KEY_OK,1);
 CHECK(sends==1 && received.action==UB_AI_EDIT && received.pcm==1 && received.edit.v[4]==5);
}
static void pcm_question_no_card(void){      /* a new pick, which engage has not named yet */
 struct card c;
 question_open();fact.h.rev=10;fact.keep=1;fact.state.pending=UB_AI_PICK;
 fact.path=(const uint8_t *)"dub/Next.mka";question_gone();
 question_open();question_nothing_plays(0);
 fact.keep=1;fact.h.rev=10;fact.state=(struct ub_ai_status){.actual=UB_AI_EXTERNAL,.active=9,.pending=UB_AI_PICK};publish_audio();
 CHECK(ea_applying() && !ea_card(&c));question_gone();
}
/* A native WAV plays PCM already (engage's PCM route bit): Level goes to the decoder without the question. */
static void pcm_route(void){
 playing(2);
 fact.path=(const uint8_t *)"dub/Film.wav";fact.length=12;fact.tracks.n=0;fact.token=0;fact.objects=UB_AI_PCM;publish_audio();
 EA.row=2;press(KEY_RIGHT,1);
 CHECK(EA.bar==BAR_LEVEL && !EA.dialog && !strcmp(row_value(R_OUTPUT),"PCM"));
 press(KEY_OK,1);
 CHECK(sends==1 && received.action==UB_AI_EDIT && received.pcm==1 && received.edit.v[4]==5);
 /* Sync plays natively: its edit stays on the native route */
 playing(2);
 fact.path=(const uint8_t *)"dub/Film.wav";fact.length=12;fact.tracks.n=0;fact.token=0;fact.objects=UB_AI_PCM;publish_audio();
 EA.row=1;press(KEY_RIGHT,1);press(KEY_OK,1);
 CHECK(sends==1 && received.action==UB_AI_EDIT && received.pcm==0 && ub_bus_get32(received.edit.v)==130);
}
static void now_actions(void){
 /* the same file picked again is a new choice: the question about the one before goes. RED is sent once per Off. */
 playing(1);EA.row=6;press(KEY_OK,1);CHECK(EA.dialog==EA_FORGET);
 fact.h.rev=10;fact.pick=10;fact.keep=1;fact.action=UB_AI_PICK;fact.route=0;fact.state.pending=UB_AI_PICK;publish_audio();audio_ui_tick();CHECK(!EA.dialog);
 playing(1);fact.h.rev=10;fact.action=UB_AI_OFF;fact.state.pending=UB_AI_OFF;publish_audio();press(KEY_RED,1);CHECK(!sends);
 playing(1);EA.row=6;press(KEY_OK,1);CHECK(EA.dialog==EA_FORGET);press(KEY_DOWN,1);
 fact.h.rev++;fact.state.active=fact.h.rev;fact.path=(const uint8_t *)"dub/Next.mka";publish_audio();
 press(KEY_OK,1);CHECK(!sends && !EA.dialog);
 /* Track: one PICK naming the other track of the playing file */
 playing(1);EA.row=1;press(KEY_OK,1);
 CHECK(EA.dialog==EA_TRACK && !EA.choice);
 press(KEY_DOWN,1);press(KEY_OK,1);
 CHECK(sends==1 && received.action==UB_AI_PICK && received.token==12 && received.size==9 && received.length==12 &&
       !memcmp(received.path,"dub/Film.mka",12));
 /* Forget: Cancel first; Forget sends FORGET */
 playing(1);EA.row=6;press(KEY_OK,1);press(KEY_OK,1);CHECK(!sends && !EA.dialog);
 press(KEY_OK,1);press(KEY_DOWN,1);press(KEY_OK,1);CHECK(sends==1 && received.action==UB_AI_FORGET);
 /* RED: Off while ours plays; RECALL of the remembered view */
 playing(1);press(KEY_RED,1);CHECK(sends==1 && received.action==UB_AI_OFF);
 remembered("a.ac3",0,2,0);press(KEY_RED,1);CHECK(sends==1 && received.action==UB_AI_RECALL);
 /* a pick its .sync refused: Ignore picks exactly it again */
 begin_page();fact.state.reason=UB_AI_SETTING;fact.error_line=4;
 fact.failed=(__typeof__(fact.failed)){(const uint8_t *)"Film.ac3",8,5,0,0};publish_audio();audio_ui_create();
 EA.row=4;press(KEY_OK,1);CHECK(EA.dialog==EA_LIST && !EA.choice);
 press(KEY_DOWN,1);press(KEY_OK,1);
 CHECK(sends==1 && received.action==UB_AI_PICK && received.edit.v[8]==4 && received.size==5 && !memcmp(received.path,"Film.ac3",8));
}
/* Show a notice over the film only when external audio stops on its own. */
static void stop(unsigned reason,unsigned media){
 fact.state=(struct ub_ai_status){.actual=UB_AI_DISC,.reason=(uint8_t)reason};fact.route=0;fact.h.media=media;
 fact.path=NULL;fact.length=0;publish_audio();
}
/* Cancel track selection with RETURN while revision 9 plays. OK on the file opens the two-track list.
 * Revision 10 is pending until RETURN requests a recall (revision 11). Revision 9 remains active
 * until revision 11 plays. The page stays on FILES throughout. */
static void cancel_recorded(void){
 playing(1);EA.view=EA_FILES;listed();page_key(KEY_OK);CHECK(sends==1 && received.action==UB_AI_PICK);
 hl_on_answer(NULL,1,UB_BUS_M_DONE,0,NULL,0);
 fact.h.rev=10;fact.pick=10;fact.channels=0;fact.action=UB_AI_PICK;fact.choosing=1;fact.state=(struct ub_ai_status){.actual=UB_AI_EXTERNAL,.active=9,.pending=UB_AI_PICK};
 publish_audio();audio_ui_tick();CHECK(EA.dialog==EA_CHOOSE && EA.view==EA_FILES);
 page_key(KEY_BACK);CHECK(sends==2 && received.action==UB_AI_CANCEL);
 hl_on_answer(NULL,2,UB_BUS_M_DONE,0,NULL,0);
 fact.h.rev=11;fact.pick=11;fact.action=UB_AI_RECALL;fact.choosing=0;fact.tracks.n=0;fact.route=1;
 fact.state=(struct ub_ai_status){.actual=UB_AI_EXTERNAL,.active=9,.pending=UB_AI_PICK};
 publish_audio();audio_ui_tick();CHECK(EA.view==EA_FILES);
 fact.tracks.n=2;fact.action=0;fact.state=(struct ub_ai_status){.actual=UB_AI_EXTERNAL,.active=11};
 publish_audio();audio_ui_tick();CHECK(EA.view==EA_FILES);
}
/* At end of file, revision 5 gives way to disc audio. Playback on route 2 is followed by
 * a pending Off (active 0, source unknown), then the disc with reason UB_AI_ENDED.
 * Show the notice once, when the disc is active. */
static void notice_recorded(void){
 begin_page();m.active=0;
 fact.h.rev=5;fact.pick=5;fact.route=2;fact.size=3248067;fact.path=(const uint8_t *)"ub820/demo/movie-english.ac3";fact.length=28;
 fact.state=(struct ub_ai_status){.actual=UB_AI_EXTERNAL,.active=5};publish_audio();CHECK(!EA.note);
 fact.pick=0;fact.state=(struct ub_ai_status){.actual=UB_AI_UNKNOWN,.pending=UB_AI_OFF};publish_audio();CHECK(!EA.note);
 fact.route=0;fact.path=NULL;fact.length=0;fact.size=0;fact.state=(struct ub_ai_status){.actual=UB_AI_DISC,.reason=UB_AI_ENDED};
 publish_audio();CHECK(EA.note && !strcmp(EA.note,"External audio ended"));
 EA.note=NULL;publish_audio();CHECK(!EA.note);                       /* once */
}
/* The Track list while track 1 plays on PCM with the file's .sync ignored: track 2 goes with its own token, on no
 * route of track 1's (engage restores track 2's remembered one), the file's .sync choice kept. */
static void track_route(void){
 playing(1);fact.pcm=1;fact.edit.v[8]=4;publish_audio();
 EA.row=1;press(KEY_OK,1);CHECK(EA.dialog==EA_TRACK);
 EA.choice=1;press(KEY_OK,1);
 CHECK(sends==1 && received.action==UB_AI_PICK && received.token==12 && !received.pcm && received.edit.v[8]==4);
}
static int status_is(const char *text){char b[160];return !strcmp(ea_status(b,sizeof b),text);}
/* A silent file starts again by itself; when that fails the disc plays. Also over a restart that never sounded: one notice. */
static void restart_texts(void){
 playing(1);fact.h.rev=10;fact.state=(struct ub_ai_status){.actual=UB_AI_EXTERNAL,.active=9,.pending=UB_AI_PICK,.reason=UB_AI_STALLED};publish_audio();
 CHECK(status_is("Restarting external audio..."));
 fact.film=1;publish_audio();CHECK(status_is("Paused. Press PLAY to apply."));fact.film=0;
 fact.state=(struct ub_ai_status){.pending=UB_AI_OFF,.reason=UB_AI_STALLED};publish_audio();CHECK(status_is("External audio stopped.") && !EA.note);
 fact.state=(struct ub_ai_status){.actual=UB_AI_DISC,.reason=UB_AI_STALLED};publish_audio();
 CHECK(status_is("External audio stopped. The disc's audio plays.") && EA.note && !strcmp(EA.note,"External audio stopped. The disc's audio plays."));
 fact.state=(struct ub_ai_status){.reason=UB_AI_BUSY};publish_audio();CHECK(status_is("Audio is stuck. Skipping a chapter may free it."));
}
static void notice_rule(void){
 playing(1);stop(UB_AI_STALLED,4);CHECK(EA.note && !strcmp(EA.note,"External audio stopped. The disc's audio plays."));
 const struct {unsigned state,reason;const char *page,*film;} cases[]={
  {UB_STORE_M_NONE,0,"USB stick removed.","USB stick removed"},
  {UB_STORE_M_AMBIGUOUS,0,"More than one USB disk.","more than one USB disk"},
  {UB_STORE_M_UNREADABLE,0,"Cannot read the USB stick.","cannot read the USB stick"},
  {UB_STORE_M_READABLE,UB_STORE_W_CONTINUITY,"USB stick not ready for audio.","USB stick not ready"},
  {UB_STORE_M_READABLE,UB_STORE_W_UNVERIFIABLE,"Can't verify this USB stick. Try one FAT32 or exFAT partition.","can't use this USB stick"},
  {UB_STORE_M_VERIFIED,0,"USB connection lost. Pick the file again.","USB connection lost"}};
 for(unsigned i=0;i<sizeof cases/sizeof *cases;i++){
  playing(1);hl.model.link_up=1;hl.model.fresh=HM_FRESH_STORE;
  hl.model.store=(struct ub_store_state_hdr){.boot_lo=7,.media_gen=5,.media_state=cases[i].state,.media_reason=cases[i].reason};
  fact.usb_lost=1;stop(UB_AI_LOST,cases[i].state==UB_STORE_M_VERIFIED?5:0);
  char note[96];snprintf(note,sizeof note,"External audio stopped: %s",cases[i].film);
  CHECK(status_is(cases[i].page) && EA.note && !strcmp(EA.note,note));
  EA.note=NULL;hl.model.store.media_state=UB_STORE_M_VERIFIED;fact.h.media=5;publish_audio();
  CHECK(!EA.note && status_is("USB connection lost. Pick the file again."));
 }
 hl.model.store.media_gen++;CHECK(status_is("Not possible right now."));
 playing(1);fact.usb_lost=1;stop(UB_AI_LOST,5);CHECK(EA.note && !strcmp(EA.note,"External audio stopped."));
 playing(1);stop(UB_AI_LOST,4);CHECK(EA.note && !strcmp(EA.note,"External audio stopped: file cannot be read"));
 playing(1);stop(UB_AI_ENDED,4);CHECK(EA.note && !strcmp(EA.note,"External audio ended"));
 audio_ui_tick();CHECK(!EA.note);                       /* offered once (here refused: no key channel) */
 playing(1);stop(UB_AI_DEPARTED,4);CHECK(!EA.note);     /* the viewer's AUDIO */
 playing(1);fact.h.rev=10;fact.state.pending=UB_AI_OFF;fact.action=UB_AI_OFF;publish_audio();
 fact.action=0;stop(UB_AI_OK,4);CHECK(!EA.note);        /* Off */
 playing(1);fact.h.rev=10;fact.state.pending=UB_AI_OFF;fact.action=UB_AI_OFF;publish_audio();
 fact.action=0;stop(UB_AI_ENDED,4);CHECK(!EA.note);     /* a later revision's end is not ours stopping */
 playing(1);fact.h.rev=10;fact.keep=1;fact.state.pending=UB_AI_PICK;fact.action=UB_AI_EDIT;publish_audio();
 fact.action=0;stop(UB_AI_ENDED,4);CHECK(!EA.note);     /* a refused pick past the end is not an end */
 playing(1);fact.state.pending=UB_AI_PICK;fact.action=UB_AI_EDIT;publish_audio();   /* the playing revision with a pick pending */
 fact.action=0;stop(UB_AI_ENDED,4);CHECK(!EA.note);
}
/* A raw file picked while revision 9 plays (ours) or the disc does: revision 10 waits, pct of its index known. */
static void waiting(int ours,unsigned pct){
 if(ours)playing(1);else begin_page();
 fact.h.rev=10;fact.pick=10;fact.scan=(uint8_t)pct;fact.keep=ours;fact.size=9;fact.route=0;fact.tracks.n=0;fact.edit=(struct ub_ai_edit){0};
 fact.path=(const uint8_t *)"dub/Film.thd";fact.length=12;
 fact.state=(struct ub_ai_status){.actual=ours?UB_AI_EXTERNAL:UB_AI_DISC,.active=ours?9:0,.pending=UB_AI_PICK};
 publish_audio();if(!ours)audio_ui_create();
}
/* The pick ended for reason; the track before it plays on and is the topic again. */
static void refused(unsigned reason){
 playing(2);
 fact.h.rev=10;fact.keep=1;fact.state=(struct ub_ai_status){.actual=UB_AI_EXTERNAL,.active=10,.reason=(uint8_t)reason};
}
static void wait_card(void){
 waiting(0,7);CHECK(AUD.path && !strcmp(row_value(R_FILE),"Film.thd") && !AUD.action);
 waiting(1,40);fact.state.actual=UB_AI_UNKNOWN;publish_audio();
 CHECK(ea_keepable() && status_is("Finding your place in the file: 40%.") && !strcmp(row_value(R_FILE),"Film.thd"));
 waiting(0,0);fact.state=(struct ub_ai_status){.actual=UB_AI_UNKNOWN,.active=10,.pending=UB_AI_PICK};publish_audio();CHECK(status_is("Preparing..."));   /* a first pick leaving the disc */
 waiting(1,40);CHECK(status_is("Finding your place in the file: 40%. The previous track plays until then."));
 press(KEY_YELLOW,1);CHECK(sends==1 && received.action==UB_AI_CANCEL && received.h.rev==10);
 waiting(1,0);CHECK(status_is("Applying..."));press(KEY_YELLOW,1);CHECK(!sends);      /* the change itself has begun */
 waiting(0,7);CHECK(status_is("Finding your place in the file: 7%. The disc plays until then."));press(KEY_YELLOW,1);CHECK(!sends);
 playing(2);fact.scan=12;publish_audio();CHECK(status_is("Finding your place in the file: 12%."));
 /* the wait belongs to the track page: Yellow there is not the list's View */
 playing(1);EA.view=EA_FILES;listed();page_key(KEY_OK);hl_on_answer(NULL,1,UB_BUS_M_DONE,0,NULL,0);
 fact.h.rev=10;fact.pick=10;fact.keep=1;fact.scan=3;fact.pcm=1;fact.token=0;fact.tracks.n=0;fact.state.pending=UB_AI_PICK;publish_audio();
 audio_ui_tick();CHECK(EA.view==EA_NOW);
}
static void refused_card(void){
 refused(UB_AI_FORMAT);publish_audio();
 CHECK(status_is("This format is not supported. The previous track plays on.") && !strcmp(row_value(R_FILE),"Film.mka"));
 press(KEY_YELLOW,1);CHECK(!sends);
 /* a sync file that is wrong is named with its file until the viewer goes back to the playing track */
 refused(UB_AI_SETTING);fact.error_line=4;fact.failed=(__typeof__(fact.failed)){(const uint8_t *)"New.ac3",7,5,0,0};publish_audio();
 CHECK(status_is("Sync file: line 4 is wrong. The previous track plays on.") && !strcmp(row_value(R_FILE),"New.ac3"));
 press(KEY_GREEN,1);CHECK(!EA.bar);
 press(KEY_YELLOW,1);CHECK(sends==1 && received.action==UB_AI_CANCEL);
 /* taken back: the status is the playing track's own again */
 refused(UB_AI_OK);fact.objects=UB_AI_AUTO_PCM;fact.route=1;publish_audio();
 CHECK(status_is("Original can't be sent on this connection. Playing as PCM."));
}
/* What waits only for the film says how to go on, on the page and in the bar; the index's percentage and a reason go first. */
static void film_texts(void){
 waiting(1,40);fact.film=1;publish_audio();CHECK(status_is("Finding your place in the file: 40%. The previous track plays until then."));
 fact.scan=0;publish_audio();CHECK(status_is("Paused. Press PLAY to apply."));
 fact.film=2;publish_audio();CHECK(status_is("Press PLAY to apply."));
 fact.film=0;publish_audio();CHECK(status_is("Applying..."));
 waiting(0,0);fact.film=1;publish_audio();CHECK(status_is("Paused. Press PLAY to apply."));
 /* Off, and our own return after a refusal */
 playing(2);fact.film=1;fact.state.pending=UB_AI_OFF;publish_audio();CHECK(status_is("Paused. Press PLAY to apply."));
 fact.state.reason=UB_AI_FORMAT;publish_audio();CHECK(status_is("This format is not supported."));
 /* a pick the player is too slow for, over the disc and over the track that plays on */
 fact.film=0;fact.state=(struct ub_ai_status){.actual=UB_AI_DISC,.reason=UB_AI_SLOW};publish_audio();CHECK(status_is("The player can't keep up with this file."));
 fact.keep=1;fact.state=(struct ub_ai_status){.actual=UB_AI_EXTERNAL,.active=fact.h.rev,.reason=UB_AI_SLOW};publish_audio();
 CHECK(status_is("The player can't keep up with this file. The previous track plays on."));fact.keep=0;
 /* the bar */
 playing(1);EA.row=2;press(KEY_OK,1);press(KEY_RIGHT,1);press(KEY_OK,1);CHECK(EA.bar && sends==1);
 hl_on_answer(NULL,1,UB_BUS_M_DONE,0,NULL,0);
 fact.h.rev=10;fact.film=1;fact.keep=1;fact.action=UB_AI_EDIT;fact.route=0;fact.state.pending=UB_AI_PICK;publish_audio();
 EA.barw=(Widget)&evp;ea_bar();EA.barw=NULL;                          /* the fixture builds no window */
 CHECK(EA.bar && !strcmp(last_text,"Paused. Press PLAY to apply."));
}
static const char *tick_at(uint64_t ms){clock_at=ms;told[0]=0;audio_ui_tick();return told;}
/* One line over the film for a wait of three seconds, when the film is in view, and one for what became of it. */
static void wait_notice(void){
 waiting(0,5);m.active=0;
 CHECK(!*tick_at(1000) && !*tick_at(3900) && !EA.note);
 CHECK(!*tick_at(4100));                                        /* OPTIONS is open: the page says it */
 film_in_view=1;
 CHECK(!strcmp(tick_at(4200),"Finding your place in the audio file. It starts by itself.") && !*tick_at(9000));
 fact.scan=0;publish_audio();CHECK(!*tick_at(9100));publish_audio();
 fact.keep=0;stop(UB_AI_FORMAT,4);
 CHECK(!strcmp(tick_at(9200),"External audio stopped: format not supported") && !*tick_at(9300));
 waiting(0,5);m.active=0;tick_at(1000);CHECK(*tick_at(4000));     /* and one the player is too slow for */
 fact.scan=0;fact.keep=0;stop(UB_AI_SLOW,4);
 CHECK(!strcmp(tick_at(9200),"The player can't keep up with this file.") && !*tick_at(9300));
 /* a jump in the playing file */
 playing(2);m.active=0;fact.scan=50;publish_audio();
 CHECK(!*tick_at(1000) && !strcmp(tick_at(4000),"Finding your place in the audio file. The sound returns by itself."));
 /* a refused file while the track before it plays on: once, also when its wait was told; not for a track taken back */
 for(int wait=0;wait<2;wait++){
  waiting(1,5);m.active=0;tick_at(1000);if(wait)CHECK(*tick_at(4000));
  fact.scan=0;fact.state=(struct ub_ai_status){.actual=UB_AI_EXTERNAL,.active=10,.reason=UB_AI_FORMAT};publish_audio();
  CHECK(!strcmp(tick_at(4100),"The new audio file can't be played. The previous track plays on."));
  publish_audio();CHECK(!*tick_at(4200));
 }
 waiting(1,5);m.active=0;fact.h.rev=11;fact.scan=0;fact.state=(struct ub_ai_status){.actual=UB_AI_EXTERNAL,.active=11};publish_audio();
 CHECK(!*tick_at(1000));
 film_in_view=0;clock_at=0;
}
/* Key handling while a bar, list or track selection dialog is open. */
static void bar_review(void){
 /* the fixture builds no window: the bar is opened with none, then the page's window stands in */
 playing(1);
 press(KEY_GREEN,1);CHECK(EA.bar);press(KEY_RED,1);CHECK(EA.bar && !sends);
 m.hidden=1;m.window=(Widget)&evp;
 CHECK(page_key(0x90u)==PK_OTHER && !EA.bar && !m.hidden);   /* a key >= 0x90 that reaches the menu: the bar goes,
                                                                 * stock's column shows. PAUSE and PLAY never reach it
                                                                 * (apl_mgr sends them to apl_bdv) */
 m.window=NULL;
 press(KEY_GREEN,1);press(KEY_RIGHT,1);press(KEY_OK,1);CHECK(sends==1 && EA.bar);
 hl_on_answer(NULL,1,UB_BUS_M_DONE,0,NULL,0);
 fact.h.rev=10;fact.keep=1;fact.state.pending=UB_AI_PICK;fact.action=UB_AI_EDIT;fact.route=0;ub_bus_put32(fact.edit.v,130);publish_audio();
 press(KEY_OK,1);CHECK(EA.bar && sends==1);                  /* a second OK while Applying: the bar stays */
 /* engage gone: a key that would send says it cannot */
 audio_ui_topic(NULL,0);EA.bar=0;press(KEY_RED,1);CHECK(sends==1 && EA.error && !strcmp(EA.error,"Not possible right now."));
}
static void list_review(void){
 /* "Same" again on a 25 fps disc: no question, nothing sent, on the original route and on PCM */
 playing(2);EA.row=5;press(KEY_OK,1);CHECK(EA.dialog==EA_LIST && !EA.choice);
 press(KEY_OK,1);CHECK(!EA.dialog && !sends);
 playing(1);EA.row=5;press(KEY_OK,1);press(KEY_OK,1);CHECK(!EA.dialog && !sends);
 /* a source other than Same on the original route asks PCM first */
 playing(2);EA.row=5;press(KEY_OK,1);press(KEY_DOWN,1);press(KEY_OK,1);CHECK(EA.dialog==EA_PCM && EA.pending[5]==1 && !sends);
 /* <- on Level asks PCM with the step it asked for */
 playing(2);EA.row=3;press(KEY_LEFT,1);CHECK(EA.dialog==EA_PCM && EA.pending[4]==3);
 press(KEY_DOWN,1);press(KEY_OK,1);CHECK(sends==1 && received.pcm==1 && received.edit.v[4]==3);
 /* a list left open while a change is Applying: its OK sends nothing */
 playing(1);EA.row=5;press(KEY_OK,1);press(KEY_DOWN,1);
 fact.h.rev=10;fact.keep=1;fact.state.pending=UB_AI_PICK;fact.action=UB_AI_EDIT;publish_audio();
 press(KEY_OK,1);CHECK(!sends);
 /* a refused pick's card: only Sync file opens a list */
 begin_page();fact.state.reason=UB_AI_SETTING;fact.error_line=4;
 fact.failed=(__typeof__(fact.failed)){(const uint8_t *)"Film.ac3",8,5,0,0};publish_audio();audio_ui_create();
 EA.row=3;press(KEY_OK,1);CHECK(!EA.dialog);
 EA.row=4;press(KEY_OK,1);CHECK(EA.dialog==EA_LIST);
}
static void files_review(void){
 begin_page();audio_ui_create();m.info=(Widget)info_text;fact.h.media=0;publish_audio();
 hl.model.link_up=1;hl.model.fresh=HM_FRESH_STORE;hl.model.store=(struct ub_store_state_hdr){.boot_lo=7};
 ea_render_files();CHECK(!strcmp(info_text,"No USB stick."));
 hl.model.store.boot_hi=1;ea_render_files();CHECK(!strcmp(info_text,"Not possible right now."));
 hl.model.store.boot_hi=0;hl.model.fresh=0;ea_render_files();CHECK(!strcmp(info_text,"Not possible right now."));
 struct ub_item list[3]={{.kind=UB_KIND_DIR,.name="..",.path="/mnt/usb"},{.kind=UB_KIND_AUDIO,.path="/mnt/usb/dub/A.mka",.size=7},
                         {.kind=UB_KIND_AUDIO,.path="/elsewhere/B.mka",.size=8}};
 const struct ub_item *rows=NULL,*parent=NULL;
 begin_page();audio_ui_create();ea_list(0,"/mnt/usb/dub");
 fl_catalogue_kind(UB_LIST_AUDIO_FOLDER,UB_OK,3,list,"/mnt/usb/dub","");audio_ui_tick();
 CHECK(ea_shown(ea_files(&rows),&rows,&parent)==2 && parent && !strcmp(rows[0].path,"/mnt/usb/dub/A.mka"));
 page_key(KEY_OK);CHECK(sends==1 && received.length==9 && !memcmp(received.path,"dub/A.mka",9));
 begin_page();audio_ui_create();ea_list(0,"/mnt/usb/dub");
 fl_catalogue_kind(UB_LIST_AUDIO_FOLDER,UB_OK,3,list,"/mnt/usb/dub","");audio_ui_tick();
 page_key(KEY_DOWN);page_key(KEY_OK);CHECK(!sends);           /* a row without the stick's prefix is never picked */
 page_key(KEY_BACK);CHECK(!fl_listing.flat && !strcmp(fl_listing.path,"/mnt/usb"));   /* RETURN: the parent folder */
 /* a listing that failed is the stick's, never a file's */
 begin_page();audio_ui_create();ea_list(1,"/mnt/usb");fl_catalogue_kind(UB_LIST_AUDIO_FLAT,-5,0,NULL,"/mnt/usb","");audio_ui_tick();
 CHECK(EA.error && !strcmp(EA.error,"Cannot read the USB stick."));
 ea_list(0,"/mnt/usb");fl_catalogue_kind(UB_LIST_AUDIO_FOLDER,UB_IO_ERROR,0,NULL,"/mnt/usb","Read failed");audio_ui_tick();
 fl_catalogue(UB_OK,0,NULL,"/mnt/usb","Another list");CHECK(EA.error&&!strcmp(EA.error,"Read failed"));
 page_key(KEY_OK);sl.list_state=5;audio_ui_tick();
 CHECK(EA.listed==3&&EA.error&&!strcmp(EA.error,UB_LIST_MEMORY)&&!sub_link_audio_end());
 page_key(KEY_OK);CHECK(EA.listed==1&&!EA.error);
}
/* The track question over FILES; NOW once the pick is past it. */
static void chooser_view(void){
 begin_page();listed();page_key(KEY_OK);hl_on_answer(NULL,1,UB_BUS_M_DONE,0,NULL,0);
 list_workers();audio_ui_tick();CHECK(EA.dialog==EA_CHOOSE);
 refuse_set=1;page_key(KEY_RED);refuse_set=0;audio_ui_tick();CHECK(sends==1 && EA.dialog==EA_CHOOSE && EA.own.load);
 page_key(KEY_RED);audio_ui_tick();CHECK(sends==2 && EA.dialog==EA_CHOOSE && received.action==UB_AI_OFF);
 hl_on_answer(NULL,2,UB_BUS_M_REFUSED,0,NULL,0);audio_ui_tick();CHECK(EA.dialog==EA_CHOOSE && EA.own.load);
 page_key(KEY_RED);hl_on_answer(NULL,3,UB_BUS_M_DONE,0,NULL,0);audio_ui_tick();CHECK(sends==3 && !EA.dialog && !EA.own.load);
 begin_page();listed();page_key(KEY_OK);hl_on_answer(NULL,1,UB_BUS_M_DONE,0,NULL,0);list_workers();audio_ui_tick();
 page_key(KEY_RED);fact.h.rev++;fact.choosing=0;fact.action=UB_AI_OFF;fact.state.pending=UB_AI_OFF;publish_audio();
 audio_ui_tick();hl_on_answer(NULL,2,UB_BUS_M_DONE,0,NULL,0);audio_ui_tick();CHECK(!EA.dialog && !EA.own.load && sends==2);
 playing(1);fact.state.actual=UB_AI_UNKNOWN;publish_audio();audio_ui_tick();
 CHECK(!ea_editable() && ea_on() && !strcmp(row_value(R_FILE),"Film.mka"));
 /* A held track can start in a long gap, before any file AU has played. */
 EA.row=6;page_key(KEY_OK);CHECK(EA.dialog==EA_FORGET);page_key(KEY_BACK);
 page_key(KEY_RED);CHECK(sends==1 && received.action==UB_AI_OFF);
 begin_page();listed();page_key(KEY_OK);hl_on_answer(NULL,1,UB_BUS_M_DONE,0,NULL,0);
 list_workers();audio_ui_tick();CHECK(EA.dialog==EA_CHOOSE && EA.view==EA_FILES);
 page_key(KEY_OK);hl_on_answer(NULL,2,UB_BUS_M_DONE,0,NULL,0);
 fact.h.rev=7;fact.action=UB_AI_CHOOSE;fact.choosing=0;fact.token=2;publish_audio();audio_ui_tick();
 CHECK(EA.view==EA_NOW);
 /* a format without tracks goes to NOW as soon as engage names the pick */
 begin_page();listed();page_key(KEY_OK);hl_on_answer(NULL,1,UB_BUS_M_DONE,0,NULL,0);
 fact.h.rev=6;fact.action=UB_AI_PICK;fact.pick=6;fact.state.pending=UB_AI_PICK;fact.path=(const uint8_t *)"dub/A.ac3";fact.length=9;fact.size=9;
 publish_audio();audio_ui_tick();CHECK(EA.view==EA_NOW);
}
/* RED's answer never comes (engage hangs, or its link is down and stays down): RETURN still leaves every question. */
static void return_without_answer(void){
 playing(1);EA.row=6;press(KEY_OK,1);CHECK(EA.dialog==EA_FORGET);
 press(KEY_RED,1);hl_on_answer(NULL,1,UB_BUS_M_UNKNOWN,0,NULL,0);audio_ui_tick();
 CHECK(sends==1 && EA.dialog==EA_FORGET);press(KEY_OK,1);CHECK(EA.dialog==EA_FORGET && sends==1);
 press(KEY_BACK,1);CHECK(!EA.dialog && sends==1);
 playing(1);EA.row=6;press(KEY_OK,1);press(KEY_RED,1);hl.ready=0;hl_on_link(NULL,0);audio_ui_tick();
 press(KEY_BACK,1);CHECK(!EA.dialog && sends==1);hl.ready=1;
 /* the open track question: closed at once, and the pick taken back only if RED turns out to be refused */
 begin_page();listed();page_key(KEY_OK);hl_on_answer(NULL,1,UB_BUS_M_DONE,0,NULL,0);list_workers();audio_ui_tick();
 page_key(KEY_RED);page_key(KEY_BACK);audio_ui_tick();CHECK(!EA.dialog && sends==2);
 hl_on_answer(NULL,2,UB_BUS_M_REFUSED,0,NULL,0);audio_ui_tick();audio_ui_tick();CHECK(sends==3 && received.action==UB_AI_CANCEL);
 begin_page();listed();page_key(KEY_OK);hl_on_answer(NULL,1,UB_BUS_M_DONE,0,NULL,0);list_workers();audio_ui_tick();
 page_key(KEY_RED);page_key(KEY_BACK);hl_on_answer(NULL,2,UB_BUS_M_DONE,0,NULL,0);audio_ui_tick();CHECK(!EA.dialog && sends==2);
}
/* A refused CANCEL is not sent again at every tick: the next revision settles it. */
static void cancel_once(void){
 begin_page();listed();page_key(KEY_OK);hl_on_answer(NULL,1,UB_BUS_M_DONE,0,NULL,0);
 close_child(0);list_workers();audio_ui_tick();
 CHECK(sends==2 && received.action==UB_AI_CANCEL);
 hl_on_answer(NULL,2,UB_BUS_M_REFUSED,0,NULL,0);audio_ui_tick();audio_ui_tick();CHECK(sends==2);
}
/* Revisions begin anew with each playlist, so the second choice taken back is another one, with the first one's revision. */
static void cancel_new_load(void){
 begin_page();
 for(unsigned i=0;i<2;i++){
  fact=(struct ub_ai_topic){.h={.boot=7,.pid=1,.birth=2,.load=3+i,.media=4},.state={.actual=UB_AI_DISC}};
  publish_audio();audio_ui_create();listed();
  page_key(KEY_OK);CHECK(sends==2*i+1 && received.action==UB_AI_PICK);
  hl_on_answer(NULL,sends,UB_BUS_M_DONE,0,NULL,0);list_workers();audio_ui_tick();
  CHECK(EA.dialog==EA_CHOOSE && EA.own.rev==1);
  page_key(KEY_BACK);CHECK(sends==2*i+2 && received.action==UB_AI_CANCEL && received.h.load==3+i);
  hl_on_answer(NULL,sends,UB_BUS_M_DONE,0,NULL,0);
 }
}
/* Sound Settings as Operation Menu's row (hosts/dispsrv/sound_row.h). A model of the stock pieces the
 * row meets, including the root builder 0x187d48 (lists categories 0-3 by 0x1877c4(c,-1),
 * which is hooked), the page builder 0x187f18 for page 1 (types of the list in order, states 1/2/3 kept,
 * the first 1/3 selected), the open loop 0x189d10 (builds the first four tiles' pages) and the keys of
 * 0x194878 the row meets (OK enters a child, building it; RETURN and ◄ leave a page 1-4 for the column,
 * resetting its selection; ◄ on 0x70 of page 3 stays). The payload's hooks are the real ones. */
static unsigned char st_list[32];
static uint16_t st_text[0x71];
static unsigned st_live[0x80],st_grey[0x80],st_tiles,st_entered[16],st_nentered,st_hidden,st_keys[8],st_nkeys;
static struct descriptor *st_rows(unsigned page){return (struct descriptor *)((char *)context+ROW_OFF+300u*page);}
static unsigned st_state(unsigned type,int page,unsigned a,unsigned b){
 (void)a;(void)b;
 if(page==-1)return type<4&&(st_tiles>>type&1)?3u:0u;
 if(page==1)return st_grey[type]?2u:st_live[type]?3u:0u;
 return 0;
}
static unsigned st_root(int update){
 struct descriptor *r=st_rows(0);unsigned n=0;(void)update;
 memset(r,0,15*sizeof *r);
 for(unsigned c=0;c<4;c++)if(ub_hook_row_state(c,-1,0,0)==3u)r[n++]=(struct descriptor){c,0,0x100+c,3,(int32_t)c+1};
 *field(context,COUNT_OFF)=n;*field(context,ENABLED_OFF)=n;*field(context,SELECT_OFF)=0;
 return n;
}
static unsigned st_page(int page){
 struct descriptor *r=st_rows((unsigned)page);unsigned n=0,live=0;
 if(page!=1)return 0;
 *field(context,SELECT_OFF+4)=0xff;
 for(const unsigned char *t=ub_page1_list;*t!=0xff;t++){
  unsigned s=ub_hook_row_state(*t,1,0,0);
  if(s<1||s>3)continue;
  r[n]=(struct descriptor){*t,*t>=4?1u:0u,0x200u+*t,s,*t==0x0c?0xb:-1};
  if(s!=2){live++;if(n<*field(context,SELECT_OFF+4))*field(context,SELECT_OFF+4)=n;}
  n++;
 }
 *field(context,COUNT_OFF+4)=n;*field(context,ENABLED_OFF+4)=live;return n;
}
static void st_enter(int page){if(page>=1&&page<=15){st_entered[st_nentered++&15]=(unsigned)page;(void)ub_hook_page_builder(page);}}
static void st_hide(int page){st_hidden|=1u<<page;}
static unsigned st_key_of(void *ev){(void)ev;return evbuf[0x30/4];}
static int st_router(void){
 unsigned key=evbuf[0x30/4],page=*field(context,PAGE_OFF),*sel=field(context,SELECT_OFF+4*page);
 struct descriptor *r=st_rows(page);
 st_keys[st_nkeys++&7]=key;
 if(key==KEY_OK){
  if(!page)*field(context,PAGE_OFF)=(uint32_t)r[*sel].child;
  else if(r[*sel].child>0){st_enter(r[*sel].child);*field(context,PAGE_OFF)=(uint32_t)r[*sel].child;}
 }else if(page>=1&&page<=4&&(key==KEY_BACK||(key==KEY_LEFT&&!(page==3&&r[*sel].id==0x70)))){
  unsigned i=*field(context,COUNT_OFF+4*page);
  while(i--)if((r[i].state&~2u)==1u)*sel=i;
  *field(context,PAGE_OFF)=0;
 }
 return 0;
}
/* 0x188e4c shows a page 1-4 only while the selected root descriptor's child is that page */
static int st_page_shown(void){
 unsigned p=*field(context,PAGE_OFF);
 return !p||p>4||st_rows(0)[*field(context,SELECT_OFF)].child==(int32_t)p;
}
static void st_begin(void){
 static const unsigned char list[]={4,5,9,6,0x1f,0x0a,8,7,0x0c,0x0b,0x0d,0x0e,0x0f,0x10,0x11,0x13,0x14,0x15,0x16,0x18,0x19,0x1a,0x1b,0x17,0x1c,0x1d,0x1e,0x40,0x59,0xff};
 begin_page();m.active=0;m.ctx=NULL;m.owner=NULL;
 memcpy(st_list,list,sizeof list);memset(st_live,0,sizeof st_live);memset(st_grey,0,sizeof st_grey);
 st_live[4]=st_live[0x0c]=st_live[0x0d]=st_live[0x0e]=1;   /* a 2D BD film, as captured */
 st_tiles=7;st_text[2]=0x7b2a;st_nentered=st_hidden=st_nkeys=0;
 ub_original_root_builder=st_root;ub_original_row_state=st_state;ub_original_page_builder=st_page;
 ub_page_enter=st_enter;ub_page_hide=st_hide;ub_row_text=st_text;ub_page1_list=st_list;
 ub_original_key_router=st_router;ub_get_key=st_key_of;ub_event=&evp;evbuf[0x1c/4]=2;evbuf[0x20/4]=0x36;
}
static void st_open(void){
 (void)ub_hook_root_builder(1);
 for(int i=3;i>=0;i--){struct descriptor *d=&st_rows(0)[i];if(d->state==3u){*field(context,SELECT_OFF)=(uint32_t)i;st_enter(d->child);}}
 *field(context,SELECT_OFF)=0;*field(context,PAGE_OFF)=0;
}
static void st_press(unsigned key){evbuf[0x24/4]=1;evbuf[0x30/4]=key;st_nkeys=0;(void)ub_hook_key_router();}
static int st_find(unsigned page,unsigned id){
 for(unsigned i=0;i<*field(context,COUNT_OFF+4*page);i++)if(st_rows(page)[i].id==id)return (int)i;
 return -1;
}
/* The tile goes, the category is parked outside the count and its page is built and hidden. */
static void sound_tile(void){
 st_begin();st_open();
 unsigned n=*field(context,COUNT_OFF);struct descriptor *root=st_rows(0);
 CHECK(m.sound_on && m.count>=2 && n==2+m.count && root[0].child==1 && root[1].child==2 && root[2].id==0 && root[2].child==0 &&
       m.kinds[0]==PAGE_AUDIO);
 for(unsigned i=0;i<n;i++)CHECK(root[i].id!=2||root[i].state!=3);
 CHECK(m.sound_park==n && root[n].id==2 && root[n].state==0 && root[n].child==3);
 CHECK(st_nentered>=1 && st_entered[0]==3 && (st_hidden&8));
}
/* The row: right under Soundtrack wherever it is, first when it is masked out; the label from the table. */
static void sound_place(void){
 st_begin();st_rows(1)[9].state=3;st_open();   /* a stale tail state: ▲▼ scans all 15 */
 struct descriptor *r=st_rows(1);
 CHECK(*field(context,COUNT_OFF+4)==5 && *field(context,ENABLED_OFF+4)==5 && r[0].id==4 && r[1].id==2 && r[2].id==0x0c);
 CHECK(r[1].type==0 && r[1].label==0x7b2a && r[1].state==3 && r[1].child==3 && *field(context,SELECT_OFF+4)==0);
 CHECK(r[5].state==0 && r[9].state==0);
 /* Soundtrack masked, the first row grey: the row first and selected */
 st_begin();st_live[4]=0;st_grey[0x0c]=1;st_open();r=st_rows(1);
 CHECK(r[0].id==2 && r[1].id==0x0c && *field(context,SELECT_OFF+4)==0 && *field(context,ENABLED_OFF+4)==3);
 /* Soundtrack after other rows (a list in another order: the row follows Soundtrack, not an index) */
 st_begin();st_list[0]=5;st_list[1]=9;st_list[2]=4;st_live[5]=st_live[9]=1;st_open();
 CHECK(st_find(1,4)==2 && st_rows(1)[3].id==2 && st_rows(1)[4].id==0x0c);
}
/* Into the sound page from the row, back to the row, the Sound Effect key, ◄ on Analogue Volume. */
static void sound_keys(void){
 st_begin();st_open();
 st_press(KEY_OK);CHECK(*field(context,PAGE_OFF)==1);
 *field(context,SELECT_OFF+4)=1;st_press(KEY_OK);
 CHECK(*field(context,PAGE_OFF)==3 && *field(context,SELECT_OFF)==m.sound_park && st_page_shown());
 st_press(KEY_BACK);
 CHECK(*field(context,PAGE_OFF)==1 && *field(context,SELECT_OFF)==0 && *field(context,SELECT_OFF+4)==1 && st_page_shown());
 CHECK(st_nkeys==2 && st_keys[0]==KEY_BACK && st_keys[1]==KEY_OK && evbuf[0x30/4]==KEY_BACK);
 st_press(KEY_BACK);CHECK(*field(context,PAGE_OFF)==0 && st_nkeys==1);
 /* ◄: on Analogue Volume stock's own (it stays); elsewhere back to the row */
 st_press(KEY_OK);*field(context,SELECT_OFF+4)=1;st_press(KEY_OK);
 st_rows(3)[0]=(struct descriptor){0x70,0,0,3,-1};st_rows(3)[1]=(struct descriptor){0x61,0,0,3,-1};*field(context,COUNT_OFF+12)=2;
 *field(context,SELECT_OFF+12)=0;st_press(KEY_LEFT);CHECK(*field(context,PAGE_OFF)==3 && st_nkeys==1);
 *field(context,SELECT_OFF+12)=1;st_press(KEY_LEFT);
 CHECK(*field(context,PAGE_OFF)==1 && *field(context,SELECT_OFF+4)==1 && st_keys[1]==KEY_OK && evbuf[0x30/4]==KEY_LEFT);
 /* the Sound Effect key's jump (0x193588: the first root slot whose child is 3), then RETURN */
 st_press(KEY_BACK);
 for(unsigned i=0;i<15;i++)if(st_rows(0)[i].child==3){*field(context,SELECT_OFF)=i;break;}
 *field(context,PAGE_OFF)=3;CHECK(*field(context,SELECT_OFF)==m.sound_park && st_page_shown());
 st_press(KEY_BACK);CHECK(*field(context,PAGE_OFF)==1 && st_rows(1)[*field(context,SELECT_OFF+4)].id==2);
 /* Soundtrack masked: the row is first, and RETURN finds it there */
 st_begin();st_live[4]=0;st_open();
 st_press(KEY_OK);*field(context,SELECT_OFF+4)=0;st_press(KEY_OK);CHECK(*field(context,PAGE_OFF)==3);
 *field(context,SELECT_OFF+4)=2;st_press(KEY_BACK);CHECK(*field(context,PAGE_OFF)==1 && *field(context,SELECT_OFF+4)==0);
 /* RETURN under a Helper overlay (the router hands the event to stock as it came): the column on Operation Menu */
 st_begin();st_open();st_press(KEY_OK);*field(context,SELECT_OFF+4)=1;st_press(KEY_OK);
 m.active=1;m.overlay=1;st_press(KEY_BACK);m.active=0;m.overlay=0;
 CHECK(*field(context,PAGE_OFF)==0 && *field(context,SELECT_OFF)==0 && st_nkeys==1);
 /* no key event to hand on: stock's RETURN alone, the column on Operation Menu, never on the parked entry */
 st_begin();st_open();st_press(KEY_OK);*field(context,SELECT_OFF+4)=1;st_press(KEY_OK);
 evbuf[0x20/4]=0;st_press(KEY_BACK);CHECK(*field(context,PAGE_OFF)==0 && *field(context,SELECT_OFF)==0 && st_nkeys==1);
}
/* Where the rule is false the column and the pages are stock's. */
static void sound_off(void){
 for(int k=0;k<4;k++){
  st_begin();
  if(k==0)*field(context,0x33f8)=3;
  if(k==1)st_tiles=6;
  if(k==2)for(int i=0;i<15;i++)st_live[st_list[i]]=1;
  if(k==3){fact.h.load=0;publish_audio();}
  st_open();
  int tile=0;for(unsigned i=0;i<*field(context,COUNT_OFF);i++)tile|=st_rows(0)[i].id==2&&st_rows(0)[i].state==3;
  CHECK(tile && !m.sound_on && !m.sound_park && st_find(1,2)<0);
 }
 /* OPTIONS gone: stock's own answer for the tile again (its open check asks it) */
 st_begin();st_open();CHECK(m.sound_on);owner_destroyed(m.owner,0);
 CHECK(!m.sound_on && !m.sound_park && ub_hook_row_state(2,-1,0,0)==3);
 /* fourteen rows: the fifteenth is the row */
 st_begin();for(int i=0;i<14;i++)st_live[st_list[i]]=1;st_open();
 CHECK(m.sound_on && *field(context,COUNT_OFF+4)==15 && st_find(1,2)==1);
}
/* The FILES list with more files than rows scrolls in the pages window's one bar (options_page.c makes it,
 * here on a stand-in container): the stock indicator at the list's first shown row, its arrows as libctk
 * draws them (vscroll_fake.h); NOW, whose rows fit, hides it. */
static void files_scroll(void){
 static struct ub_item list[13];static char fixed;struct vs_bar *b;
 begin_page();audio_ui_create();
 m.scroll=ui_vscroll_new((Widget)&fixed,"ub820_page_scroll_ScrA_18",PAGE_SCROLL_X,SUBS_ROW_Y,PAGE_SCROLL_W,PAGE_SCROLL_H);
 CHECK(m.scroll!=NULL);if(!m.scroll)return;
 b=vs_bar(m.scroll);
 for(unsigned i=0;i<13;i++){list[i].kind=UB_KIND_AUDIO;list[i].size=9;snprintf(list[i].path,sizeof list[i].path,"/mnt/usb/dub/F%02u.mka",i);}
 ea_list(1,"/mnt/usb");fl_catalogue_kind(UB_LIST_AUDIO_FLAT,UB_OK,13,list,"/mnt/usb","");audio_ui_tick();
 EA.view=EA_FILES;m.preview=0;m.selected=0;audio_ui_render();
 CHECK(b->shown && !b->up && b->down && b->range==b->watched && vs_field(m.scroll,5)==13.0f && vs_field(m.scroll,6)==0.0f && vs_field(m.scroll,9)==(float)VIEW_ROWS);
 m.selected=12;audio_ui_render();
 CHECK(m.first==3 && b->shown && b->up && !b->down && vs_field(m.scroll,6)==3.0f);
 struct ub_item *v=calloc(1000,sizeof *v);assert(v);
 for(unsigned i=0;i<1000;i++){v[i].kind=UB_KIND_AUDIO;v[i].size=9+i;snprintf(v[i].path,256,"/mnt/usb/Film%04u.mka",i+1);}
 static const unsigned totals[]={99,100,301,999,1000};
 static const char *want[]={"99 / 99","100/100","301/301","999/999","1000"};
 m.counter=(Widget)count_text;m.info=(Widget)info_text;
 for(unsigned i=0;i<5;i++){
  unsigned n=totals[i];ea_list(0,"/mnt/usb");fl_catalogue_kind(UB_LIST_AUDIO_FOLDER,UB_OK,n,v,"/mnt/usb","");audio_ui_tick();
  page_key(KEY_UP);audio_ui_render();CHECK(m.selected==n-1&&!strcmp(count_text,want[i]));
 }
 page_key(KEY_OK);CHECK(sends==1&&received.size==1008&&!memcmp(received.path,"Film1000.mka",12));
 ea_list(0,"/mnt/usb");fl_catalogue_kind(UB_LIST_AUDIO_FOLDER,UB_LIMIT,1,v,"/mnt/usb","Stopped after 8192 entries; use subfolders");audio_ui_tick();
 first_button=0;replace_list=1;ea_render_files();
 CHECK(!replace_list&&!strcmp(first_text,"Film0001.mka")&&strstr(info_text,"8192"));
 free(v);
 EA.view=EA_NOW;audio_ui_render();CHECK(!b->shown);
 m.scroll=NULL;
}
int main(void){
 UB_CASE(0,picker_scope);UB_CASE(0,late_cancel);UB_CASE(0,track_answer);
 UB_CASE(0,bar_review);UB_CASE(0,list_review);UB_CASE(0,files_review);UB_CASE(0,chooser_view);UB_CASE(0,cancel_once);UB_CASE(0,return_without_answer);UB_CASE(0,cancel_new_load);
 UB_CASE(0,card_texts);UB_CASE(0,bar_keys);UB_CASE(0,pcm_question);
 UB_CASE(0,pcm_question_end);UB_CASE(0,pcm_question_lost);UB_CASE(0,pcm_question_remembered);UB_CASE(0,pcm_question_applying);UB_CASE(0,pcm_question_no_card);
 UB_CASE(0,page_auto);UB_CASE(0,page_original_again);UB_CASE(0,page_pick_pcm_from_auto);UB_CASE(0,page_sync_keeps_auto);UB_CASE(0,page_ignore_keeps_auto);
 UB_CASE(0,page_auto_to_pcm_says);UB_CASE(0,page_cuts_text);
 UB_CASE(0,pcm_route);UB_CASE(0,now_actions);UB_CASE(0,notice_rule); UB_CASE(0,restart_texts);UB_CASE(0,wait_card);UB_CASE(0,refused_card);UB_CASE(0,film_texts);UB_CASE(0,wait_notice);
 UB_CASE(0,cancel_recorded);UB_CASE(0,track_route);UB_CASE(0,notice_recorded);UB_CASE(0,sound_tile);UB_CASE(0,sound_place);UB_CASE(0,sound_keys);UB_CASE(0,sound_off);UB_CASE(0,files_scroll);UB_CASE(0,output_single);
 if(ub_case_finish()||failures)return 1;
 puts("audio_ui_test passed");return 0;
}
