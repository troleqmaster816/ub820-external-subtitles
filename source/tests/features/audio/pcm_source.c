/* Run the real child codec on an inherited bus socket. The ALAC test bypasses
 * MP4 demuxing and supplies the original cookie and one packet at a time. */
#define _GNU_SOURCE
#include <libavcodec/avcodec.h>
#include <sys/mman.h>
/* Packets handed to the decoder, counted in the file UB820_PACKETS names:
 * the decoding one seek costs. */
static uint64_t *packets;
static int counted_send(AVCodecContext *c,const AVPacket *p) {
 if (packets && p) ++*packets;
 return avcodec_send_packet(c,p);
}
#define avcodec_send_packet counted_send
#include "features/audio/decoder/decoder.c"
static int alac(void) {
 uint32_t len;
 struct decoder *d=calloc(1,sizeof *d);
 AVCodecParameters *par=avcodec_parameters_alloc();
 AVFrame *f=av_frame_alloc();
 AVPacket *pkt=av_packet_alloc();
 if (!d || !par || !pkt || !f) return 1;
 par->codec_id=AV_CODEC_ID_ALAC;
 par->codec_type=AVMEDIA_TYPE_AUDIO;
 par->extradata_size=36;
 par->extradata=av_mallocz(36+AV_INPUT_BUFFER_PADDING_SIZE);
 if (!par->extradata || fread(par->extradata,1,36,stdin)!=36 ||
     !open_codec(d,par,(AVRational){1,44100})) return 2;
 avcodec_parameters_free(&par);
 AVCodecContext *ctx=d->codec;
 while (fread(&len,4,1,stdin)==1) {
  if (!len || len>65536 || av_new_packet(pkt,len)<0 || fread(pkt->data,1,len,stdin)!=len ||
      avcodec_send_packet(ctx,pkt)<0 || avcodec_receive_frame(ctx,f)<0 ||
      f->format!=AV_SAMPLE_FMT_S16P || f->ch_layout.nb_channels!=2) return 3;
  if (!d->swr && (!configure(d,f) || d->channels!=2 || d->hz!=44100 || d->rate!=48000)) return 4;
  for (int i=0;i<f->nb_samples;i++) for (int ch=0;ch<2;ch++) fwrite(f->data[ch]+2*i,1,2,stdout);
  av_packet_unref(pkt);
 }
 av_packet_free(&pkt); av_frame_free(&f); dispose(d);
 return ferror(stdin)||ferror(stdout);
}
int main(int argc,char **argv) {
 if (argc!=2) return 2;
#if !defined(__SANITIZE_ADDRESS__) && !defined(__arm__)
 /* Native package preflight. ASan's shadow and the QEMU host have
  * their own virtual mappings outside a native child's address space. */
 if (limit(RLIMIT_AS,64u<<20)) return 71;
#endif
 const char *count=getenv("UB820_PACKETS");
 if (count) {
  int fd=open(count,O_RDWR);
  packets=fd<0 ? MAP_FAILED : mmap(NULL,sizeof *packets,PROT_READ|PROT_WRITE,MAP_SHARED,fd,0);
  if (packets==MAP_FAILED) return 73;
  close(fd);
 }
 if (!strcmp(argv[1],"alac")) return alac();
 if (!strcmp(argv[1],"level")) {   /* a TrueHD (1) or DTS (0) packet's dialogue level in dB down */
  int32_t arg[2];
  static uint8_t p[1<<16];
  if (fread(arg,4,2,stdin)!=2) return 1;
  int n=(int)fread(p,1,sizeof p,stdin);
  printf("%d\n",dialogue(arg[0] ? AV_CODEC_ID_TRUEHD : AV_CODEC_ID_DTS,p,n,arg[1]));
  return 0;
 }
 struct decoder *d=calloc(1,sizeof *d);
 d->bus.fd=atoi(argv[1]);
 int result=serve(d);
 dispose(d);
 return result?0:72;
}
