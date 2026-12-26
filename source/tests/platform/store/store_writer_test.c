/* Writer decisions on sparse images. No data sector may be requested for admission. */
#define _GNU_SOURCE
#include "tests/platform/store/exfat_image.h"
#include "platform/store/usb_lock.h"
#include "platform/store/store_wire.h"
#define UB_CASE_TEST "store_writer_test"
#include "tests/ub_test_case.h"
static int failures;
#define CHECK(c) do { if (!(c)) { printf("FAIL store_writer_test: %d %s\n", __LINE__, #c); failures++; if (getenv("UB820_TEST_FAILFAST")) exit(1); } } while (0)
static struct ub_vol_scratch scratch;
static struct ub_vol_dev dev;
static struct ub_vol vol;
static unsigned sectors;
static int counted(void *ctx, uint64_t lba, uint32_t n, uint8_t *b) {
 sectors += n;
 return img_read(ctx,lba,n,b);
}
static void attach(struct img *m) {
 struct ub_vol_found f;
 dev = (struct ub_vol_dev){counted,m,m->sectors};
 CHECK(!ub_vol_locate(&dev,&f,&scratch) && f.fs);
 struct ub_ufs_media pin = {.version=3,.flags=UB_UFS_ID_VOLUME,.disk_sectors=m->sectors,
                            .fs=f.fs,.vol_lba=f.lba,.vbr_digest=f.vbr_digest};
 CHECK(!ub_vol_open_pinned(&vol,&dev,&pin,&scratch));
}
static int inspect(const char *p, uint64_t len, int rc) {
 struct ub_vol_name name;
 return ub_vol_inspect(&vol,p,rc,UB_UFS_S_IFREG,len,0,&name);
}
static void fragmented(void) {
 struct img m; struct xf x;
 img_init(&m,131072);
 struct xdir root=xf_mkfs(&x,&m,0,m.sectors,3);
 uint64_t len=4097u*4096u;
 xf_file(&x,&root,"big",0,len,XF_FRAG);
 uint32_t c=xf_clusters(&x,3,XF_CONTIG);
 xf_set(&x,&root,"linear",32,3,c,9000,9000,0);
 attach(&m);
 sectors=0;
 CHECK(inspect("big",len,0)==UB_VOL_LOCAL && sectors==8);
 sectors=0;
 CHECK(inspect("linear",9000,0)==UB_VOL_LOCAL && sectors==7);
 xf_bit(&x,c,0);
 CHECK(inspect("linear",9000,0)==UB_VOL_UNKNOWN && vol.err==UB_VOL_E_STRUCT);
 img_free(&m);
}
static void zero_eoc(void) {
 struct img m; struct fat f;
 img_init(&m,70000); fat_mkfs(&f,&m,0,70000,1,"HELPER     ");
 uint32_t c=fat_alloc(&f);
 fat_entry(&f,f.root,"ZERO       ",0,32,c,0);
 attach(&m);
 CHECK(inspect("zero",0,0)==UB_VOL_LOCAL);
 fat_set2(&f,c,0x0FFFFFF8);
 CHECK(inspect("zero",0,0)==UB_VOL_UNKNOWN && vol.err==UB_VOL_E_MIRROR);
 fat_set(&f,c,c+1); attach(&m);
 CHECK(inspect("zero",0,0)==UB_VOL_UNKNOWN);
 fat_set(&f,c,c); attach(&m);
 struct ub_vol_entry e={.first=c,.size=513,.vdl_ok=1};
 CHECK(ub_vol_check_head(&vol,&e)<0 && vol.err==UB_VOL_E_STRUCT);
 fat_set(&f,c,c+1);
 CHECK(ub_vol_check_head(&vol,&e)<0);
 img_free(&m);
}
static void names(void) {
 struct img m; struct fat f; struct ub_vol_name a,b;
 img_init(&m,70000); fat_mkfs(&f,&m,0,70000,1,"HELPER     ");
 uint32_t c=fat_alloc(&f);
 fat_entry(&f,f.root,"LONGNA~1SRT","Long name.srt",32,c,7);
 fat_entry(&f,f.root,"TWIN    SRT",0,32,c,7);
 attach(&m);
 CHECK(inspect("new",0,UB_UFS_ENOENT)==UB_VOL_ABSENT);
 CHECK(inspect("new",0,-1)==UB_VOL_UNKNOWN);
 CHECK(inspect("missing/new",0,UB_UFS_ENOENT)==UB_VOL_UNKNOWN);
 CHECK(inspect("twin.srt",6,0)==UB_VOL_UNKNOWN);
 CHECK(ub_vol_inspect(&vol,"LONG NAME.SRT",0,UB_UFS_S_IFREG,7,0,&a)==UB_VOL_SHARED);
 CHECK(ub_vol_inspect(&vol,"longna~1.srt",0,UB_UFS_S_IFREG,7,0,&b)==UB_VOL_SHARED && a.match==b.match);
 fat_entry(&f,f.root,"OTHER   SRT","long name.srt",32,fat_alloc(&f),7);
 CHECK(inspect("Long name.srt",7,0)==UB_VOL_UNKNOWN && vol.err==UB_VOL_E_STRUCT);
 img_free(&m);
}
static void pin_state(void) {
 uint8_t data[UB_STORE_STATE_MAX+1],*b=data+1;
 struct ub_store_state_hdr h={.boot_lo=1,.media_state=UB_STORE_M_VERIFIED,.media_gen=1,.write_gate=1,
      .volume={.version=3,.flags=UB_UFS_ID_VOLUME,.fs=1,.disk_sectors=200,.vbr_digest=4}}, got;
 struct ub_store_state_dom d[UB_STORE_D_MAX];
 ub_store_state_hdr_put(b,&h);
 CHECK(!ub_store_state_get(b,64,&got,d) && ub_ufs_media_same(&got.volume,&h.volume));
 for (int n=0;n<64;n++) CHECK(ub_store_state_get(b,(uint16_t)n,&got,d));
 b[28]=3; CHECK(ub_store_state_get(b,64,&got,d)); b[28]=0;
 b[8]=0; CHECK(ub_store_state_get(b,64,&got,d)); b[8]=1;
 b[44]=0; CHECK(ub_store_state_get(b,64,&got,d)); b[44]=4;
 b[12]=UB_STORE_M_READABLE; CHECK(ub_store_state_get(b,64,&got,d));
}
static void ordered_hold(void) {
 FILE *file=tmpfile(); CHECK(file);
 int fd=fileno(file);
 CHECK(ub_usb_mark(fd)==UB_USB_VIRGIN && ub_usb_ready(fd));
 CHECK(!ub_usb_pending(fd,1) && ub_usb_mark(fd)==UB_USB_PENDING && !ub_usb_ready(fd));
 CHECK(!ub_usb_failed(fd) && !ub_usb_pending(fd,0) && ub_usb_mark(fd)==UB_USB_FAILED);
 CHECK(!ub_usb_ready(fd) && !ub_usb_clear(fd));
 CHECK(!ftruncate(fd,1) && ub_usb_mark(fd)==UB_USB_ERROR);
 CHECK(!fclose(file));
}
/* Exercise the actual transfer loop with deterministic short returns.
 * All descriptors and transfer buffers here are synthetic. */
#include <sys/syscall.h>
#include <stdarg.h>
#include <sys/stat.h>
#include "platform/os/linux44.h"
#include "platform/store/writer.h"
static struct ub_block_io io;
struct ub_block_io *ub_writer_io(void) { return &io; }
static int kind(int fd,struct ub_kstat64 *st) { st->mode=fd ? S_IFBLK : S_IFREG; return 0; }
static int short_io;
static long simulate(long call,int fd,...) {
 va_list args;
 (void)fd;
 if (call==SYS_fsync) return short_io ? -1 : 0;
 va_start(args,fd);
 void *data=call==SYS_read ? va_arg(args,void *) : (void *)va_arg(args,const void *);
 size_t count=va_arg(args,size_t);
 va_end(args);
 if (call==SYS_read) memset(data,0x22,count-short_io);
 return (long)count-short_io;
}
#define syscall simulate
#define ub_k_fstat kind
#define read fake_read
#define write fake_write
#define fsync fake_fsync
#include "platform/store/block_io.c"
#undef read
#undef write
#undef fsync
#undef ub_k_fstat
#undef syscall
static void complete_transfer(void) {
 static unsigned char b[131073];
 memset(b,0x11,sizeof b);
 short_io=1;
 CHECK(UB_TRANSFER(fake_read(1,b,131072))==(int)0xffffd7bdu && io.failed);
 for (unsigned i=0;i<131072;i++) if (b[i]!=0x11) { CHECK(0); break; }
 CHECK(UB_TRANSFER(fake_write(1,b,8))<0 && io.failed);
 CHECK(UB_TRANSFER(fake_fsync(1))<0 && io.failed);
 CHECK(UB_TRANSFER(fake_read(0,b,8))==7 && !io.failed && b[6]==0x22 && b[7]==0x11);
 CHECK(UB_TRANSFER(fake_write(0,b,8))==7 && !io.failed);
 short_io=0;
 CHECK(UB_TRANSFER(fake_read(1,b,sizeof b))==(int)sizeof b && b[131072]==0x22 && !io.failed);
 int closed=0;
 CHECK(UB_ACQUIRE((io.failed=1,0),++closed)<0 && closed==1);
 CHECK(UB_ACQUIRE(-1,++closed)<0 && closed==1);
}
int main(void) {
 UB_CASE(0,pin_state); UB_CASE(0,complete_transfer); UB_CASE(0,fragmented); UB_CASE(0,zero_eoc); UB_CASE(0,names); UB_CASE(0,ordered_hold);
 failures+=ub_case_finish();
 printf("store_writer_test %s (%d failures)\n", failures?"FAILED":"passed",failures);
 return !!failures;
}
