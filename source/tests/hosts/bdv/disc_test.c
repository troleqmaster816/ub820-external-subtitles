/* apl_bdv 1.82/1.85 setter frames. Keep the decision and wire production
 * code real, substituting only the original setter and report transport. */
#include "hosts/bdv/disc.c"
#include <assert.h>
#include <string.h>
#define UB_CASE_TEST "disc_test"
static int failures;
#include "tests/ub_test_case.h"

static _Alignas(8) uint32_t frame[10];
static uint32_t medium,msg[6];
static uint8_t medm[0x790],sent[12];
static unsigned calls,sends;
static int result,delivery,arg;

int ub_bus_report(const char *svc,uint32_t role,uint32_t owner,uint16_t op,const void *body,uint16_t n){
 assert(!strcmp(svc,"engage")&&role==UB_BUS_ROLE_BDV&&owner==UB_BUS_ROLE_ENGAGE);
 assert(op==0x122&&n==sizeof sent);
 memcpy(sent,body,n);sends++;errno=EBUSY;return delivery;
}
static int original(int v){arg=v;calls++;errno=ERANGE;return result;}
static uint64_t call(enum entry e,int v,uint32_t lr){
 return route(e,original,v,lr,frame,(uintptr_t)medm);
}
static void reset(void){
 ub_disc=(struct disc_state){0};calls=sends=0;result=delivery=0;
 ub_disc_message=msg;ub_disc_medium=&medium;ub_disc_medm=medm;
 medium=0x20;msg[2]=3;
}
static uint64_t menu(int l,int v){
 frame[l?7:9]=l?0x50a59:0x5161f;frame[l?5:7]=(uint32_t)(uintptr_t)msg;
 msg[3]=l?102:100;msg[5]=(uint32_t)v;
 return call(l?EA:D3,v,l?0x5c507:0x5c417);
}
static void learn(void){
 reset();result=-1;assert(menu(0,5)==UINT32_MAX&&calls==1&&!sends&&!ub_disc.seed);
 result=0;delivery=-1;
 assert(!menu(0,-32)&&calls==2&&arg==-32&&errno==ERANGE&&sends==1&&ub_disc.seed==0xe001);
 assert(!menu(0,-13)&&sends==2);
 delivery=0;assert(!menu(1,-9)&&sends==3&&ub_disc.seed==0xf7f303);
 assert(!memcmp(sent,(uint8_t[]){1,3,243,247,2,0,0,0,1,0,0,0},12));
 assert(!menu(0,0)&&ub_disc.seed==0xf70003&&sends==4);
 assert(!memcmp(sent,(uint8_t[]){1,1,0,0,3,0,0,0,0,0,0,0},12));
 ub_disc.revision[1]=UINT32_MAX;assert(!menu(1,0)&&ub_disc.seed==3&&sends==4);
}
static void guards(void){
 reset();assert(!menu(1,-12));
 msg[2]=1;assert(call(EA,-12,0x5c507)==tail(original,-12));msg[2]=3;
 assert(call(EA,0,0x5c507)==tail(original,0));
 msg[3]=100;assert(call(EA,-12,0x5c507)==tail(original,-12));
 msg[3]=102;frame[5]=1;assert(call(EA,-12,0x5c507)==tail(original,-12));
 assert(menu(1,-13)==tail(original,-13)&&menu(1,1)==tail(original,1));
 assert(menu(0,-33)==tail(original,-33)&&menu(0,33)==tail(original,33));
 assert(!menu(0,32));
 frame[7]=1;assert(call(D3,32,0x5c417)==tail(original,32));
 medium=0x120;assert(menu(0,0)==tail(original,0));
 assert(route(D3,original,1,0x5c416,(void *)8,1)==tail(original,1));
 medm[0x78d]=0x20;   /* the bound context would restore, but r4 is foreign */
 assert(route(EA,original,1,0x440ff,0,1)==tail(original,1));
 assert(calls==2&&sends==2);
}
static void restore(void){
 const unsigned p[]={0x5e5d3,0x43f27,0x440f7},l[]={0x5e5db,0x43f2f,0x440ff};
 reset();
 for(unsigned i=0;i<3;i++){
  medium=i?0x30:0x20;medm[0x78d]=i==1?0x21:0x22;
  ub_disc.seed=0xf70002;
  assert(call(POSITION,3,p[i])==tail(original,3));
  assert(call(EA,0,l[i])==tail((disc_fn)(uintptr_t)0x5c4fd,-9));
  frame[7]=l[i];assert(call(EA,-9,0x5c507)==tail(original,-9));
  ub_disc.seed=1;assert(call(POSITION,3,p[i])==tail(original,0)&&call(EA,-2,l[i])==tail(original,-2));
  medium=i?0x40:0x30;medm[0x78d]=0x50;assert(call(POSITION,3,p[i])==tail(original,3));
 }
 ub_disc.seed=0xf70003;assert(call(EA,0,0x401d5)==tail(original,0));
 assert(call(POSITION,9,0x5161f)==tail(original,9)&&!sends&&!calls);
}
static void wire(void){
 struct ub_sub_pref p;
 uint8_t a[13]={0},*b=a+1;
 uint32_t role=UB_BUS_ROLE_BDV;
 b[0]=1;b[1]=1;b[2]=32;b[7]=1;
 assert(!ub_pref_get(&p,role,b,12)&&p.rev[0]==0x1000000);
 assert(ub_pref_get(&p,role,b,11)&&ub_pref_get(&p,role,b,13));
 assert(ub_pref_get(&p,UB_BUS_ROLE_BDPLAY,b,12)&&ub_pref_get(&p,UB_BUS_ROLE_CTL,b,12));
 b[2]=33;assert(ub_pref_get(&p,role,b,12));b[2]=0;
 b[3]=1;assert(ub_pref_get(&p,role,b,12));b[3]=0;
 b[8]=1;assert(ub_pref_get(&p,role,b,12));b[8]=0;
 b[7]=0;assert(ub_pref_get(&p,role,b,12));b[7]=1;
 b[0]=2;assert(ub_pref_get(&p,role,b,12));b[0]=1;
 for(unsigned i=0;i<256;i++){
  b[1]=i;
  assert((ub_pref_get(&p,role,b,12)==0)==(i==1));
  assert((ub_pref_get(&p,UB_BUS_ROLE_BDPLAY,b,12)==0)==(i==4));
 }
 assert(!ub_pref_checked(0x1000001)&&!ub_pref_checked(0x10100)&&!ub_pref_checked(0x2101));
}
int main(void){
 UB_CASE(0,learn);UB_CASE(0,guards);UB_CASE(0,restore);UB_CASE(0,wire);
 if(ub_case_finish())return 1;
 puts("disc_test passed: accepted edits, frame guards, restore origins and canonical REPORT");
 return 0;
}
