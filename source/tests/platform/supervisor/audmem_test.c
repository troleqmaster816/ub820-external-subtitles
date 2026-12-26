/* The audio memory file's grammar and projection alone (platform/supervisor/audmem.c): host with the
 * alignment sanitizer (audmem_test) and ARMv7 Thumb under qemu-arm (audmem_arm). Rows of odd path
 * lengths start at odd offsets; byte accessors only.
 *   grammar   whole-file refusal: every truncation, version, route, flags, duplicate, double automatic
 *             row, zero disc, unverified view; verified absence and an empty file are empty
 *   project   compose order (newest edited disc first, then base order), Off and Forget, lookup */
#define UB_CASE_TEST "audmem_test"
#include "tests/ub_test_case.h"
#include "platform/supervisor/audmem.h"
#include <stdio.h>
static int failures;
#define CHECK(x) do { if (!(x)) { failures++; printf("FAIL audmem_test: case %s: %d %s\n",ub_case_now,__LINE__,#x); \
 if (getenv("UB820_TEST_FAILFAST")) exit(1); } } while (0)

static struct ub_am m;
static uint8_t file[4096], out[65536];
static uint32_t n, row_at[3];
static const struct ub_ai_scope scope = {.boot=1,.pid=3,.birth=4,.load=5,.media=2,.rev=1,.disc={7},.edition={8}};
static uint32_t row(uint8_t *at, uint8_t disc, const char *path, uint64_t token, uint8_t flags) {
 struct ub_ai_topic t = {.h=scope,.size=3,.path=(const uint8_t *)path,.length=(uint16_t)strlen(path),.route=1};
 uint8_t zero[32] = {0};
 t.h.disc[0] = disc; t.digest[0] = disc;
 return ub_am_row(at,&t,zero,token,flags,NULL);
}
static void build(void) {
 static const char *const path[3] = {"a.flac","bb.flac","ccc.mka"};
 static const uint8_t disc[3] = {7,7,8}, flags[3] = {UB_AM_AUTO,UB_AM_MULTI,UB_AM_AUTO};
 memcpy(file,"UBAM\1",5);
 n = 5;
 for (int i = 0; i < 3; i++) { row_at[i] = n; n += row(file+n,disc[i],path[i],(uint64_t)i*9,flags[i]); }
 ub_am_init(&m);
}
static int view(const uint8_t *b, uint32_t len, int source, int verified) {
 struct ub_store_event ev = {.kind=UB_STORE_EV_DOMAIN_VIEWED,.domain=UB_STORE_D_AUDMEM,.source=(uint8_t)source,
                             .verified=(uint8_t)verified};
 ev.u.view.media_gen = 2; ev.u.view.n = len; ev.u.view.bytes = b;
 ub_am_event(&m,&ev,&scope);
 return m.valid;
}
static int refused(uint32_t at, uint8_t v) {
 uint8_t keep = file[at];
 file[at] = v;
 int r = !view(file,n,UB_STORE_SRC_TARGET,1);
 file[at] = keep;
 return r;
}
static void grammar(void) {
 build();
 CHECK(row_at[1] % 2 == 1 && view(file,n,UB_STORE_SRC_TARGET,1) && m.length == n);
 for (uint32_t k = 0; k < n; k++)
  CHECK(view(file,k,UB_STORE_SRC_TARGET,1) == (!k || k == 5 || k == row_at[1] || k == row_at[2]));
 CHECK(!view(file,n,UB_STORE_SRC_TARGET,0) && !view(file,n,UB_STORE_SRC_LEGACY,1));
 CHECK(refused(4,3) && refused(row_at[1]+124,3) && refused(row_at[1]+125,4) && refused(row_at[2],0));
 CHECK(refused(row_at[1]+125,UB_AM_AUTO));                       /* two automatic rows of one edition */
 memcpy(file+n,file+row_at[2],n-row_at[2]);                     /* a duplicate row */
 CHECK(!view(file,n+(n-row_at[2]),UB_STORE_SRC_TARGET,1));
 CHECK(view(file,0,UB_STORE_SRC_ABSENT,1) && view(file,0,UB_STORE_SRC_TARGET,1) && !view(file,5,UB_STORE_SRC_ABSENT,1));
}
static void project(void) {
 uint32_t used = 0;
 uint8_t pick[UB_AM_ROW+UB_AI_PATH_MAX];
 build();
 CHECK(view(file,n,UB_STORE_SRC_TARGET,1));
 const uint8_t *r = ub_am_find(&m,&scope,NULL,0);
 CHECK(r && ub_bus_get16(r+126) == 6 && !memcmp(r+UB_AM_ROW,"a.flac",6));
 CHECK(ub_am_find(&m,&scope,file+row_at[1],0) && !ub_am_find(&m,&scope,file+row_at[1],1));
 struct ub_ai_scope nine = scope;
 nine.disc[0] = 9;
 row(pick,9,"dddd.flac",0,UB_AM_AUTO);
 CHECK(ub_am_stage(&m,UB_AM_PICK,&nine,pick) && ub_am_stage(&m,UB_AM_OFF,&scope,NULL));
 uint32_t mark = m.domain.freeze(m.domain.user);
 CHECK(!m.domain.compose(m.domain.user,mark,file,n,UB_STORE_SRC_TARGET,out,sizeof out,&used));
 /* disc 7 (the newest edit) first, its automatic flag cleared, then 9, then 8 */
 CHECK(used == n+UB_AM_ROW+9 && out[5] == 7 && !out[5+125] && out[row_at[1]] == 7 && out[row_at[2]] == 9 &&
       out[row_at[2]+UB_AM_ROW+9] == 8);
 CHECK(view(out,used,UB_STORE_SRC_TARGET,1) && !ub_am_find(&m,&scope,NULL,0));
 CHECK(ub_am_stage(&m,UB_AM_FORGET,&scope,NULL) && !ub_am_find(&m,&scope,file+row_at[1],0));
}
static void upgrade(void) {
 build();
 CHECK(view(file,n,UB_STORE_SRC_TARGET,1));
 uint8_t pick[1200],zero[32]={0};
 struct ub_ai_topic t={.h=scope,.size=3,.route=1,.length=7,.path=(const uint8_t *)"bb.flac"};
 t.tracks.n=1;
 uint8_t *tr=t.tracks.row[0];
 tr[0]=9; tr[8]=1; memcpy(tr+11,"pol",3); tr[14]=3; memcpy(tr+15,"Dub",3);
 unsigned len=ub_am_row(pick,&t,zero,9,UB_AM_AUTO,NULL);
 CHECK(len>UB_AM_ROW+7 && ub_am_stage(&m,UB_AM_PICK,&scope,pick));
 uint32_t used=0, mark=m.domain.freeze(m.domain.user);
 CHECK(!m.domain.compose(m.domain.user,mark,file,n,UB_STORE_SRC_TARGET,out,sizeof out,&used));
 CHECK(out[4]==2 && used==n+len-(UB_AM_ROW+7) && !memcmp(out+5,pick,len));
 CHECK(view(out,used,UB_STORE_SRC_TARGET,1));
 for (unsigned i=5+UB_AM_ROW+7;i<5+len;i++) CHECK(!view(out,i,UB_STORE_SRC_TARGET,1));
 uint8_t *desc=out+5+UB_AM_ROW+7;
 desc[0]^=1; CHECK(!view(out,used,UB_STORE_SRC_TARGET,1)); desc[0]^=1;
 desc[15]=0; CHECK(!view(out,used,UB_STORE_SRC_TARGET,1)); desc[15]='D';
 out[4]=1;
 CHECK(!view(out,used,UB_STORE_SRC_TARGET,1));
 /* a description the caller already holds (a recall's): only ever that token's own */
 struct ub_ai_topic u=t;
 u.tracks.n=0;
 uint8_t again[1200];
 CHECK(ub_am_row(again,&u,zero,9,UB_AM_AUTO,tr)==len && !memcmp(again,pick,len));
 CHECK(ub_am_row(again,&u,zero,8,UB_AM_AUTO,tr)==UB_AM_ROW+7 && !(again[125]&UB_AM_DESC));
}
int main(void) {
 UB_CASE(0,upgrade);
 UB_CASE(0,grammar);
 UB_CASE(0,project);
 if (ub_case_finish() || failures) return 1;
 puts("audmem_test passed");
 return 0;
}
