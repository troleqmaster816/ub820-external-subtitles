/* Both domains use the controller's real request, listing worker, gate and page codec. */
#define main ordinary_io_test
#define UB_PICKER_OWN_UFS_STAT
#define UB_CASE_TEST "audio_catalogue_test"
#include "tests/hosts/bdplay/io_test.c"   /* with tests/ub_test_case.h and failures */
#undef main
static int stats;
#define CHECK(x) do { if(!(x)){failures++;printf("FAIL audio_catalogue_test: case %s: %d %s\n",ub_case_now,__LINE__,#x);if(getenv("UB820_TEST_FAILFAST"))exit(1);} } while(0)
int UFS_Stat(const char *p,void *out){
 stats++;
 CHECK(!store_try());
 uint8_t *b=out;
 ub_bus_put32(b+16,UB_UFS_S_IFREG);
 ub_bus_put32(b+48,13);ub_bus_put32(b+52,2);
 return strstr(p,"bad.")?1:0;
}
static void audio_listing_rows(void){
 static const unsigned folders[]={63,64,70,300};
 for(unsigned k=0;k<4;k++){
  unsigned n=folders[k];
  setup();add("/mnt/usb/Film.mka");
  for(unsigned i=n;i;i--){char path[48];snprintf(path,sizeof path,"/mnt/usb/F%03u/",i);add(path);}
  CHECK(rcpt(req_send(UB_SUB_Q_LIST_AUDIO,"/mnt/usb"))&&bd.state.count==n+1&&bd.state.cat_result==UB_OK);
  CHECK(!strcmp(bd.state.items[n].path,"/mnt/usb/Film.mka")&&bd.state.items[n].size==UINT64_C(0x20000000d));
 }
 setup();stats=0;
 add("/mnt/usb/Film/");add("/mnt/usb/Film/PL.MkA");add("/mnt/usb/Film/extra.srt");
 add("/mnt/usb/Film/bad.aac");add("/mnt/usb/Film/lOaDeR.MkV");
 uint32_t id=req_send(UB_SUB_Q_LIST_FLAT_AUDIO,"/mnt/usb");
 CHECK(rcpt(id)&&bd.state.cat_kind==UB_LIST_AUDIO_FLAT && bd.state.count==1 && bd.state.cat_result==UB_LIMIT);
 const struct ub_item *it=bd.state.items;
 CHECK(it->kind==UB_KIND_AUDIO && !strcmp(it->path,"/mnt/usb/Film/PL.MkA") && it->size==UINT64_C(0x20000000d));
 CHECK(stats==2 && !listed_file(it->path));
 id=req_send(UB_SUB_Q_LIST_AUDIO,"/mnt/usb/Film");
 CHECK(rcpt(id) && bd.state.cat_kind==UB_LIST_AUDIO_FOLDER && bd.state.count==2 && stats==4);
 CHECK(it[0].kind==UB_KIND_DIR && it[1].size==UINT64_C(0x20000000d));
 id=req_send(UB_SUB_Q_LIST_FLAT,"/mnt/usb");
 CHECK(rcpt(id) && bd.state.cat_kind==UB_LIST_FLAT && bd.state.count==1 && listed_file("/mnt/usb/Film/extra.srt"));
}
static void audio_item_wire(void){
 uint8_t b[300];
 struct ub_item it={.kind=UB_KIND_AUDIO,.path="PL.mka",.size=UINT64_C(0x20000000d)},d;
 const uint8_t want[]={4,6,'P','L','.','m','k','a',13,0,0,0,2,0,0,0};
 for(int a=0;a<8;a++){
  unsigned n=ub_sub_item_put(b+a,sizeof b-8,&it);
  CHECK(n==sizeof want && !memcmp(b+a,want,n));
  CHECK(ub_sub_item_get(b+a,n,&d)==n && d.kind==UB_KIND_AUDIO && d.size==it.size);
  for(unsigned k=0;k<n;k++)CHECK(!ub_sub_item_get(b+a,k,&d));
  memset(b+a+8,0,8);CHECK(!ub_sub_item_get(b+a,n,&d));
 }
}
static void subtitle_golden(void){
 uint8_t b[408],gold[408]={1,0,0,0,2,0,0,0,3,0,0,0,0,0,0,0,1};
 struct ub_sub_list q={.path="/mnt/usb"};
 CHECK(UB_SUB_Q_LIST==0x401 && UB_SUB_Q_LIST_FLAT==0x402 && ub_sub_list_put(b,&q)==16 &&
       !memcmp(b,"\0\0\0\0\0\0\0\0/mnt/usb",16));
 struct ub_item it={.kind=UB_KIND_FILE,.path="/mnt/usb/a.srt"};
 CHECK(ub_sub_item_put(b,sizeof b,&it)==16 && !memcmp(b,"\1\16/mnt/usb/a.srt",16));
 struct ub_sub_cat c={.rev=1,.list_id=2,.pending_id=3,.count=1,.dir="/mnt/usb",.kind=UB_LIST_FLAT};
 memcpy(gold+20,"/mnt/usb",8);gold[404]=1;
 ub_sub_cat_put(b,&c);
 CHECK(UB_SUB_CAT_BYTES==408 && !memcmp(b,gold,408));
 for(unsigned kind=0;kind<UB_LIST_KIND_END;kind++){
  c.kind=kind;c.count=65;ub_sub_cat_put(b,&c);
  CHECK(ub_sub_cat_get(b,sizeof b,&c)==((kind==UB_LIST_FLAT||kind==UB_LIST_AUDIO_FLAT)?-1:0));
 }
}
int main(void){
 picker_world();
 UB_CASE(0,audio_listing_rows);
 UB_CASE(0,audio_item_wire);
 UB_CASE(0,subtitle_golden);
 ub_test_reset();
 if(ub_case_finish()||failures)return 1;
 puts("audio_catalogue_test passed");return 0;
}
