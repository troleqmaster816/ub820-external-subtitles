/* Absolute preferences on engage.sock. The authenticated role defines the
 * fields. A zero value is a real choice, a zero revision means absent. */
#ifndef UB_SUB_PREF_H
#define UB_SUB_PREF_H
#include "platform/bus/ops.h"
enum { UB_PREF_P=1, UB_PREF_L=2, UB_PREF_SIZE=4, UB_PREF_BYTES=12 };
struct ub_sub_pref { unsigned mask; int value[2]; uint32_t rev[2]; };

static inline int ub_pref_valid(unsigned field,int v){
 return field==UB_PREF_P ? v>=-32&&v<=32 : field==UB_PREF_L ? v>=-12&&v<=0 : field==UB_PREF_SIZE&&v>=0&&v<=2;
}
static inline uint32_t ub_pref_seed(int p,int l){
 return (ub_pref_valid(UB_PREF_P,p)?1u|((uint32_t)(uint8_t)p<<8):0) |
        (ub_pref_valid(UB_PREF_L,l)?2u|((uint32_t)(uint8_t)l<<16):0);
}
static inline int ub_pref_byte(uint32_t x){return (int)(x&127u)-(int)(x&128u);}
static inline int ub_pref_value(uint32_t seed,unsigned i){return ub_pref_byte(seed>>(8+8*i));}
static inline uint32_t ub_pref_checked(uint32_t seed){
 unsigned m=seed&255u;
 return seed==ub_pref_seed(m&1?ub_pref_value(seed,0):-128,m&2?ub_pref_value(seed,1):-128)?seed:0;
}
static inline void ub_pref_put(uint8_t *b,const struct ub_sub_pref *p){
 b[0]=1;b[1]=(uint8_t)p->mask;
 for(unsigned i=0;i<2;i++){
  b[2+i]=(uint8_t)p->value[i];
  ub_bus_put32(b+4+4*i,p->rev[i]);
 }
}
static inline int ub_pref_get(struct ub_sub_pref *p,uint32_t role,const uint8_t *b,unsigned n){
 if(n!=UB_PREF_BYTES||b[0]!=1)return -1;
 unsigned mask=b[1];
 if(role==UB_BUS_ROLE_BDV ? !mask||mask>3 : role!=UB_BUS_ROLE_BDPLAY||mask!=UB_PREF_SIZE)return -1;
 p->mask=mask;
 for(unsigned i=0;i<2;i++){
  unsigned field=mask==UB_PREF_SIZE&&!i?UB_PREF_SIZE:1u<<i;
  p->value[i]=ub_pref_byte(b[2+i]);p->rev[i]=ub_bus_get32(b+4+4*i);
  if(mask&field){if(!p->rev[i]||!ub_pref_valid(field,p->value[i]))return -1;}
  else if(p->value[i]||p->rev[i])return -1;
 }
 return 0;
}
static inline int ub_pref_send(uint32_t role,const struct ub_sub_pref *p){
 uint8_t b[UB_PREF_BYTES];ub_pref_put(b,p);
 return ub_bus_report(UB_BUS_SVC_ENGAGE,role,UB_BUS_ROLE_ENGAGE,UB_SYS_SUB_PREF_REPORT,b,sizeof b);
}
#endif
