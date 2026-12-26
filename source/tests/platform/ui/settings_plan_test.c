/* Exercise the actual Settings plan callback before ui.start (registry order).
 * The second part has no parameter. A skipped third one reuses the pending array. */
#define main premain_fixture_main
#include "tests/platform/delivery/premain_helper_test.c"
#undef main
#define UB_CASE_TEST "settings_plan_test"
#include "tests/ub_test_case.h"
#include <stdarg.h>
static const char *ctk;
static int hashes,avail,kicks,published;
static char note[96];
static int fake_hash(const char *file,char hash[65]){
 if(strcmp(file,"/usr/dtvrec/lib/libctk.so"))return -1;
 hashes++;if(!ctk)return -1;strcpy(hash,ctk);return 0;
}
#define ub_hash_file fake_hash
#include "platform/ui/module.c"
#undef ub_hash_file
#undef CHECK
#define CHECK(c) do{if(!(c)){printf("FAIL settings_plan_test: case %s: %d %s\n",ub_case_now,__LINE__,#c);failures++;if(getenv("UB820_TEST_FAILFAST"))exit(1);}}while(0)
void ub_sys_avail(uint16_t id,int on){if(id==UB_SYS_O_DARK_MENUS)avail=on;}
void ub_sys_option_note(uint16_t id,const char *fmt,...){
 va_list ap;CHECK(id==UB_SYS_O_DARK_MENUS);va_start(ap,fmt);vsnprintf(note,sizeof note,fmt,ap);va_end(ap);
}
void ub_engage_kick(struct ub_module *m){CHECK(m==&ub_module_ui);kicks++;}
int ub_native_plans_refresh(void){return published;}
static int skip(struct ub_part *p,struct ub_plan_builder *b,const char *sha){
 (void)p;(void)sha;CHECK(!b->pending_count);CHECK(!ub_plan_param(b,"other",42));return 0;
}
static void per_part(void){
 static unsigned char buf[1<<20] __attribute__((aligned(8)));
 static const struct {const char *pin;int dark,known;} cases[]={{UB_CTK_182,1,1},{UB_CTK_185,0,1},{"other",1,0},{NULL,1,0}};
 struct ub_plan_view v;struct stat st;struct ub_payload second;struct ub_part list[4];
 setup();settings_payload.premain=1;second=settings_payload;second.name="second";
 for(int i=0;i<4;i++)list[i]=set_parts[0];
 list[0].plan=parts[1].plan;list[1].payload=&second;list[2].plan=skip;list[3].plan=skip;
 setm.parts=list;setm.part_count=4;
 for(unsigned i=0;i<sizeof cases/sizeof *cases;i++){
  memset(&ui,0,sizeof ui);hashes=0;avail=-1;ctk=cases[i].pin;ui.dark=cases[i].dark;
  CHECK(ub_premain_publish(0)&UB_PREMAIN_SETTING);ui_start(&ub_module_ui);
  CHECK(hashes==1&&avail==cases[i].known);
  if(plan_of("apl_setting",&v,buf,sizeof buf,&st)||v.h->unit_count!=2){CHECK(0);continue;}
  const struct ub_plan_unit *u=ub_plan_unit_at(&v,0);unsigned n=settings_variant.binding_count;
  CHECK(ub_plan_unit_at(&v,1)->binding_count==n);
  if(u->binding_count!=n+1){CHECK(0);continue;}
  const struct ub_plan_binding *param=ub_plan_bindings(&v,u)+n;
  CHECK(param->name_length==strlen("ub_dark_menus")&&!memcmp(v.raw+param->name_offset,"ub_dark_menus",param->name_length));
  CHECK(param->value==(unsigned)(cases[i].known&&cases[i].dark));
 }
 ub_premain_clear();
}
static void limits(void){
 struct ub_plan_builder b={0};struct ub_plan_identity id={1,2,3};
 CHECK(ub_plan_param(&b,"bad/name",1)<0&&b.error);
 b.error=0;
 for(unsigned i=0;i<UB_PLAN_MAX_PARAMS;i++)CHECK(!ub_plan_param(&b,"sym",i));
 CHECK(ub_plan_param(&b,"sym",1)<0&&b.error);
 for(int i=0;i<2;i++){
  const struct ub_payload *p=&ub_payload_ui_settings;
  CHECK(!ub_plan_begin(&b,p->sha256,id,0,0,1));
  CHECK(ub_plan_add_payload(&b,p,p->variants,i?b.pending:NULL,i?UB_PLAN_MAX_PARAMS+1:1)<0&&b.error);
 }
}
static void retry(void){
 ub_module_ui.set(options,1,1);CHECK(kicks==1);
 published=UB_PREMAIN_BDV;bus.pass(&ub_module_ui);CHECK(ui.refresh&&strstr(note,"Retrying"));
 published=UB_PREMAIN_SETTING;row_step(0,0);CHECK(!ui.refresh&&!note[0]);
}
int main(void){
 UB_CASE(0,per_part);UB_CASE(0,limits);UB_CASE(0,retry);
 if(ub_case_finish()||failures)return 1;
 puts("settings_plan_test passed");return 0;
}
