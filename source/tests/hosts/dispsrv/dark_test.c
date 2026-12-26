/* Dark menus in apl_dispsrv (hosts/dispsrv/dark.c with platform/ui/theme.c) through the menu payload's real code
 * on menu_fixture.h, GTK's side recorded by dark_fake.h:
 *   gate      one table: the option On, and one thing still open (an OPTIONS slot, Helper's overlay, its page or
 *             value list): nothing applies and the row says it waits; all closed: applied once
 *   restyle   every window re-styled and redrawn, every disabled CTK button and selector in its tree (inside
 *             containers, a selector's own button too) fetches its disabled style again, then gdk_flush
 *   fail      a re-parse that takes nothing: no re-style, the row says so, no retry until the option changes */
#define DARK_DIR "/tmp/ub820-dark-test"
#define UB_PIXMAPS DARK_DIR
#define STOCK_SHEET "/tmp/ub820-dark-test.rc"
#include "tests/hosts/dispsrv/menu_fixture.h"
#define UB_CASE_TEST "dark_test"
#include "tests/ub_test_case.h"
static int failures;
#define CHECK(x) do { if (!(x)) { failures++; printf("FAIL dark_test: case %s: %d %s\n", ub_case_now, __LINE__, #x); if (getenv("UB820_TEST_FAILFAST")) exit(1); } } while (0)

static uint32_t context[0x3500 / sizeof(uint32_t)];
static void *ctx_of(int kind) { return kind == 0x27 ? context : 0; }
/* the option as engage publishes it (every other option not offered) */
static void option(int dark) {
 int32_t v[UB_SYS_O_LAST + 1];
 for (unsigned i = 0; i <= UB_SYS_O_LAST; i++) v[i] = -1;
 v[UB_SYS_O_DARK_MENUS] = dark;
 sys_feed_init(0, UB_SYS_LOG_OFF, v); sys_feed_send();
}
static void fresh(void) {
 FILE *f = fopen(STOCK_SHEET, "w");
 fputs("style \"a\"\n{\n  bg[NORMAL] = \"#D0D0D0\"\n}\n", f); fclose(f);
 memset(&sf, 0, sizeof sf); memset(&dk, 0, sizeof dk); dk.failed = -1; memset(context, 0, sizeof context); memset(&m, 0, sizeof m);
 ovm.state = UB_OV_S_NONE; ub_get_ctx = ctx_of; df_reset();
 option(0); dark_tick();
}
static void gate(void) {
 static const struct { unsigned slot; uint32_t ov; int window, list, busy; } open_rows[] = {
  { 0, UB_OV_S_NONE, 0, 0, 0 }, { 35, UB_OV_S_NONE, 0, 0, 0 },                          /* first and last OPTIONS slot */
  { 99, UB_OV_S_MODAL, 0, 0, 0 }, { 99, UB_OV_S_PAGE, 0, 0, 0 },                         /* Helper's overlay */
  { 99, UB_OV_S_NONE, 0, 0, 1 },
  { 99, UB_OV_S_NONE, 1, 0, 0 }, { 99, UB_OV_S_NONE, 0, 1, 0 },                          /* its page, its value list */
 };
 static int token;
 for (unsigned i = 0; i < sizeof open_rows / sizeof *open_rows; i++) {
  fresh(); option(1);
  if (open_rows[i].slot < 36) context[0x400 / 4 + open_rows[i].slot] = 1;
  ovm.phase = open_rows[i].busy ? UB_OV_P_CLOSING : UB_OV_P_IDLE;
  ovm.state = open_rows[i].ov; m.window = open_rows[i].window ? (Widget)&token : 0; m.list = open_rows[i].list ? (Widget)&token : 0;
  dark_tick(); dark_tick();
  CHECK(!df.parses && !df.reparses && dark_state() == DARK_WAITING);
  ovm.phase = UB_OV_P_IDLE;
  context[0x400 / 4 + (open_rows[i].slot < 36 ? open_rows[i].slot : 0)] = 0; ovm.state = UB_OV_S_NONE; m.window = m.list = 0;
  dark_tick(); dark_tick();
  CHECK(df.parses == 1 && df.reparses == 1 && dk.sheet.dark == 1 && dark_state() == DARK_IN_PLACE && df.flushed == 1);
 }
 option(0); dark_tick(); CHECK(df.parses == 1 && df.reparses == 2 && dk.sheet.dark == 0);   /* back: registered once */
}
static void restyle(void) {
 static struct df_widget win, fixed, button, label, selector, sel_button, win2;
 fresh();
 df_make(&win, DF_WINDOW, 0); df_make(&fixed, DF_FIXED, &win); df_make(&button, DF_BUTTON, &fixed); df_make(&label, DF_LABEL, &fixed);
 df_make(&selector, DF_SELECTOR, &fixed); df_make(&sel_button, DF_BUTTON, &selector); df_make(&win2, DF_WINDOW, 0);
 DF_FLAG(&button, 0x4c) = 1; DF_FLAG(&selector, 0x48) = 1; DF_FLAG(&sel_button, 0x4c) = 1;
 df_top[0] = &win; df_top[1] = &win2; df_tops = 2;
 option(1); dark_tick();
 CHECK(df.reset == 2 && df.drawn == 2 && df.flushed == 1);
 CHECK(df.refetch_button == 2 && df.refetch_selector == 1 && DF_FLAG(&button, 0x4c) == 1 && DF_FLAG(&selector, 0x48) == 1);
}
static void fail(void) {
 fresh(); df.reparse_result = 0; option(1);
 dark_tick(); dark_tick();
 CHECK(df.reparses == 1 && !df.flushed && dk.sheet.dark == 0 && dark_state() == DARK_FAILED);   /* tried once */
 df.reparse_result = 1; option(0); dark_tick(); option(1); dark_tick();
 CHECK(df.reparses == 2 && dk.sheet.dark == 1 && dark_state() == DARK_IN_PLACE);                /* the next change tries again */
}
static void unavailable(void) {
 fresh(); option(1); sys_feed_opt(UB_SYS_O_DARK_MENUS)->avail = 0; sys_feed_send(); dark_tick();
 CHECK(!df.parses && !df.flushed);
 fresh(); option(1); helper_model_link(&hl.model, 0); dark_tick();
 CHECK(!df.parses && !df.flushed);
}
/* Minimal indexed stock-shaped chunks. Pixel decoding is exercised with real files under qemu. */
static void be(unsigned char *p, unsigned v) { for (unsigned i=0;i<4;i++) p[i]=v>>(24-8*i); }
static void chunk(unsigned char *p, const char *name, unsigned n) {
 be(p,n); memcpy(p+4,name,4); be(p+8+n,png_crc(p+4,4+n));
}
static void sample(unsigned char *p, unsigned kind) {
 static const unsigned wh[][2]={{60,60},{162,120},{152,90}};
 memset(p,0,76); memcpy(p,"\211PNG\r\n\032\n",8); be(p+16,wh[kind][0]); be(p+20,wh[kind][1]);
 p[24]=kind?8:1; p[25]=3; chunk(p+8,"IHDR",13);
 memcpy(p+41,"\226\226\226\144\062\031",6); chunk(p+33,"PLTE",6);
 chunk(p+51,"IDAT",1); chunk(p+64,"IEND",0);
}
static void fixtures(void) {
 char path[128]; unsigned char p[76];
 mkdir(UB_PIXMAPS "/ctk",0700); mkdir(FLAT_DIR,0700); mkdir(UB_PIXMAPS "/apl_dispsrv",0700); mkdir(BAR_DIR,0700);
 for(unsigned i=0;i<10;i++){
  sample(p,i<2?SURFACE:i<6?TILE:TAB);
  snprintf(path,sizeof path,"%s%s%s.png",i<2?FLAT_DIR:BAR_DIR,plates[i],i<2?"":"_HD");
  FILE *fp=fopen(path,"wb"); if(!fp || fwrite(p,1,sizeof p,fp)!=sizeof p || fclose(fp)) exit(2);
 }
}
static void palette(void) {
 static const unsigned char expected[][6]={{67,67,67,100,50,25},{112,112,112,100,50,25},{126,126,126,84,42,21}};
 unsigned char buf[77], *p=buf+1, want[76];
 CHECK(png_crc((const unsigned char *)"123456789",9)==0xcbf43926);
 for(unsigned k=0;k<3;k++){
  sample(p,k); memcpy(want,p,76); memcpy(want+41,expected[k],6); chunk(want+33,"PLTE",6);
  CHECK(!remap_png(p,76,k) && !memcmp(p,want,76));
  for(unsigned n=0;n<76;n++) CHECK(remap_png(p,n,k));
  p[46]^=1; CHECK(remap_png(p,76,k)); be(p+33,~0u); CHECK(remap_png(p,76,k));
  CHECK(remap_png(p,PLATE_MAX+1,k));
 }
}
static void slots(void) {
 static int n,f,b;
 for(int existing=0;existing<=1;existing++){
  fresh(); option(1);
  if(existing){ sf.slot[2]=sf.slot[9]=&n; sf.slot[4]=&f; sf.slot[6]=sf.slot[7]=sf.slot[11]=&b; }
  for(unsigned i=0;i<3;i++){
   int on=i!=1; option(on); dark_tick();
   CHECK(dk.sheet.dark==on && sf.live==(existing?2u:5u) && !sf.images && sf.calls==sf.live);
   CHECK(sf.slot[2] && sf.slot[2]==sf.slot[9] && sf.slot[2]==(on?dk.skins.dark[0]:dk.skins.stock[0]));
   CHECK(sf.slot[4] && sf.slot[4]==dk.skins.stock[1]);
   CHECK(sf.slot[6] && sf.slot[6]==sf.slot[7] && sf.slot[6]==sf.slot[11] && sf.slot[6]==(on?dk.skins.dark[1]:dk.skins.stock[2]));
   CHECK(!sf.slot[3] && !sf.slot[5] && !sf.slot[8] && !sf.slot[10]);
   if(existing) CHECK(dk.skins.stock[0]==&n && dk.skins.stock[1]==&f && dk.skins.stock[2]==&b);
  }
 }
}
static void refused(void) {
 void *zero[12]={0};
 for(unsigned i=1;i<=5;i++) for(unsigned stage=0;stage<5;stage++){
  fresh(); option(1); sf.fail_at=i; sf.stage=stage; dark_tick();
  CHECK(!df.parses && !sf.live && !sf.images && !memcmp(zero,sf.slot,sizeof zero) && dark_state()==DARK_FAILED);
 }
 fresh(); option(1); sf.slot[9]=&sf; dark_tick(); CHECK(!df.parses && !sf.calls);
 fresh(); option(1); sf.bad_pin=1; dark_tick(); CHECK(!df.parses && !sf.calls && dark_state()==DARK_FAILED);
 fresh(); option(1); df.reparse_result=0; dark_tick(); CHECK(!sf.live && !sf.images && !memcmp(zero,sf.slot,sizeof zero));
}
static Widget tile_lookup(Widget owner,const char *name) {
 (void)owner; for(unsigned i=0;i<4;i++) if(!strcmp(root_names[i],name))return (Widget)(uintptr_t)(i+1);
 return 0;
}
static char *lookup_dir(const char *dir,const char *name) { (void)name;return (char *)dir; }
static void tiles(void) {
 fresh(); ub_lookup=tile_lookup; ub_original_picture=lookup_dir;
 struct descriptor *r=(void *)((char *)context+ROW_OFF);
 for(unsigned i=0;i<4;i++) r[i].id=3-i;
 for(int on=0;on<=1;on++){
  option(on); dark_tick(); context[ROOT_WINDOW_OFF/4]=1; ovm.phase=UB_OV_P_HOST;
  memset(df_tile,0,sizeof df_tile); root_build(0); CHECK(!df_tile[0][0]); root_build(1);
  for(unsigned i=0;i<4;i++){
   char path[96]; snprintf(path,sizeof path,DARK_DIR "/smngbr_0%u_G.png",4-i);
   CHECK(!strcmp(df_tile[i],on?path:""));
  }
  CHECK(!strcmp(ub_hook_picture("stock","smngbr_tab_uhd_fcs.png"),on?DARK_DIR:"stock"));
  CHECK(!strcmp(ub_hook_picture("stock","smngbr_02_G.png"),on?DARK_DIR:"stock"));
  CHECK(!strcmp(ub_hook_picture("stock","smngbr_02_N.png"),"stock"));
  ovm.phase=UB_OV_P_IDLE; context[ROOT_WINDOW_OFF/4]=0;
 }
 CHECK(!dark_tile(4)); ub_lookup=0;
}
int main(void) {
 mkdir(DARK_DIR, 0700); fixtures();
 UB_CASE(0, palette); UB_CASE(0, slots); UB_CASE(0, refused); UB_CASE(0, tiles);
 UB_CASE(0, gate); UB_CASE(0, restyle); UB_CASE(0, fail); UB_CASE(0, unavailable);
 if (ub_case_finish() || failures) return 1;
 printf("dark_test passed (%u cases)\n", ub_case_count);
 return 0;
}
