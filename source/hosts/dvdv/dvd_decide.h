/* What apl_meda_dvdv plays, read through stock's public getters, and what Helper's subtitle session does about it:
 * one observation, its class and the decision, as pure functions (no state, no call). The DVD life adapter
 * (dvd_life.c) acts on them; its log line per observation carries every input, so a replay feeds the same
 * functions with a player's records (tests/hosts/dvdv/dvd_life_test.c).
 *
 * Stock libnavi_api.so (1.82 and 1.85: the same bytes and addresses):
 *  - DVD_Current_State(u32 out[3]) 0x2a370120 answers {state 0x2a3b4808, domain 0x2a3b48ec, 0x2a3b4a70} in one navi-lock
 *    section; it refuses with 0xa0080003 only while state bit 0 is set (navigation not open: dvd_nv_end in
 *    DVD_Player_Close 0x2a374ba8) and 0xa008000e for a null output (never passed here).
 *  - DVD_Current_TT_Info(u32 *domain, u32 *ttn, u32 info[5]) 0x2a3703d8, in a navi-lock section of its own: 0xa0080003
 *    while state & 0x167ffc00 == 0 (Pause pending 0x08000000, a program request 0x20/0x40, a stop pending 0x20000000,
 *    the stop 0x40000000: the domain still 1 in all but the last), 0xa0080002 while the domain is not 1 and the resume
 *    flag is clear; else the domain and tt_num 0x2a3b1320. With the resume flag it answers a domain that moved since
 *    DVD_Current_State (2, say).
 *  - Domain values (writers of 0x2a3b48ec): 0 closed or before the first title (DVD_Disc_Open, DVD_Disc_Close,
 *    DVD_Player_Close, a stop from stopped 0x2a37dbfc), 1 a title, 2/4/8 a menu, 0x10 stopped (dvd_pn_notify_stop
 *    0x2a373234, dvd_nv_playback 0x2a379a18).
 * So the end of a title is known only from a positive fact: navigation not open, domain 0 or 0x10 (NONE), or another
 * confirmed title. A refused or inconsistent title read is UNKNOWN: nothing ends, nothing new is shown. */
#ifndef UB_DVD_DECIDE_H
#define UB_DVD_DECIDE_H
#include <stdint.h>

#define UB_DVD_NAVI_CLOSED 0xa0080003u   /* DVD_Current_State: navigation not open (state bit 0) */
enum dvd_class { DVD_C_NONE, DVD_C_MENU, DVD_C_TITLE, DVD_C_UNKNOWN };
enum dvd_act { DVD_A_NOTHING, DVD_A_END, DVD_A_HIDE, DVD_A_SHOW, DVD_A_OPEN };
/* One observation: DVD_Current_State's rc and outputs, then (tt_read) DVD_Current_TT_Info's, which is called only
 * when the first answered domain 1. */
struct dvd_obs { uint32_t rc_s,state,domain; uint32_t tt_read,rc_t,tt_domain,ttn; };
/* What the adapter holds: its playback generation (0: none), that playback's title, whether the firmware switch
 * it posted is On. */
struct dvd_view { uint32_t lgen,lttn,shown; };

__attribute__((unused)) static const char *const dvd_class_name[]={"NONE","MENU","TITLE","UNKNOWN"};
__attribute__((unused)) static const char *const dvd_act_name[]={"NOTHING","END","HIDE","SHOW","OPEN"};

static inline enum dvd_class dvd_classify(const struct dvd_obs *o){
 if(o->rc_s)return o->rc_s==UB_DVD_NAVI_CLOSED?DVD_C_NONE:DVD_C_UNKNOWN;   /* any other refusal: no fact */
 if(o->domain==0||o->domain==0x10)return DVD_C_NONE;
 if(o->domain==2||o->domain==4||o->domain==8)return DVD_C_MENU;
 if(o->domain==1&&o->tt_read&&o->rc_t==0&&o->tt_domain==1)return DVD_C_TITLE;
 return DVD_C_UNKNOWN;   /* domain 1 with the title refused or moved between the reads, or a value never written */
}
/* The decision for class c (ttn: the title of a TITLE observation) against view v. No time, no inference: UNKNOWN
 * keeps the generation, its file, D, edits, pending work and the firmware switch as they are. */
static inline enum dvd_act dvd_decide(enum dvd_class c,uint32_t ttn,const struct dvd_view *v){
 if(!v->lgen)return c==DVD_C_TITLE?DVD_A_OPEN:DVD_A_NOTHING;
 switch(c){
  case DVD_C_NONE:return DVD_A_END;
  case DVD_C_TITLE:return ttn!=v->lttn?DVD_A_END:v->shown?DVD_A_NOTHING:DVD_A_SHOW;
  case DVD_C_MENU:return v->shown?DVD_A_HIDE:DVD_A_NOTHING;
  default:return DVD_A_NOTHING;
 }
}
#endif
