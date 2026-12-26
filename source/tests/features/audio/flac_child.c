#define _GNU_SOURCE
#include <sys/resource.h>
static int mismatch;
static int read_limits(int id,struct rlimit *r) {
 int rc=getrlimit(id,r);
 if (!rc && mismatch) {
  if (mismatch==1) r->rlim_cur++;
  else r->rlim_max++;
 }
 return rc;
}
#define getrlimit read_limits
/* Packets the child hands its decoder, in memory the test shares with
 * every forked child: the decoding a seek costs. */
#include <libavcodec/avcodec.h>
uint64_t *ub_test_packets;
static int counted_send(AVCodecContext *c,const AVPacket *p) {
 if (ub_test_packets && p) __atomic_add_fetch(ub_test_packets,1,__ATOMIC_RELAXED);
 return avcodec_send_packet(c,p);
}
#define avcodec_send_packet counted_send
#include "features/audio/decoder/decoder.c"
#undef avcodec_send_packet
#undef getrlimit

int test_limits(void) {
 struct rlimit r;
 if (getrlimit(RLIMIT_FSIZE,&r) || r.rlim_cur!=r.rlim_max) return 0;
 int good=!limit(RLIMIT_FSIZE,r.rlim_max);
 for (mismatch=1;mismatch<=2;mismatch++) good &= !!limit(RLIMIT_FSIZE,r.rlim_max);
 mismatch=0;
 return good;
}
/* Isolate real codec/transport tests from the device-only credential switch. */
int test_source(int fd) {
 struct decoder *d=calloc(1,sizeof *d);
 if (!d) return 1;
 d->bus.fd=fd;
 int rc=serve(d);
 dispose(d);
 return !rc;
}
int test_dts_level(const uint8_t *p,int n) { return dialogue(AV_CODEC_ID_DTS,p,n,8); }
int test_setup_fails(int fd) {
 if (dup2(fd,1)!=1) return 91;
 char *a[]={"test","--audio-flac","0","0",NULL};
 return ub_flac_command(4,a);
}
