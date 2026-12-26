/* Host test: the real module set reads the shipped USB-CONTENTS/sub/modules.cfg
 * without a single config warning. Built with the registered module sources and
 * the generated sources by tests/run_tests.py. */
#include "platform/supervisor/ub.h"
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
  if(!(*mm)->enabled&&strcmp((*mm)->id,"ssh")){printf("FAIL: %s is off in the shipped config\n",(*mm)->id);failures++;}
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
int main(void){
 UB_CASE(0,public_audio);
 UB_CASE(0,sftp_default_off);
 UB_CASE(0,shipped_config);
 UB_CASE(0,sftp_dump_mask);
 if(ub_case_finish())return 1;
 printf("%s (%d failures)\n",failures?"config_test FAILED":"config_test passed",failures);
 return failures!=0;
}
