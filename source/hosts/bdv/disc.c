/* Native disc subtitles, stock apl_bdv 1.82 and 1.85. Only the command
 * thread (506f8) learns. The insert and cached-return threads read one
 * complete projection per setter. No locks across MM, MOC or the bus. */
#include "features/subtitles/model/sub_pref.h"
#include <errno.h>

typedef int32_t (*disc_fn)(int32_t);
disc_fn ub_disc_pos_orig, ub_disc_d3_orig, ub_disc_ea_orig;
const volatile uint32_t *ub_disc_medium, *ub_disc_message;
const volatile uint8_t *ub_disc_medm;
/* The plan binds only the first word before main. Revisions and failed
 * sends belong to this process and are never seeded from another one. */
struct disc_state { uint32_t seed; struct ub_sub_pref pending; uint32_t revision[2]; } ub_disc;

static void accepted(unsigned i,int value){
 struct ub_sub_pref *p=&ub_disc.pending;
 uint32_t old=ub_pref_checked(__atomic_load_n(&ub_disc.seed,__ATOMIC_RELAXED));
 unsigned shift=8+8*i;
 uint32_t next=(old&~(255u<<shift))|(1u<<i)|((uint32_t)(uint8_t)value<<shift);
 __atomic_store_n(&ub_disc.seed,next,__ATOMIC_RELEASE);
 if(ub_disc.revision[i]==UINT32_MAX){
  /* Never send a superseded value or reuse a revision. */
  p->mask&=~(1u<<i);p->value[i]=0;p->rev[i]=0;return;
 }
 p->mask|=1u<<i;p->value[i]=value;p->rev[i]=++ub_disc.revision[i];
 if(!ub_pref_send(UB_BUS_ROLE_BDV,p))*p=(struct ub_sub_pref){0};
}
static int eligible(uint32_t m){return m==0x20||m==0x21||m==0x22||m==0x40;}
static uint64_t tail(disc_fn fn,int32_t v){return ((uint64_t)(uintptr_t)fn<<32)|(uint32_t)v;}
enum entry { POSITION, D3, EA };
static uint64_t route(enum entry e,disc_fn orig,int32_t v,uint32_t lr,const uint32_t *sp,uintptr_t r4){
 unsigned l=e==EA;
 /* The Thumb return PC identifies the call. 42e18 consumes the incoming
  * medium after the cached pair, so the current word can still be stale. */
 if(e!=D3){
  int insert=lr==(l?0x5e5dbu:0x5e5d3u);
  int cached=lr==(l?0x43f2fu:0x43f27u)||lr==(l?0x440ffu:0x440f7u);
  if(insert||cached){
   if(cached&&r4!=(uintptr_t)ub_disc_medm)return tail(orig,v);
   if(!eligible(cached?ub_disc_medm[0x78d]:*ub_disc_medium))return tail(orig,v);
   uint32_t seed=ub_pref_checked(__atomic_load_n(&ub_disc.seed,__ATOMIC_ACQUIRE));
   if(!(seed&(1u<<l)))return tail(orig,v);
   /* 5c4fc keeps stock b1 in step with MOC. Its nested ea has a
    * restore parent and passes straight through below. */
   return tail(l?(disc_fn)(uintptr_t)0x5c4fd:orig,ub_pref_value(seed,l));
  }
  if(!l)return tail(orig,v);   /* 5c3e4 must save its real caller */
 }
 /* 5c3e4/5c4fc save r4-r6,lr then reserve 24/16 bytes. Only those
  * return PCs allow a frame read. Compare saved r5 to the bound singleton
  * from 54ede before reading kind, command and the full signed argument. */
 if(lr!=(l?0x5c507u:0x5c417u)||!sp||((uintptr_t)sp&7u)||
    sp[l?7:9]!=(l?0x50a59u:0x5161fu)||sp[l?5:7]!=(uint32_t)(uintptr_t)ub_disc_message)
  return tail(orig,v);
 const volatile uint32_t *m=ub_disc_message;
 if(m[2]!=3||m[3]!=(l?102u:100u)||m[5]!=(uint32_t)v||!ub_pref_valid(1u<<l,v)||!eligible(*ub_disc_medium))
  return tail(orig,v);
 /* 5c3e4 can succeed despite a failed d3. Only inner success counts. */
 int32_t rc=orig(v);
 if(!rc){int saved=errno;accepted(l,v);errno=saved;}
 return (uint32_t)rc;
}

#ifndef UB_HOST_TEST
/* AAPCS32 u64: low r0 argument/result, high r1 Thumb tail target or
 * zero. Preserve entry LR and SP across the aligned C decision. */
#define DISC_ENTRY(name,kind) \
 __attribute__((used,visibility("hidden"))) uint64_t name##_call(int32_t v,uint32_t lr,const uint32_t *sp,uintptr_t r4){ \
  return route(kind,name##_orig,v,lr,sp,r4); \
 } \
 __asm__(".syntax unified\n.text\n.thumb\n.align 1\n.global " #name "\n.type " #name ",%function\n.thumb_func\n" \
         #name ":\n push {r0-r4,lr}\n mov r1,lr\n add r2,sp,#24\n mov r3,r4\n bl " #name "_call\n" \
         "mov ip,r1\n add sp,#4\n pop {r1-r4,lr}\n cmp ip,#0\n beq 1f\n bx ip\n1: bx lr\n" \
         ".size " #name ",.-" #name "\n")
DISC_ENTRY(ub_disc_pos,POSITION);
DISC_ENTRY(ub_disc_d3,D3);
DISC_ENTRY(ub_disc_ea,EA);
#endif
