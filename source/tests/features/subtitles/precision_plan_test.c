/* The precise clock's part of apl_bdv's launch plan (features/subtitles/module.c precision_plan) with the real plan
 * builder (platform/delivery/plan_build.c): the payload goes in with the MM guard as its own patch unit.
 *   subtitles_plan_adds_mm_guard   precision on, 1.82 and 1.85: the payload is admitted and exactly one patch unit
 *                                  "mm_guard" is added for that firmware's variant, choice "guard"; the finished plan
 *                                  is valid and replaces 0x75ff8's 63 6d with 22 e0
 *   subtitles_plan_without_payload precision off: neither the payload nor the unit
 *   subtitles_plan_unsupported     a build of apl_bdv neither the guard nor the payload has a variant for: no unit, the
 *                                  builder stays valid, and the payload is left to premain's builder (1), which leaves
 *                                  it out and writes its "no ... variant for this firmware" note
 *   subtitles_plan_guard_without_variant  a build only the payload has a variant for: neither the unit nor the payload (0)
 *   dvd_plan_publishes_bridge   apl_meda_dvdv's part: before its plan is answered, the X bridge its presenter opens is
 *                               in UB_TEXT_DIR (this test's own folder) with engage's bytes, 0500, renamed into place
 * A partial install (the loader refuses the unit, the payload runs) is mm_gate_needs_guard's (mm_gate_test.c). */
#include "tests/features/subtitles/module_fixture.h"
#include "platform/bus/bus.h"
/* the module's bus handlers are linked but never called here (initial_on_test.c drives them) */
const struct ub_bus_op *ub_bus_call_op(const struct ub_bus_call *c){(void)c;abort();}
const struct ub_bus_peer *ub_bus_call_peer(const struct ub_bus_call *c){(void)c;abort();}
const uint8_t *ub_bus_call_body(const struct ub_bus_call *c,uint16_t *len){(void)c;(void)len;abort();}
int ub_bus_answer(struct ub_bus_call *c,int32_t result,uint32_t aux,const void *body,uint16_t len){(void)c;(void)result;(void)aux;(void)body;(void)len;abort();}
int ub_bus_busy(struct ub_bus_call *c,uint32_t retry){(void)c;(void)retry;abort();}
int ub_bus_done(struct ub_bus_call *c,int32_t result,const void *body,uint16_t len){(void)c;(void)result;(void)body;(void)len;abort();}
int ub_bus_refuse(struct ub_bus_call *c,int32_t result){(void)c;(void)result;abort();}
struct ub_bus_ref ub_bus_call_pending(const struct ub_bus_call *c){(void)c;abort();}
int ub_bus_defer(struct ub_bus_call *c,uint32_t ms,struct ub_bus_ref *ref){(void)c;(void)ms;(void)ref;abort();}
static int failures;
#define UB_CASE_TEST "precision_plan_test"
#include "tests/ub_test_case.h"
#define CHECK(c) do{if(!(c)){printf("FAIL precision_plan_test:%d: %s\n",__LINE__,#c);failures++;}}while(0)

static struct ub_plan_builder pb;
static unsigned char plan_raw[64*1024] __attribute__((aligned(8)));
static struct ub_part *clock_part(void){
 for(unsigned i=0;i<sizeof parts/sizeof *parts;i++)if(parts[i].plan==precision_plan)return &parts[i];
 return 0;
}
static int plan_for(const char *sha){
 struct ub_part *p=clock_part();
 memset(&pb,0,sizeof pb);
 CHECK(p&&!strcmp(p->process,"apl_bdv"));
 if(!p||ub_plan_begin(&pb,sha,(struct ub_plan_identity){7,8,9},0,0,1))return -1;
 return p->plan(p,&pb,sha);
}
static void subtitles_plan_adds_mm_guard(void){
 static const char *const shas[]={FX_SHA_BDV_182,FX_SHA_BDV_185};
 precision=1;
 for(unsigned f=0;f<2;f++){
  struct ub_plan_view v;size_t n;
  CHECK(plan_for(shas[f])==1);
  CHECK(!pb.error&&pb.units==1);
  if(pb.units!=1)continue;
  CHECK(pb.unit[0].kind==UB_UNIT_PATCH&&!strcmp(pb.unit[0].name,"mm_guard"));
  CHECK(pb.unit[0].patches==&fx_guard_variants[f]);
  CHECK(pb.unit[0].choice[0]==(unsigned char)ub_patch_choice(&fx_guard_site[0],"guard"));
  n=ub_plan_finish(&pb,plan_raw,sizeof plan_raw);
  CHECK(n&&!ub_plan_validate(&v,plan_raw,n));
  if(n&&!ub_plan_validate(&v,plan_raw,n)){
   const struct ub_plan_unit *u=ub_plan_unit_at(&v,0);const struct ub_plan_patch *s=ub_plan_patches(&v,u);
   CHECK(v.h->unit_count==1&&u->kind==UB_UNIT_PATCH&&u->site_count==1);
   CHECK(s[0].address==0x75ff8&&s[0].length==2&&s[0].module==0);
   CHECK(!memcmp(plan_raw+s[0].expected_offset,"\x63\x6d",2)&&!memcmp(plan_raw+s[0].replacement_offset,"\x22\xe0",2));
  }
 }
}
static void subtitles_plan_without_payload(void){
 precision=0;
 CHECK(plan_for(FX_SHA_BDV_182)==0);
 CHECK(!pb.error&&!pb.units);
 precision=1;
}
static void subtitles_plan_unsupported(void){
 size_t n;struct ub_plan_view v;
 precision=1;
 CHECK(plan_for("3333333333333333333333333333333333333333333333333333333333333333")==1);
 CHECK(!pb.error&&!pb.units);
 n=ub_plan_finish(&pb,plan_raw,sizeof plan_raw);
 CHECK(n&&!ub_plan_validate(&v,plan_raw,n)&&!v.h->unit_count);
}
static void subtitles_plan_guard_without_variant(void){
 precision=1;
 CHECK(plan_for(FX_SHA_PAYLOAD_ONLY)==0);
 CHECK(!pb.error&&!pb.units);
}
/* the builder's choice lookup the plan callbacks share (platform/delivery/plan_build.c ub_plan_patch_choices) */
static void plan_patch_choices(void){
 static const char *const only_stock[]={"stock"};
 static const unsigned char *const stock_bytes[]={fx_guard_stock};
 static const struct ub_patch_site two[]={{"a",0x1000,2,fx_guard_stock,fx_guard_names,fx_guard_choices,2},{"b",0x2000,2,fx_guard_stock,only_stock,stock_bytes,1}};
 const struct ub_patch_variant both={"1.82",FX_SHA_BDV_182,two,2,0,0},none={"1.82",FX_SHA_BDV_182,two,0,0,0};
 unsigned char choice[UB_PLAN_MAX_SITES];
 memset(choice,0xee,sizeof choice);
 CHECK(!ub_plan_patch_choices(&both,"stock",choice)&&choice[0]==1&&choice[1]==0);
 CHECK(ub_plan_patch_choices(&both,"guard",choice)==-1);   /* site b has no guard: no unit */
 CHECK(ub_plan_patch_choices(0,"guard",choice)==-1&&ub_plan_patch_choices(&none,"stock",choice)==-1);
 CHECK(ub_plan_patch_choices(&both,"stock",0)==-1);
}
/* the DVD engine's part publishes the X bridge (engines/text_handoff.h UB_X_BRIDGE_FILE) before its plan */
static void dvd_plan_publishes_bridge(void){
 struct ub_part *p=0;struct stat st;char path[256],cmd[300];unsigned char b[4];int fd;ssize_t n=-1;
 for(unsigned i=0;i<sizeof parts/sizeof *parts;i++)if(parts[i].process&&!strcmp(parts[i].process,"apl_meda_dvdv"))p=&parts[i];
 snprintf(cmd,sizeof cmd,"rm -rf '%s'",UB_TEXT_DIR);CHECK(!system(cmd));
 memset(&pb,0,sizeof pb);
 CHECK(p&&p->plan&&p->plan(p,&pb,FX_SHA_BDV_182)==1);
 snprintf(path,sizeof path,"%s/%s",UB_TEXT_DIR,UB_X_BRIDGE_FILE);
 CHECK(!lstat(path,&st)&&S_ISREG(st.st_mode)&&(st.st_mode&0777)==0500&&(size_t)st.st_size==ub_asset_external_subtitles_x_bridge_size);
 if((fd=open(path,O_RDONLY))>=0){n=read(fd,b,sizeof b);close(fd);}
 CHECK(n==(ssize_t)ub_asset_external_subtitles_x_bridge_size&&!memcmp(b,ub_asset_external_subtitles_x_bridge,(size_t)n));
}
int main(void){
 UB_CASE(0,plan_patch_choices);
 UB_CASE(0,subtitles_plan_adds_mm_guard);
 UB_CASE(0,subtitles_plan_without_payload);
 UB_CASE(0,subtitles_plan_unsupported);
 UB_CASE(0,subtitles_plan_guard_without_variant);
 UB_CASE(0,dvd_plan_publishes_bridge);
 if(ub_case_finish())return 1;
 printf("precision_plan_test %s\n",failures?"FAILED":"passed: the payload with its MM guard unit (1.82, 1.85), none without the payload or the guard's variant; the DVD part's X bridge published before its plan");
 return failures?1:0;
}
