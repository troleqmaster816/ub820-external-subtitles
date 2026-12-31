/* Host test: the real module set reads the shipped USB-CONTENTS/sub/modules.cfg
 * without a single config warning, then exercises the External Audio switch. Built with the registered module sources and
 * the generated sources by tests/run_tests.py. */
#include "platform/supervisor/ub.h"
#include "platform/delivery/plan_build.h"
#include "generated/payloads.h"
#include <stdio.h>
#include <string.h>
#include "platform/supervisor/system.h"
#include "platform/bus/frame.h"

#define UB_CASE_TEST "config_test"
#include "tests/ub_test_case.h"
static int failures;
/* The public build enables External Audio and registers exactly one part. */
static void public_audio(void){
 extern struct ub_module ub_module_external_audio;
 if(!ub_module_external_audio.enabled||ub_module_external_audio.part_count!=1){
  puts("FAIL: External Audio is not on in the public build");failures++;
  if(getenv("UB820_TEST_FAILFAST"))exit(1);
 }
}
static void shipped_config(void){
 char buf[8192];FILE *f;size_t n;
 /* The template itself must enable audio, even without the compiled default. */
 extern struct ub_module ub_module_external_audio;
 ub_module_external_audio.enabled=0;
 ub_log_open();ub_config_load();
 f=fopen(UB_LOG_FILE,"r");n=f?fread(buf,1,sizeof buf-1,f):0;if(f)fclose(f);
 buf[n]=0;
 const int read_ok=strstr(buf,"/modules.cfg (")!=0; /* "config: read <dir>/modules.cfg (N lines)" */
 for(char *line=buf;line&&*line;){
  char *next=strchr(line,'\n');if(next)*next++=0;
  if(strstr(line,"config:")&&!strstr(line,"config: read ")){printf("config warning: %s\n",line);failures++;}
  line=next;
 }
 if(!read_ok){puts("FAIL: modules.cfg not read");failures++;}
 for(struct ub_module *const *mm=ub_modules;*mm;mm++){
  printf("[%s] %s",(*mm)->id,(*mm)->enabled?"on":"off");
  for(const struct ub_option *o=(*mm)->options;o&&o->key;o++)printf(" %s=%d",o->key,*o->value);
  putchar('\n');
  /* SSH is opt-in. The CPU module is on (its row is shown) and its optimization Off: nothing is
   * loaded into the kernel until the user chooses On. */
  if(!strcmp((*mm)->id,"cpu"))
   for(const struct ub_option *o=(*mm)->options;o&&o->key;o++)
    if(!strcmp(o->key,"optimize")&&*o->value){puts("FAIL: CPU optimization enabled in shipped config");failures++;}
  if(!(*mm)->enabled&&strcmp((*mm)->id,"ssh")){
   printf("FAIL config_test: case shipped_config: %s is off in the shipped config\n",(*mm)->id);
   failures++;if(getenv("UB820_TEST_FAILFAST"))exit(1);
  }
 }
}
/* the SFTP password (the New password action's note) never in engage's ctl dump */
static void sftp_dump_mask(void){
 static uint8_t buf[16384];struct ub_bus_json j;
 ub_sys_action_note(UB_SYS_A_SFTP_NEW_PASS,"%s","K7M3P9Q2");
 ub_bus_json_init(&j,buf,0,sizeof buf-1);ub_bus_json_begin(&j,0);ub_sys_dump(&j);ub_bus_json_end(&j);
 buf[j.pos<sizeof buf-1?j.pos:sizeof buf-1]=0;
 if(strstr((char *)buf,"K7M3P9Q2")||!strstr((char *)buf,"(8 characters)")){puts("FAIL: the SFTP password is in the ctl dump, or its masked note is missing");failures++;}
}
/* SFTP: the module on (its row is shown), the server off until the viewer turns it on (the default, no config read) */
static void sftp_default_off(void){
 extern struct ub_module ub_module_sftp;
 if(!ub_module_sftp.enabled){puts("FAIL: the sftp module is off by default (no menu row)");failures++;}
 for(const struct ub_option *o=ub_module_sftp.options;o&&o->key;o++)
  if(!strcmp(o->key,"active")&&*o->value){puts("FAIL: SFTP on by default");failures++;}
}
/* The real registry and both launch variants, before and after the startup file. */
#define REQUIRE(x) do { if(!(x)){printf("FAIL config_test: case %s: %d %s\n",ub_case_now,__LINE__,#x);failures++;if(getenv("UB820_TEST_FAILFAST"))exit(1);} } while(0)
static void audio_startup(void){
 REQUIRE(!ub_module_enabled("external_audio"));
}
static void audio_switch(void){
 extern struct ub_module ub_module_external_subtitles;
 const struct ub_payload *clock=&ub_payload_external_subtitles_precision_source;
 struct ub_part *p=NULL;
 for(unsigned i=0;i<ub_module_external_subtitles.part_count;i++)
  if(ub_module_external_subtitles.parts[i].payload==clock)p=ub_module_external_subtitles.parts+i;
 REQUIRE(p&&p->plan&&clock->variant_count==2);
 if(!p||!p->plan)return;
 char dir[]="/tmp/config-audio-XXXXXX",path[128];
 if(!mkdtemp(dir)){REQUIRE(0);return;}
 snprintf(path,sizeof path,"%s/modules.cfg",dir);
 REQUIRE(!setenv("UB_TEST_CONFIG_DIR",dir,1));
 for(int on=-1;on<=1;on++){
  if(on>=0){
   FILE *f=fopen(path,"w");
   if(!f){REQUIRE(0);break;}
   REQUIRE(fprintf(f,"[external_audio]\nenabled=%d\n",on)>0);
   REQUIRE(!fclose(f));
  }
  ub_config_load();
  REQUIRE(ub_module_enabled("external_audio")==!!on);
  for(unsigned i=0;i<clock->variant_count;i++){
   const struct ub_payload_variant *v=clock->variants+i;
   struct ub_plan_builder b;
   REQUIRE(!ub_plan_begin(&b,v->sha256,(struct ub_plan_identity){7,8,9},0,0,1));
   REQUIRE(p->plan(p,&b,v->sha256)==1);
   REQUIRE(b.pending_count==(unsigned)!on);
   if(!on)REQUIRE(b.pending_count==1&&!strcmp(b.pending[0].symbol,"ub_audio_off")&&b.pending[0].value==1);
   REQUIRE(ub_plan_add_payload(&b,clock,v,b.pending,b.pending_count)>=0&&!b.error);
  }
 }
 REQUIRE(!unsetenv("UB_TEST_CONFIG_DIR"));
 REQUIRE(!unlink(path));REQUIRE(!rmdir(dir));
}
int main(void){
 UB_CASE(0,audio_startup);
 UB_CASE(0,public_audio);
 UB_CASE(0,sftp_default_off);
 UB_CASE(0,shipped_config);
 UB_CASE(0,sftp_dump_mask);
 UB_CASE(0,audio_switch);
 if(ub_case_finish())return 1;
 printf("%s (%d failures)\n",failures?"config_test FAILED":"config_test passed",failures);
 return failures!=0;
}
