/* The Player Settings submenu's scroll indicator (hosts/setting/settings.c, platform/ui/vscroll.c) on
 * settings_tile_test's fixture with CTK making widgets, and the libgtk/libctk model of
 * tests/platform/ui/vscroll_fake.h (arrows as libctk draws them from the bar's creation adjustment):
 *   sub_rows   ten rows (all but SFTP) with ROWS 9 slots: one *_ScrB_18 bar right of the rows (x 570,
 *              the rows' height), the down arrow lit at the top, the up arrow at the end; nine rows fit:
 *              no bar; rows and values end before the bar; the SFTP view (it does not scroll) hides it
 *   sub_log    the Helper log view: the bar follows the shown lines (log_first of log_count), hidden for a
 *              short log; back on the rows, their state
 *   layout     one table: the bar's place and style, rows, values and 554 px log lines ending 4 px before it */
#define main settings_tile_main
#include "settings_tile_test.c"
#undef main
#define UB_CASE_TEST "settings_scroll_test"
#include "tests/ub_test_case.h"
static int failures;
#define CHECK(x) do { if (!(x)) { failures++; printf("FAIL settings_scroll_test: case %s: %d %s\n", ub_case_now, __LINE__, #x); if (getenv("UB820_TEST_FAILFAST")) exit(1); } } while (0)

/* engage's SYSTEM snapshot: every option offered, every module's row, Save log while the log mode is not Off */
static void feed(int save_row, int sftp) {
 static uint8_t body[UB_SYS_TOPIC_MAX]; struct ub_sys_snapshot snap; uint32_t n;
 memset(&snap, 0, sizeof snap); snap.hdr.epoch = 8; snap.hdr.log_mode = save_row ? UB_SYS_LOG_MENU : UB_SYS_LOG_OFF; snap.facts.cpu_effective = 0xffu;
 snap.hdr.flags = UB_SYS_F_REMOTE_KEYS | UB_SYS_F_POWER_READY | UB_SYS_F_CPU_ENABLED | UB_SYS_F_SSH_ENABLED;
 for (unsigned id = 1; id <= UB_SYS_O_LAST; id++) {
  struct ub_sys_option_rec *o = &snap.opt[id - 1];
  o->id = (uint16_t)id; o->effect = UB_SYS_E_OK; o->requested = -1; o->saved = UB_SYS_SAVED_NONE; o->avail = 1; o->value = 0;
 }
 snap.opt[UB_SYS_O_DARK_MENUS - 1].avail = sftp==2;
 snap.opt[UB_SYS_O_DARK_MENUS - 1].value = sftp==2;
 snap.opt[UB_SYS_O_SFTP - 1].avail = (uint8_t)!!sftp;
 for (unsigned id = 1; id <= UB_SYS_A_LAST; id++) { snap.act[id - 1].id = (uint16_t)id; snap.act[id - 1].saved = UB_SYS_SAVED_NONE; }
 n = ub_sys_topic_put(body, sizeof body, &snap, UB_SYS_O_LAST, UB_SYS_A_LAST); assert(n);
 helper_model_link(&hl.model, 1); assert(!helper_model_system(&hl.model, body, n));
}
/* the submenu opened by OK on the tile, CTK making its widgets */
static void open_sub(int save_row, int sftp) {
 unsigned ids[SUB_ROWS_MAX];
 reset(); vs_reset(); make_widgets = 1; made_n = 0; memset(geo, 0, sizeof geo);
 adapter_start(); feed(save_row, sftp);   /* the link first: starting it begins an empty model */
 CHECK(sub_rows(ids) == SUB_ROWS_MAX - 3 + (unsigned)(sftp==2) + (unsigned)!!save_row + (unsigned)!!sftp);
 CHECK(tile_ok() == 1 && s.open && s.scroll);
}
static int bar_is(int shown, int up, int down, unsigned first, unsigned total) {
 struct vs_bar *b;
 if (!s.scroll) return 0;
 b = vs_bar(s.scroll);
 if (!shown) return !b->shown;
 return b->shown && b->up == up && b->down == down && b->range == b->watched && vs_field(s.scroll, 6) == (float)first &&
        vs_field(s.scroll, 5) == (float)total && vs_field(s.scroll, 9) == (float)ROWS && vs_field(s.scroll, 4) == 0.0f;
}
static void sub_rows_case(void) {
 open_sub(1, 0);
 CHECK(bar_is(1, 0, 1, 0, 10));                                             /* top: more below */
 CHECK(sub_up() == 1 && s.selected == 9 && bar_is(1, 1, 0, 1, 10));          /* wrapped to the last row */
 CHECK(sub_down() == 1 && s.selected == 0 && bar_is(1, 0, 1, 0, 10));
 feed(0, 0); render_sub(); CHECK(bar_is(0, 0, 0, 0, 0));                    /* Save log leaves: nine rows fit */
 close_sub(); CHECK(!s.scroll && !s.open);
 open_sub(0, 0); CHECK(bar_is(0, 0, 0, 0, 0));
 close_sub();
 open_sub(1, 1); CHECK(bar_is(1, 0, 1, 0, 11));
 s.sftp_view = 1; render_sub(); CHECK(bar_is(0, 0, 0, 0, 0));               /* the SFTP view: nothing scrolls */
 s.sftp_view = 0; render_sub(); CHECK(bar_is(1, 0, 1, 0, 11));
 close_sub();
}
static char lines[25][16];
static void sub_log_case(void) {
 open_sub(0, 0);
 for (unsigned i = 0; i < 25; i++) { snprintf(lines[i], sizeof lines[i], "line %u", i); s.log_lines[i] = lines[i]; }
 s.log_count = 25; s.log_first = 25 - ROWS; s.log_view = 1; render_sub();   /* opened at its end, as load_log does */
 CHECK(bar_is(1, 1, 0, 25 - ROWS, 25));
 CHECK(sub_up() == 1 && bar_is(1, 1, 1, 25 - ROWS - 1, 25));
 s.log_first = 0; render_sub(); CHECK(bar_is(1, 0, 1, 0, 25));
 s.log_count = 5; render_sub(); CHECK(bar_is(0, 0, 0, 0, 0));               /* a short log fits */
 s.log_count = 25; render_sub(); CHECK(bar_is(1, 0, 1, 0, 25));
 CHECK(sub_back() == 1 && !s.log_view && bar_is(0, 0, 0, 0, 0));           /* back on the nine rows */
 close_sub();
}
/* one table: the bar (scroll_B, right of everything, inside the window) and what must end 4 px before it */
static void layout_case(void) {
 open_sub(0, 0);
 for (unsigned i = 0; i < 25; i++) { snprintf(lines[i], sizeof lines[i], "line %u", i); s.log_lines[i] = lines[i]; }
 CHECK(!strcmp(GEO(s.scroll).name, "UB820_Helper_scroll_ScrB_18") && GEO(s.scroll).x == 570 && GEO(s.scroll).y == 46 &&
       GEO(s.scroll).w == 10 && GEO(s.scroll).h == (int)ROWS * 34 - 4 && GEO(s.scroll).x + GEO(s.scroll).w <= SUB_W);
 for (int log = 0; log < 2; log++) {
  s.log_view = log; s.log_count = 25; render_sub();
  for (unsigned i = 0; i < ROWS; i++)   /* rows (300 px, or 554 px log lines) and values */
   CHECK(GEO(s.rows[i]).w == (log ? 554 : 300) && GEO(s.rows[i]).x + GEO(s.rows[i]).w + 4 <= GEO(s.scroll).x &&
         GEO(s.values[i]).x + GEO(s.values[i]).w + 4 <= GEO(s.scroll).x);
 }
 close_sub();
}
static int original_calls;
static void original_start(void){original_calls++;}
static void dark_row(void){
 ub_original_settings_start=original_start;ub_dark_menus=0;ub_hook_settings_start();
 open_sub(1,2);
 CHECK(original_calls==1 && !s.theme.dark && !sf.checks && bar_is(1,0,1,0,12));
 sub_up();sub_up();sub_up();
 CHECK(s.selected==9 && !strcmp(GEO(s.values[s.selected-s.row_first]).text,"On"));
 CHECK(strstr(GEO(s.footer).text,"next time Player Settings opens"));
 sub_ok();CHECK(s.listing==LIST_DARK && option_of(s.listing)==UB_SYS_O_DARK_MENUS && list_of(s.listing)==HM_LIST_ONOFF);
 sub_down();sub_ok();CHECK(hl.model.opt[UB_SYS_O_DARK_MENUS].ticket && !s.theme.dark && !sf.checks);
 close_sub();
}
static void dark_save(void){
 static const struct { uint8_t saved,reason; const char *text; } rows[]={
  {UB_SYS_SAVED_NONE,0,"Applies the next time Player Settings opens"},
  {UB_STORE_NOT_SAVED,UB_STORE_W_NO_MEDIA,"Dark menus: Not saved: no USB stick"},
  {UB_STORE_UNKNOWN,UB_STORE_W_IO,"Dark menus: USB save may not have completed"},
  {UB_STORE_APPLIED_ONLY,UB_STORE_W_GATE,"Dark menus: Applied for now (not saved)"},
  {UB_STORE_SAVED,0,"Applies the next time Player Settings opens"}
 };
 const uint16_t id=UB_SYS_O_DARK_MENUS;
 open_sub(1,2); s.theme.dark=1; sub_up(); sub_up(); sub_up(); sub_ok(); sub_down(); sub_ok();
 CHECK(hl.model.opt[id].ticket);
 helper_model_answer(&hl.model,hl.model.opt[id].ticket,HM_A_DONE,2);
 struct ub_sys_snapshot snap=hl.model.sys; struct ub_sys_option_rec *r=&snap.opt[id-1];
 r->value=r->requested=0; r->chg=r->effect_chg=2;
 for(unsigned i=0;i<sizeof rows/sizeof *rows;i++){
  uint8_t body[UB_SYS_TOPIC_MAX];
  r->saved=rows[i].saved; r->reason=rows[i].reason; r->saved_chg=i?2:0; r->media_gen=r->saved==UB_STORE_SAVED;
  unsigned n=ub_sys_topic_put(body,sizeof body,&snap,UB_SYS_O_LAST,UB_SYS_A_LAST);
  CHECK(n && !helper_model_system(&hl.model,body,n)); render_sub();
  CHECK(!strcmp(GEO(s.footer).text,rows[i].text));
 }
 close_sub();
}
int main(void) {
 UB_CASE(0, sub_rows_case); UB_CASE(0, sub_log_case); UB_CASE(0, layout_case); UB_CASE(0, dark_row); UB_CASE(0, dark_save);
 if (ub_case_finish() || failures) return 1;
 printf("settings_scroll_test passed (%u cases)\n", ub_case_count);
 return 0;
}
