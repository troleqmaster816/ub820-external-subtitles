/* OPTIONS menus inside apl_dispsrv (hosts/dispsrv/options_page.c): the "External
 * Subtitles" file browser, shown while that module is enabled, and the
 * "UB820 Helper" menu. External Audio can also add a tile. UB820
 * Helper is a tile in Player Settings > System (settings.c, a payload in
 * apl_setting, which runs only while Player Settings is open and gets it
 * before main from its launch plan, never by ptrace; that part is not
 * guarded, since apl_setting ends normally every time). Both talk to engage on
 * engage.sock (platform/ui/helper_link.h). The Configurator in apl_dispsrv
 * uses STYLE and STYLE_SAVE. The same process also talks to the
 * subtitle engine on bdplay.sock, so each module keeps working
 * without them and the menus keep working with any module switched off. */
#include "platform/supervisor/ub.h"
#include "platform/supervisor/system.h"
#include "generated/payloads.h"

#include "platform/delivery/native_wait.h"
#include "platform/delivery/premain.h"
#include "platform/delivery/plan_build.h"
#include "platform/supervisor/engage_bus.h"
#include <string.h>
#define ID "ui"

/* Dark menus ([ui] dark_menus=off|on, SYSTEM option DARK_MENUS, class RAM, Off by default): apl_dispsrv's
 * payload reads the value from the SYSTEM topic and changes its menus' look once no OPTIONS window is open
 * (hosts/dispsrv/dark.c). The module's one context (engage's thread only). */
static const char *const dark_words[]={UB_SYS_VALUES_DARK_MENUS(UB_SYS_VALUE_NAME) 0};
static struct { int dark, pinned, checked, refresh; } ui;
static const struct ub_option options[]={
 {"dark_menus",UB_SYS_OFF,UB_SYS_ON,&ui.dark,dark_words,UB_SYS_O_DARK_MENUS},
 {0,0,0,0,0,0}
};
/* The launch owner can build the initial plan before this module starts. */
static void check_ctk(void){
 char hash[65];
 if(ui.checked)return;
 ui.checked=1;
 ui.pinned=!ub_hash_file("/usr/dtvrec/lib/libctk.so",hash)&&
           (!strcmp(hash,UB_CTK_182)||!strcmp(hash,UB_CTK_185));
 if(!ui.pinned)ub_log(ID,UB_ALWAYS,"dark menus: libctk build not known");
}
static int settings_plan(struct ub_part *p,struct ub_plan_builder *b,const char *sha){
 (void)p;(void)sha;check_ctk();
 return !ub_plan_param(b,"ub_dark_menus",ui.pinned&&ui.dark==UB_SYS_ON);
}
static void ui_start(struct ub_module *m){
 (void)m;check_ctk();ub_sys_avail(UB_SYS_O_DARK_MENUS,ui.pinned);
}
extern struct ub_module ub_module_ui;
static void dark_set(const struct ub_option *o,int value,uint32_t chg){
 (void)o;(void)value;(void)chg;
 ui.refresh=1;ub_engage_kick(&ub_module_ui);
}
static void refresh_settings(struct ub_module *m){
 (void)m;
 if(!ui.refresh)return;
 int programs=ub_native_plans_refresh();
 if(programs<0||!(programs&UB_PREMAIN_SETTING)){
  ub_sys_option_note(UB_SYS_O_DARK_MENUS,"Retrying the Player Settings update");return;
 }
 ui.refresh=0;
 ub_sys_option_note(UB_SYS_O_DARK_MENUS,"%s","");
}
static void row_step(struct ub_part *p,struct ub_target *t){(void)p;(void)t;refresh_settings(&ub_module_ui);}
static const struct ub_module_bus bus={.pass=refresh_settings};
static struct ub_part parts[]={
 {"menu","apl_dispsrv",UB_SHA256_APL_DISPSRV,&ub_payload_ui_menu,1,0,0,{0},0,0,0},
 {"settings","apl_setting",UB_SHA256_APL_SETTING,&ub_payload_ui_settings,0,0,0,{0},0,0,settings_plan},
 {"row",0,0,0,0,0,row_step,{0},0,0,0},
};
struct ub_module ub_module_ui={
 ID,"Menus: OPTIONS (External Subtitles, UB820 Helper), Player Settings > System > UB820 Helper, dark menus",
 1,options,ui_start,parts,sizeof parts/sizeof *parts,0,0,&bus,0,dark_set
};
