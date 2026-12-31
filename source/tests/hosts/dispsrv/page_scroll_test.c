/* The OPTIONS pages window's scroll indicator (hosts/dispsrv/options_page.c, platform/ui/vscroll.c) through
 * the menu payload's real code, on the brightness fixture's widgets and the libgtk/libctk model of
 * tests/platform/ui/vscroll_fake.h (arrows as libctk draws them from the bar's creation adjustment):
 *   helper_rows   the UB820 Helper page with 11 rows: one bar right of the rows (x 624, the rows' height),
 *                 the down arrow lit at the top, the up arrow at the end; 10 rows fit: no bar; a row
 *                 that goes while the page is open hides it; the SFTP view (it does not scroll) hides it
 *   helper_log    the Helper log view: the bar follows the shown lines (log_first of log_count), hidden
 *                 for a short log; back on the rows, the rows' own state
 *   picker_rows   the External Subtitles picker with more files than rows: the same window's bar, at
 *                 the picker's first shown row
 *   layout_case   one table: each page kind's bar where its list is (x 624 right of the rows, the list's
 *                 first row: the Helper rows' y 66, the picker's and the External Audio files' y 44) */
#include <locale.h>
#define main brightness_ui_fixture_main
#include "subtitle_brightness_ui_test.c"
#undef main
#define UB_CASE_TEST "page_scroll_test"
#include "tests/ub_test_case.h"
static int failures;
#define CHECK(x) do { if (!(x)) { failures++; printf("FAIL page_scroll_test: case %s: %d %s\n", ub_case_now, __LINE__, #x); if (getenv("UB820_TEST_FAILFAST")) exit(1); } } while (0)

/* the bar as the viewer sees it: shown, the up and down arrows lit, the first shown row of total */
static int bar_is(int shown, int up, int down, unsigned first, unsigned total) {
 struct vs_bar *b;
 if (!m.scroll) return 0;
 b = vs_bar(m.scroll);
 if (!shown) return !b->shown;
 return b->shown && b->up == up && b->down == down && b->range == b->watched && vs_field(m.scroll, 6) == (float)first &&
        vs_field(m.scroll, 5) == (float)total && vs_field(m.scroll, 9) == (float)VIEW_ROWS && vs_field(m.scroll, 4) == 0.0f;
}
/* the Helper page: the ten rows offered without SFTP, plus Save log to USB while the log mode is not Off and
 * the SFTP row while SFTP is offered */
static void helper_feed(int save_row, int sftp) {
 int32_t v[UB_SYS_O_LAST + 1];
 for (unsigned i = 0; i <= UB_SYS_O_LAST; i++) v[i] = 0;
 v[UB_SYS_O_SFTP] = sftp ? 0 : -1;
 v[UB_SYS_O_DARK_MENUS] = -1;   /* not one of these tables' rows */
 sys_feed_init(UB_SYS_F_REMOTE_KEYS | UB_SYS_F_POWER_READY | UB_SYS_F_CPU_ENABLED | UB_SYS_F_SSH_ENABLED,
               save_row ? UB_SYS_LOG_MENU : UB_SYS_LOG_OFF, v);
 sys_feed_send();
}
static void helper_page(int save_row, int sftp) {
 unsigned ids[HELPER_ROWS];
 memset(&m, 0, sizeof m); memset(widgets, 0, sizeof widgets); used = 0;
 helper_feed(save_row, sftp);
 m.kind = PAGE_HELPER; m.extsub = 1;
 CHECK(helper_rows(ids) == 10u + (unsigned)!!save_row + (unsigned)!!sftp);
 CHECK(!create_child() && m.active && m.scroll);
}
static void helper_rows_case(void) {
 helper_page(1, 0);
 CHECK(bar_is(1, 0, 1, 0, 11));               /* top: more below */
 m.selected = 10; render(); CHECK(m.first == 1 && bar_is(1, 1, 0, 1, 11));   /* the last row: more above */
 m.selected = 0; render(); CHECK(bar_is(1, 0, 1, 0, 11));
 /* the log mode goes Off while the page is open: Save log leaves, the ten rows fit */
 helper_feed(0, 0); render(); CHECK(total_rows() == 10 && bar_is(0, 0, 0, 0, 0));
 helper_page(0, 0); CHECK(bar_is(0, 0, 0, 0, 0));   /* ten rows from the start: no bar */
 helper_page(1, 1); CHECK(bar_is(1, 0, 1, 0, 12));
 m.sftp_view = 1; render(); CHECK(bar_is(0, 0, 0, 0, 0));   /* the SFTP view: nothing scrolls */
 m.sftp_view = 0; render(); CHECK(bar_is(1, 0, 1, 0, 12));
}
/* Every optional row offered at once, including a code-page subtitle on DVD. */
static void dvd_rows(void) {
 static const unsigned expected[] = { H_ROOM,H_SYNC,H_CODE,H_REGION,H_DVD,H_PAL,H_UOP,H_NETFLIX,
                                      H_POWER,H_CPU,H_SSH,H_SFTP,H_DARK,H_LOG,H_SAVE };
 unsigned ids[HELPER_ROWS];
 _Static_assert(sizeof expected == sizeof ids, "all Helper rows");
 fl_reset(); helper_page(1,1);
 sys_feed_opt(UB_SYS_O_DARK_MENUS)->avail=1; sys_feed_opt(UB_SYS_O_DARK_MENUS)->value=0; sys_feed_send();
 fl_role=UB_BUS_ROLE_DVDV; fl_up(1);
 sl.st.flags=UB_SUB_F_ACTIVE; sl.st.text_session=sl.offer.session=5;
 strcpy(sl.st.current,"/mnt/usb/sub/a.srt"); strcpy(sl.offer.path,sl.st.current);
 sl.offer.seq=9; sl.offer.count=2; sl.offer_gen=1; sl.have_offer=1;
 render();
 CHECK(helper_rows(ids)==HELPER_ROWS && !memcmp(ids,expected,sizeof ids));
 CHECK(bar_is(1,0,1,0,HELPER_ROWS));
 CHECK(page_key(KEY_UP)==PK_DONE && helper_selected_id()==H_SAVE);
 CHECK(bar_is(1,1,0,HELPER_ROWS-VIEW_ROWS,HELPER_ROWS));
 fl_down(); render();
 CHECK(total_rows()==HELPER_ROWS-2 && helper_selected_id()==H_SAVE);
 CHECK(bar_is(1,1,0,HELPER_ROWS-2-VIEW_ROWS,HELPER_ROWS-2));
 fl_role=UB_BUS_ROLE_BDPLAY; fl_reset(); drop_page_widgets();
}
static char log_text_lines[25][16];
static void helper_log_case(void) {
 helper_page(0, 0);
 for (unsigned i = 0; i < 25; i++) { snprintf(log_text_lines[i], sizeof log_text_lines[i], "line %u", i); m.log_lines[i] = log_text_lines[i]; }
 m.log_count = 25; m.log_first = 15; m.log_view = 1; render();   /* opened at its end, as load_log does */
 CHECK(bar_is(1, 1, 0, 15, 25));
 m.log_first = 7; render(); CHECK(bar_is(1, 1, 1, 7, 25));
 m.log_first = 0; render(); CHECK(bar_is(1, 0, 1, 0, 25));
 m.log_count = 4; m.log_first = 0; render(); CHECK(bar_is(0, 0, 0, 0, 0));   /* a short log fits */
 m.log_count = 25; m.log_first = 15; render(); CHECK(bar_is(1, 1, 0, 15, 25));
 m.log_view = 0; render(); CHECK(bar_is(0, 0, 0, 0, 0));                     /* back on the ten rows */
}
static void picker_rows_case(void) {
 static struct ub_item items[14];unsigned total;
 reset(100, 255);
 for (unsigned i = 0; i < 14; i++) {
  items[i].kind = UB_KIND_FILE;
  snprintf(items[i].name, sizeof items[i].name, "film%02u.srt", i);
  snprintf(items[i].path, sizeof items[i].path, "/mnt/usb/film%02u.srt", i);
 }
 sl.list_state = 1; fl_catalogue(UB_OK, 14, items, "/mnt/usb", 0); read_status(); m.needs_list = 0;
 m.preview = 0; m.header = 0; m.selected = 0; render();
 total = total_rows();
 CHECK(total > VIEW_ROWS && widget(m.scroll)->y == SUBS_ROW_Y && widget(m.scroll)->x == PAGE_SCROLL_X);
 CHECK(bar_is(1, 0, 1, 0, total));
 m.selected = total - 1; render(); CHECK(m.first == total - VIEW_ROWS && bar_is(1, 1, 0, total - VIEW_ROWS, total));
}
static void layout_case(void) {
 static const struct { unsigned kind; int y; } rows[] = { { PAGE_HELPER, HELPER_ROW_Y }, { PAGE_SUBS, SUBS_ROW_Y }, { PAGE_AUDIO, SUBS_ROW_Y } };
 for (unsigned i = 0; i < sizeof rows / sizeof *rows; i++) {
  struct widget *w;
  memset(&m, 0, sizeof m); memset(widgets, 0, sizeof widgets); used = 0; m.kind = rows[i].kind;
  CHECK(!create_child() && m.scroll);
  if (!m.scroll) continue;
  w = widget(m.scroll);
  CHECK(!strcmp(w->name, "ub820_page_scroll_ScrA_18") && w->x == PAGE_SCROLL_X && w->y == rows[i].y && w->w == PAGE_SCROLL_W && w->h == PAGE_SCROLL_H);
  CHECK(w->x >= ROW_X + ROW_W + 4 && w->x + w->w <= PAGE_W);   /* right of the rows, inside the window */
  drop_page_widgets();
 }
}
static void feedback(void) {
 helper_page(1,0); sys_feed_opt(UB_SYS_O_DARK_MENUS)->avail=1; sys_feed_opt(UB_SYS_O_DARK_MENUS)->value=1; sys_feed_send();
 for(int failed=0;failed<=1;failed++){
  dk.failed=failed?1:-1; said_option=UB_SYS_O_BD_REGION; said_action=0;
  helper_model_sent(&hl.model,said_option,0,254); render_helper();
  CHECK(strstr(widget(m.footer)->text,"Blu-ray region:"));
  said_option=0; said_action=UB_SYS_A_LOG_SAVE; helper_model_sent(&hl.model,0,said_action,255); render_helper();
  CHECK(strstr(widget(m.footer)->text,"Save log:"));
  said_option=UB_SYS_O_DARK_MENUS; said_action=0; render_helper();
  CHECK(strstr(widget(m.footer)->text,failed?"could not change":"change when this menu closes"));
  strcpy(m.notice,"Notice"); render_helper(); CHECK(strstr(widget(m.footer)->text,"Notice")); m.notice[0]=0;
 }
 drop_page_widgets();
}
static void dark_save(void) {
 const uint16_t id=UB_SYS_O_DARK_MENUS;
 helper_page(1,0); dk.failed=-1; sys_feed_opt(id)->avail=1; sys_feed_opt(id)->value=0; sys_feed_send();
 m.selected=total_rows()-3; choose_helper(); CHECK(m.drop_kind==DROP_DARK);
 m.drop_sel=hm_choice_index(HM_LIST_ONOFF,UB_SYS_ON); take_drop(); CHECK(hl.model.opt[id].ticket);
 static const struct { uint8_t saved,reason; const char *text; } rows[]={
  {UB_SYS_SAVED_NONE,0,"change when this menu closes"},
  {UB_STORE_NOT_SAVED,UB_STORE_W_NO_MEDIA,"Dark menus: Not saved: no USB stick"},
  {UB_STORE_UNKNOWN,UB_STORE_W_IO,"Dark menus: USB save may not have completed"},
  {UB_STORE_APPLIED_ONLY,UB_STORE_W_GATE,"Dark menus: Applied for now (not saved)"},
  {UB_STORE_SAVED,0,"change when this menu closes"}
 };
 for(unsigned i=0;i<sizeof rows/sizeof *rows;i++){
  sys_feed_settle(id,1,1,rows[i].saved,rows[i].reason); render_helper();
  CHECK(strstr(widget(m.footer)->text,rows[i].text));
 }
 dk.failed=1; render_helper(); CHECK(strstr(widget(m.footer)->text,"could not change"));
 drop_page_widgets();
}
static void unavailable(void) {
 const char *message="External Audio is unavailable right now.";
 uint8_t body[4096];
 struct ub_ai_topic t={.h={.boot=7,.birth=12,.pid=41,.media=3}};
 fl_reset();fl_role=UB_BUS_ROLE_BDPLAY;fl_up(3);
 for(unsigned dark=0;dark<2;dark++) {
  helper_page(1,1);
  dk.sheet.dark=dark;
  hl.model.store=(struct ub_store_state_hdr){.boot_lo=7,.media_gen=3,.media_state=UB_STORE_M_VERIFIED,.write_gate=1};
  hl.model.fresh|=HM_FRESH_STORE;
  m.media_kind=10+dark;
  m.preview=1;
  int n=ub_ai_body(&t,UB_AUD_TOPIC,body,NULL,sizeof body);
  CHECK(n);hl_on_topic(NULL,UB_AUD_TOPIC,body,n);render_helper();
  CHECK(!strcmp(widget(m.info)->text,message) && widget(m.info)->w==618 && widget(m.info)->h==22);
  m.preview=0;render_helper();CHECK(!strcmp(widget(m.info)->text,message));
  m.overlay=1;render_helper();CHECK(strcmp(widget(m.info)->text,message));m.overlay=0;
  hl.model.store.media_gen++;render_helper();CHECK(strcmp(widget(m.info)->text,message));hl.model.store.media_gen--;
  hl.model.store.boot_lo++;render_helper();CHECK(strcmp(widget(m.info)->text,message));hl.model.store.boot_lo--;
  hl.model.store.write_gate=0;render_helper();CHECK(!strcmp(widget(m.info)->text,hm_text(HM_T_BANNER_GATE)));
  hl.model.store.write_gate=1;
  fl_down();render_helper();CHECK(strcmp(widget(m.info)->text,message));fl_up(4);
  m.media_kind=1;render_helper();CHECK(strcmp(widget(m.info)->text,message));m.media_kind=10;
  t.h.load=1;n=ub_ai_body(&t,UB_AUD_TOPIC,body,NULL,sizeof body);CHECK(n);
  hl_on_topic(NULL,UB_AUD_TOPIC,body,n);render_helper();CHECK(strcmp(widget(m.info)->text,message));
  t.h.load=0;t.h.pid=0;t.h.birth=0;
  n=ub_ai_body(&t,UB_AUD_TOPIC,body,NULL,sizeof body);CHECK(n);
  hl_on_topic(NULL,UB_AUD_TOPIC,body,n);render_helper();CHECK(strcmp(widget(m.info)->text,message));
  t.h.pid=41;t.h.birth=12;
  hl_on_link(NULL,0);helper_model_link(&hl.model,0);render_helper();
  CHECK(!strcmp(widget(m.info)->text,hm_text(HM_T_NOT_RESPONDING)));
  drop_page_widgets();
 }
 dk.sheet.dark=0;
}

int main(void) {
 assert(setlocale(LC_CTYPE, "C.UTF-8"));
 UB_CASE(0, dvd_rows); UB_CASE(0, helper_rows_case); UB_CASE(0, helper_log_case); UB_CASE(0, picker_rows_case); UB_CASE(0, layout_case); UB_CASE(0, feedback); UB_CASE(0, dark_save); UB_CASE(0, unavailable);
 if (ub_case_finish() || failures) return 1;
 printf("page_scroll_test passed (%u cases)\n", ub_case_count);
 return 0;
}
