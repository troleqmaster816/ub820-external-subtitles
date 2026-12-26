/* Remote: the Netflix and INTERNET buttons and optional digit shortcuts.
 *
 * apl_mgr hands every remote key to the running application after asking its
 * key filter (1.82 0x2e4f0, 1.85 0x2e568) whether to drop it. keys.c, a payload in
 * apl_mgr, routes the Netflix key (0x168) by the button policy apl_dispsrv's
 * overlay manager publishes in the key lease (platform/bus/keys.h). The overlay
 * manager takes that policy from engage's SYSTEM topic:
 * the named button choices and the REMOTE_KEYS, ALT_DIGITS and EXTSUB flags.
 *   netflix_key (SYSTEM option NETFLIX_KEY, set from Helper's menus):
 *     netflix  the button opens Netflix, as without the helper
 *     nothing  the button does nothing
 *     helper   the button opens and closes the UB820 Helper overlay, on the
 *              home screen, in menus and during playback
 *   internet_key (modules.cfg only; read-only on the bus): subtitles (default)
 *     makes the INTERNET button open and close the External Subtitles overlay
 *     while the external subtitles module is enabled; internet keeps the
 *     player's own internet portal.
 *   alternative_key_mapping (default off) adds 9 for Helper and 0 for
 *     External Subtitles independently of both button preferences.
 * A menu choice applies at once (the next snapshot carries it) and is saved with the
 * other menu choices (the CONFIG domain). */
#include "platform/supervisor/ub.h"
#include "platform/supervisor/system.h"
#include "generated/payloads.h"
#include <stdio.h>
#include <string.h>

#define ID "remote"
#define APL_MGR_PATH "/usr/dtvrec/bin/apl_mgr"
static struct {
 int keys_ok;  /* keys.c has a variant for this apl_mgr */
 int netflix, internet, alt_digits;
} remote = {0, UB_SYS_NETFLIX_HELPER, UB_SYS_INTERNET_SUBTITLES, 0};

static const char *const netflix_names[]={UB_SYS_VALUES_NETFLIX_KEY(UB_SYS_VALUE_NAME) 0};
static const char *const internet_names[]={UB_SYS_VALUES_INTERNET_KEY(UB_SYS_VALUE_NAME) 0};

static const struct ub_option options[]={
 {"netflix_key",UB_SYS_NETFLIX_STOCK,UB_SYS_NETFLIX_HELPER,&remote.netflix,netflix_names,UB_SYS_O_NETFLIX_KEY},
 {"internet_key",UB_SYS_INTERNET_STOCK,UB_SYS_INTERNET_SUBTITLES,&remote.internet,internet_names,UB_SYS_O_INTERNET_KEY},
 {"alternative_key_mapping",0,1,&remote.alt_digits,0,0},
 {0,0,0,0,0,0}
};
/* SYS_SET_OPTION(NETFLIX_KEY): applied and staged by the SYSTEM owner; the snapshot is the policy. */
static void set(const struct ub_option *o,int value,uint32_t chg){
 static const char *const said[]={"opens Netflix","does nothing","opens the UB820 Helper overlay"};
 (void)chg;
 if(o==&options[0])ub_log(ID,UB_ALWAYS,"Netflix button chosen in the menu: %s",said[value]);
}
static struct ub_part parts[]={
 {"keys","apl_mgr",UB_SHA256_APL_MGR,&ub_payload_remote_keys,1,0,0,{0},0,0,0},
};
static void start(struct ub_module *m){
 (void)m;
 {struct ub_file_sha f;int readable=!ub_file_identity(APL_MGR_PATH,&f);
  remote.keys_ok=readable&&ub_payload_variant(&ub_payload_remote_keys,f.sha);
  if(!remote.keys_ok){
   char seen[256];const char *a,*b;
   ub_firmware_pins(&ub_payload_remote_keys,0,&a,&b);ub_firmware_describe(seen,sizeof seen,APL_MGR_PATH,readable?f.sha:0,a,b);
   ub_log(ID,UB_ALWAYS,"apl_mgr is not a supported 1.82 or 1.85 build, or is missing (%s); the Netflix and INTERNET button options are off",seen);
   remote.netflix=UB_SYS_NETFLIX_STOCK;remote.internet=UB_SYS_INTERNET_STOCK;remote.alt_digits=0;
  }}
 ub_sys_avail(UB_SYS_O_NETFLIX_KEY,remote.keys_ok);ub_sys_avail(UB_SYS_O_INTERNET_KEY,remote.keys_ok);
 ub_sys_flag(UB_SYS_F_REMOTE_KEYS,remote.keys_ok);
 ub_sys_flag(UB_SYS_F_ALT_DIGITS,remote.alt_digits);
 ub_log(ID,UB_INFO,"Netflix button: %s; INTERNET button: %s; alternative_key_mapping=%d",
        netflix_names[remote.netflix],internet_names[remote.internet],remote.alt_digits);
}
struct ub_module ub_module_remote={
 ID,"Remote: what the Netflix button does (netflix_key: Netflix, nothing, or the UB820 Helper overlay) and the INTERNET button (internet_key: subtitles or internet), optional 9/0 shortcuts (alternative_key_mapping)",
 1,options,start,parts,sizeof parts/sizeof *parts,0,0,0,0,set
};
