/* One re-executed process, one inherited bus connection, no file descriptors for media. */
#define _GNU_SOURCE
#include "platform/bus/audio_stream.h"
#include "platform/os/sys.h"
#include "platform/store/jail.h"
#include <libswresample/swresample.h>
#include "lib/sonic/sonic.h"
#include <libavutil/opt.h>
#include <libavutil/sha.h>
#include "platform/bus/audio.h"
#include "features/audio/format/frame.h"
#include "features/audio/format/wav.h"
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libavutil/log.h>
#include <dirent.h>
#include <grp.h>
#include <linux/capability.h>
#include <signal.h>
#include <stdlib.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/syscall.h>

#ifdef __arm__
/* Static glibc's sleep uses time64. Use the same Linux 4.4 path as engage. */
int __wrap_av_usleep(unsigned us) {
 struct ub_ktime32 t={(int)(us/1000000u),(int)((us%1000000u)*1000u)};
 while (ub_k_nanosleep(&t,&t)) if (errno!=EINTR) return -1;
 return 0;
}
#endif
static int limit(int resource,rlim_t n) {
 struct rlimit r={n,n};
 return setrlimit(resource,&r) || getrlimit(resource,&r) || r.rlim_cur!=n || r.rlim_max!=n;
}

pid_t ub_flac_start(int fd,uint32_t peer) {
 pid_t owner=getpid(),pid=fork();
 if (!pid) {
  char parent[24],bdv[24];
  snprintf(parent,sizeof parent,"%u",(unsigned)owner);
  snprintf(bdv,sizeof bdv,"%u",peer);
  char *args[]={"engage","--audio-flac",parent,bdv,NULL},*env[]={NULL};
  if (setsid()<0 || dup2(fd,1)!=1 || fcntl(1,F_SETFD,0) || ub_child_sanitize(2) ||
      limit(RLIMIT_STACK,1u<<20)) _exit(71);
  execve("/proc/self/exe",args,env);
  _exit(71);
 }
 close(fd);
 return pid;
}

static int only_stdio(void) {
 DIR *d=opendir("/proc/self/fd");
 if (!d) return 0;
 struct dirent *e;
 int ok=1;
 errno=0;
 while ((e=readdir(d))) {
  if (*e->d_name=='.') continue;
  int fd=atoi(e->d_name);
  if (fd>2 && fd!=dirfd(d)) ok=0;
 }
 if (errno) ok=0;
 return !closedir(d) && ok;
}

static int confine(pid_t parent,pid_t bdv) {
 enum { UID=65531 };
 struct stat j,root;
 struct ucred peer;
 socklen_t len=sizeof peer;
 int type,flags=fcntl(1,F_GETFL);
 if (parent<=1 || bdv<=1 || getppid()!=parent || prctl(PR_SET_PDEATHSIG,SIGKILL) ||
     !only_stdio() || getsockopt(1,SOL_SOCKET,SO_PEERCRED,&peer,&len) || len!=sizeof peer ||
     peer.pid!=bdv || peer.uid || flags<0) return 0;
 len=sizeof type;
 if (getsockopt(1,SOL_SOCKET,SO_TYPE,&type,&len) || len!=sizeof type || type!=SOCK_SEQPACKET ||
     close(0) || close(2) || fcntl(1,F_SETFL,flags&~O_NONBLOCK) || fcntl(1,F_GETFL)!=(flags&~O_NONBLOCK) ||
     prctl(PR_SET_DUMPABLE,0) || limit(RLIMIT_STACK,1u<<20) || limit(RLIMIT_AS,64u<<20) ||
     limit(RLIMIT_CORE,0) || limit(RLIMIT_FSIZE,0) || limit(RLIMIT_MSGQUEUE,0) ||
     limit(RLIMIT_NPROC,0) || limit(RLIMIT_MEMLOCK,0) || limit(RLIMIT_RTPRIO,0)) return 0;
 if (ub_child_prepare_jail() || lstat(UB_CHILD_JAIL,&j) || !S_ISDIR(j.st_mode) || j.st_uid || (j.st_mode&0777)!=0500 ||
     ub_child_enter_jail(chroot,chdir) || stat(".",&root) ||
     root.st_dev!=j.st_dev || root.st_ino!=j.st_ino) return 0;
 uid_t a,b,c;
 gid_t x,y,z;
 struct __user_cap_header_struct h={_LINUX_CAPABILITY_VERSION_3,0};
 struct __user_cap_data_struct caps[2];
 /* This single-threaded exec has no siblings to notify. Static glibc's
  * process-wide credential wrappers pull in a dynamic syscall dispatcher. */
#ifdef __arm__
 if (syscall(SYS_setgroups32,0,NULL) || syscall(SYS_setresgid32,UID,UID,UID) ||
     syscall(SYS_setresuid32,UID,UID,UID)) return 0;
#else
 if (setgroups(0,NULL) || setresgid(UID,UID,UID) || setresuid(UID,UID,UID)) return 0;
#endif
 if (getgroups(0,NULL)!=0 || getresgid(&x,&y,&z) || x!=UID || y!=UID || z!=UID ||
     getresuid(&a,&b,&c) || a!=UID || b!=UID || c!=UID || syscall(SYS_capget,&h,caps)) return 0;
 for (int i=0;i<2;i++) if (caps[i].effective || caps[i].permitted || caps[i].inheritable) return 0;
 int sig=0;
 /* A credential change resets the death signal and dumpability. */
 return !prctl(PR_SET_NO_NEW_PRIVS,1,0,0,0) && prctl(PR_GET_NO_NEW_PRIVS,0,0,0,0)==1 &&
        !prctl(PR_SET_DUMPABLE,0) && prctl(PR_GET_DUMPABLE)==0 &&
        !prctl(PR_SET_PDEATHSIG,SIGKILL) && !prctl(PR_GET_PDEATHSIG,&sig) && sig==SIGKILL &&
        !limit(RLIMIT_NOFILE,0) && dup(1)==-1 && errno==EMFILE && getppid()==parent;
}

struct decoder {
 struct ub_stream bus;
 uint8_t options[24];
 struct ub_ai_edit edit;
 AVFormatContext *fmt;
 AVCodecContext *codec;
 AVIOContext *io;
 AVPacket *pkt;
 AVPacket *head;   /* DTS and TrueHD: the first packet that states the track's dialogue level */
 AVFrame *frame;
 SwrContext *swr;
 int channels,stride,rate,hz,initial_hz,format,track,pending,input_channels,force_pcm;
 int fold,loud,acts;   /* the parent wants our own stereo, a TV's level; which of the two (1, 2) act on this track */
 /* A cinema track without explicit PCM goes out as its coded packets.
  * pend: d->pkt holds the packet after the last reply. */
 int coded,pend;
 int64_t packet90,expected90;   /* pending packet and its expected time on the Matroska run */
 struct ub_ai_tracks list;
 int index[16],video,container,mkv,first,rebase,timed;
 int64_t video90,audio90,shift,limit;
 int64_t wave_samples;  /* upper bound for a PCM seek, in source frames */
 int wave_exact;         /* demuxer and WAV grammar agree on the payload */
 uint64_t layout;
 int64_t size,pos,frames,lo,hi,next,produced,origin,ready,mapped;
 double level,lift;   /* lift: how far configure() scaled a fold down so that no sum can clip; level() gives it back */
 int num,den,in_rate,out_rate;
 sonicStream tempo;
 int drained;
 /* A raw stream without timestamps: samples per packet, the parent's
  * index hint for this request, the frame number of the next packet and
  * the packets before the first decoded one (LOAS waits for its config). */
 int64_t label,hint_at,hint_frame,clock,skip,start;
 /* MPEG audio the demuxer times itself: samples per frame and packet 0's byte. A hint is one more entry of its index. */
 int unit;
 int64_t unit_at;
 /* A raw stream without timestamps: input samples of damaged packets since the last good frame (silence
  * before the next good one; at the real end nothing). */
 int64_t lost;
 int bad;   /* damaged units in a row (refused packets, frames the decoder reports or marks damaged) */
 unsigned packets;
 int closed;   /* the parent closed the lane (transmit, receive): its stop, not this child's failure */
 int hinted;   /* the last seek went to the parent's hint: the demuxer's own times are wrong until it opens anew */
 int refused;  /* the parent answered an INPUT with an error (a failed read): this child's failure exit */
 uint8_t pcm[3u<<20];
};
/* The parent (bdv) ends this child's turn by closing the lane, between calls or inside one: a newer pick revokes
 * a call in flight (hosts/bdv/audio_io.c stream_recv returns unread, then stream_close). It is the lane's only
 * other holder, so EOF, EPIPE and ECONNRESET (its close with a record of ours unread) are that close, whatever
 * the child was doing; the exit is then 0, and 72 stays this child's own failure. */
static int transmit(struct decoder *d,unsigned n) {
 ssize_t r;
 do r=send(d->bus.fd,d->bus.bytes,n,MSG_NOSIGNAL); while (r<0 && errno==EINTR);
 if (r<0 && (errno==EPIPE || errno==ECONNRESET)) d->closed=1;
 return r==(ssize_t)n;
}
static int receive(struct decoder *d) {
 errno=0;
 int n=as_receive(&d->bus);
 if (n==-2 || (n==-1 && errno==ECONNRESET)) d->closed=1;
 return n;
}
static int input(void *ctx,uint8_t *dst,int n) {
 struct decoder *d=ctx;
 struct ub_stream *s=&d->bus;
 uint8_t *b=s->bytes+24;
 if (d->pos==d->size) return AVERROR_EOF;
 if (n>AS_PART) n=AS_PART;
 if (n>d->size-d->pos) n=d->size-d->pos;
 if (n<=0 || !++s->input) return AVERROR(EIO);
 as_put(b,d->pos); ub_bus_put32(b+8,n);
 if (!transmit(d,as_pack(s,AS_INPUT,12))) return AVERROR(EIO);
 int got=receive(d);
 struct ub_bus_hdr h;
 if (got==24) { ub_bus_hdr_get(s->bytes,&h); d->refused|=h.kind==AS_INPUT+1 && h.result<0; }
 if (got!=32+n || !as_match(s,got,AS_INPUT+1) || as_u64(b)!=(uint64_t)d->pos) return AVERROR(EIO);
 memcpy(dst,b+8,n);
 d->pos+=n;
 return n;
}
static int64_t seek(void *ctx,int64_t delta,int whence) {
 struct decoder *d=ctx;
 if (whence==AVSEEK_SIZE) return d->size;
 int64_t base=whence==SEEK_SET?0:whence==SEEK_CUR?d->pos:whence==SEEK_END?d->size:-1;
 if (base<0 || delta < -base || delta>d->size-base) return AVERROR(EINVAL);
 return d->pos=base+delta;
}

static int reset_tempo(struct decoder *d) {
 if (d->tempo) sonicDestroyStream(d->tempo);
 d->tempo=NULL; d->drained=0;
 if (d->edit.v[6] && d->num!=d->den) {
  d->tempo=sonicCreateStream(d->rate,d->channels);
  if (!d->tempo) return 0;
  d->tempo->speed=(double)d->num/d->den;
 }
 return 1;
}
/* How far the track's own dialogue level lowers it, in dB. The player's decoders apply it on every output, with
 * dynamic range control off too, so a disc's track is that much quieter than its samples (stock 1.82 and 1.85: TrueHD
 * AVCore 0x871a34 and 0x8712ae, 0 counts as 31; DTS 0x7c9262). FFmpeg reads both levels and applies neither. An AC-3 or
 * E-AC-3 track it lowers itself (target_level). */
static int dialogue(enum AVCodecID id,const uint8_t *p,int n,int channels) {
 if (id==AV_CODEC_ID_TRUEHD) {
  /* the major sync's channel meaning (64 bits): one level per presentation, 8, 6 and 2 channels */
  uint64_t v=0;
  if (n<30) return 0;
  for (int i=22;i<30;i++) v=v<<8|p[i];
  int level=channels>6 ? v>>14&31 : channels>2 ? v>>30&31 : v>>41&63;
  return level && level<31 ? 31-level : 0;
 }
 if (id==AV_CODEC_ID_AC3 || id==AV_CODEC_ID_EAC3) {   /* five bits behind the channel mode, its mix levels and the LFE bit */
  int sw=n && p[0]==0x77;
  if (n<10 || p[sw]!=0x0b || p[1^sw]!=0x77) return 0;
  int m=p[6^sw]>>5, at=p[5^sw]>>3>10 ? 45 : 52+2*((m&1) && m!=1)+2*!!(m&4)+2*(m==2);
  int level=(p[(at/8)^sw]<<8|p[(at/8+1)^sw])>>(11-at%8)&31;
  return level ? 31-level : 0;
 }
 struct ub_aud_xll x;
 if (id!=AV_CODEC_ID_DTS || n<16 || memcmp(p,"\x7f\xfe\x80\x01",4)) return 0;
 int core=((p[5]&3)<<12|p[6]<<4|p[7]>>4)+1;
 core=(core+3)&~3;
 if (n>=core+9 && !memcmp(p+core,"\x64\x58\x20\x25",4) && n>=core+1+((p[core+5]<<3|p[core+6]>>5)&255) &&
     ub_exss(p,p+core,&x) && x.dialogue!=UB_EXSS_NO_LEVEL) return x.dialogue;
 int at=p[4]&2 ? 14 : 12, version=p[at-1]>>3&15;
 return version==7 ? p[at]&15 : version==6 ? 16+(p[at]&15) : 0;
}
static int32_t sample24(const uint8_t *p);
/* level() will apply the new divisor to every unfinished sample. Give those
 * samples the same headroom, including what the tempo stage still holds. */
static void rebase(struct decoder *d,double lift) {
 double ratio=d->lift/lift;
 for (int64_t i=FFMAX(d->ready,d->lo);i<d->hi;i++) {
  uint8_t *p=d->pcm+(i-d->lo)*d->stride;
  for (int j=0;j<d->channels;j++,p+=3) {
   int32_t v=lrint(sample24(p)*ratio);
   p[0]=v; p[1]=v>>8; p[2]=v>>16;
  }
 }
 sonicStream s=d->tempo;
 if (s) {
  for (int i=0;i<s->numInputSamples*d->channels;i++) s->inputBuffer[i]*=ratio;
  for (int i=0;i<s->numOutputSamples*d->channels;i++) s->outputBuffer[i]*=ratio;
 }
 d->level/=ratio;
}
static AVChannelLayout input_layout(const AVFrame *f) {
 AVChannelLayout in=f->ch_layout;
 if (in.order==AV_CHANNEL_ORDER_UNSPEC && in.nb_channels<=2) av_channel_layout_default(&in,in.nb_channels);
 return in;
}
/* All channel placement is by speaker. Output order is the WAV order
 * expected by the common LPCM packer, with missing speakers zeroed. */
static int configure(struct decoder *d,const AVFrame *f) {
 AVChannelLayout in=input_layout(f);
 if (in.nb_channels<1 || in.nb_channels>8 || f->sample_rate<8000 || f->sample_rate>192000) return 0;
 if (in.order!=AV_CHANNEL_ORDER_NATIVE || !av_channel_layout_check(&in)) return 0;
 uint64_t mask=in.u.mask, side=AV_CH_SIDE_LEFT|AV_CH_SIDE_RIGHT, back=AV_CH_BACK_LEFT|AV_CH_BACK_RIGHT;
 if ((mask & ~(AV_CH_LAYOUT_7POINT1|AV_CH_BACK_CENTER)) ||
     ((mask&side) && (mask&side)!=side) || ((mask&back) && (mask&back)!=back) ||
     ((mask&~AV_CH_LOW_FREQUENCY)!=AV_CH_LAYOUT_MONO && (mask&AV_CH_LAYOUT_STEREO)!=AV_CH_LAYOUT_STEREO) ||
     ((mask&AV_CH_BACK_CENTER) && (mask&side) && (mask&back))) return 0;
 unsigned ch=mask==AV_CH_LAYOUT_MONO?1:mask==AV_CH_LAYOUT_STEREO?2:
             !!(mask&side)+!!(mask&back)+!!(mask&AV_CH_BACK_CENTER)>1 ? 8 : 6;
 int rate=f->sample_rate<=48000?48000:ch==2 && f->sample_rate>=176400?192000:96000;
 AVChannelLayout out;
 int fixed=d->swr!=NULL;
 if (fixed) { ch=d->channels; rate=d->rate; }
 else if ((d->acts=ch>2) && d->fold) ch=2;
 av_channel_layout_default(&out,ch);
 enum AVCodecID id=d->codec->codec_id;
 int down=d->head ? dialogue(id,d->head->data,d->head->size,in.nb_channels) : 0, done=id==AV_CODEC_ID_AC3 || id==AV_CODEC_ID_EAC3 ? down : 0, less=0;
 if (down && (done || id==AV_CODEC_ID_TRUEHD)) d->acts|=2;
 /* A TV plays Dolby 8 dB above the player's own level (EBU Tech 3344, 6.2 and 6.5): lowered that much less, never raised. */
 if (d->loud && d->acts&2) less=FFMIN(down,8);
 double matrix[8][8]={{0}}, sum=0;
 for (int i=0;i<in.nb_channels;i++) {
  enum AVChannel speaker=av_channel_layout_channel_from_index(&in,i);
  if (ch==1 ? mask!=AV_CH_LAYOUT_MONO : ch==2 && mask!=AV_CH_LAYOUT_STEREO) {   /* L + 0.707 (C + left surrounds), no LFE, the back centre at half to each side */
   uint64_t bit=UINT64_C(1)<<speaker;
   double g=bit&AV_CH_LAYOUT_STEREO ? 1 : bit&AV_CH_LOW_FREQUENCY ? 0 : bit&AV_CH_BACK_CENTER ? .5 : 0.7071067811865476;
   matrix[0][i]=bit&(AV_CH_FRONT_RIGHT|AV_CH_SIDE_RIGHT|AV_CH_BACK_RIGHT) ? 0 : g;
   matrix[1][i]=bit&(AV_CH_FRONT_LEFT|AV_CH_SIDE_LEFT|AV_CH_BACK_LEFT) ? 0 : g;
   if (ch==1) matrix[0][i]=(matrix[0][i]+matrix[1][i])*.5;
   continue;
  }
  if (speaker==AV_CHAN_BACK_CENTER) {
   unsigned pair=ch==8 && !(mask&(side|back)) ? 6 : 4;
   matrix[pair][i]=matrix[pair+1][i]=0.7071067811865476;
   continue;
  }
  if (ch==6 && (mask&side) && (speaker==AV_CHAN_SIDE_LEFT || speaker==AV_CHAN_SIDE_RIGHT))
   speaker=speaker==AV_CHAN_SIDE_LEFT?AV_CHAN_BACK_LEFT:AV_CHAN_BACK_RIGHT;
  if (ch==8 && !(mask&side) && (speaker==AV_CHAN_BACK_LEFT || speaker==AV_CHAN_BACK_RIGHT))
   speaker=speaker==AV_CHAN_BACK_LEFT?AV_CHAN_SIDE_LEFT:AV_CHAN_SIDE_RIGHT;
  int slot=av_channel_layout_index_from_channel(&out,speaker);
  if (slot<0) return 0;
  matrix[slot][i]=1;
 }
 for (unsigned j=0;j<ch;j++) {
  double row=0;
  for (int i=0;i<in.nb_channels;i++) row+=matrix[j][i];
  sum=FFMAX(sum,row);
 }
 double lift=FFMAX(sum*pow(10,(less-down)/20.),1);
 if (!fixed) { d->lift=lift; d->initial_hz=f->sample_rate; }
 else if (lift>d->lift) { rebase(d,lift); d->lift=lift; }
 for (int i=0;i<64;i++) matrix[i/8][i%8]*=pow(10,(less+done-down)/20.)/d->lift;
 d->channels=ch; d->rate=rate; d->stride=3*ch; d->hz=f->sample_rate;
 d->format=f->format; d->layout=mask; d->input_channels=in.nb_channels;
 ub_ai_ratio(&d->edit,&d->num,&d->den);
 d->in_rate=d->hz*d->num; d->out_rate=rate*d->den;
 if (!fixed && !reset_tempo(d)) return 0;
 swr_free(&d->swr);
 return swr_alloc_set_opts2(&d->swr,&out,d->tempo?AV_SAMPLE_FMT_FLT:AV_SAMPLE_FMT_S32,
        d->tempo?rate:d->out_rate,&in,f->format,d->tempo?d->hz:d->in_rate,0,NULL)>=0 &&
        swr_set_matrix(d->swr,&matrix[0][0],8)>=0 && swr_init(d->swr)>=0;
}

/* The selected track's next packet in d->pkt: 1, 0 at the end of the readable data (a damaged container tail
 * ends there), -1 when reading failed (avio's own error) or on encryption. */
static int next_packet(struct decoder *d) {
 int rc;
 do {
  av_packet_unref(d->pkt);
  rc=av_read_frame(d->fmt,d->pkt);
 } while (rc>=0 && d->pkt->stream_index!=d->track);
 if (rc<0) return (rc==AVERROR_EOF || rc==AVERROR_INVALIDDATA) && d->io->error>=0 ? 0 : -1;
 enum AVCodecID id=d->fmt->streams[d->track]->codecpar->codec_id;
 const uint8_t *p=d->pkt->data;
 if (!d->unit && !d->container && d->pkt->size>=4 && (id==AV_CODEC_ID_MP3 || id==AV_CODEC_ID_MP2)) {
  d->unit=(p[1]&6)==2 && (p[1]&0x18)!=0x18 ? 576 : 1152;
  d->unit_at=d->pkt->pos;
 }
 if (!d->head) {
  if (id==AV_CODEC_ID_DTS || id==AV_CODEC_ID_AC3 || id==AV_CODEC_ID_EAC3 || (id==AV_CODEC_ID_TRUEHD && d->pkt->size>=30 && !memcmp(p+4,"\xf8\x72\x6f\xba",4) &&
                              !memcmp(p+12,"\xb7\x52",2))) {
   if (!(d->head=av_packet_clone(d->pkt))) return -1;
  }
 }
 return av_packet_get_side_data(d->pkt,AV_PKT_DATA_ENCRYPTION_INFO,NULL) ? -1 : 1;
}
/* Return only frames after codec priming and trailing packet padding.
 * EOF is real only after draining both the decoder and resampler. */
/* A decoder error after the first sound, while reading worked, is damage: silence of its length (a timed stream's
 * next timestamp says it, an untimed raw stream counts one frame), as the native route conceals it. A failed read
 * is never damage: the next read reports it (next_packet). */
static int conceal(struct decoder *d,int rc) {
 if (rc==AVERROR(ENOMEM) || !d->swr) return 0;
 if (!d->timed) d->lost+=d->first;
 d->bad++;
 return 1;
}
static int next_frame(struct decoder *d) {
 for (;;) {
  if (d->bad>=256) return 0;   /* damage without end: the readable data ends here */
  int rc=avcodec_receive_frame(d->codec,d->frame);
  if (rc==AVERROR_EOF) return 0;
  if (rc>=0) return 1;
  /* a damaged frame inside a packet of several (a quiet raw FLAC) is reported here, not at the send */
  if (rc!=AVERROR(EAGAIN)) { if (conceal(d,rc)) continue; return -1; }
  int got=next_packet(d);
  if (got<0) return -1;
  if (got) d->packets++;
  if (got && d->clock>=0)
   d->pkt->pts=av_rescale_q((d->clock++-d->skip)*d->label,(AVRational){1,d->hz},d->fmt->streams[d->track]->time_base);
  rc=avcodec_send_packet(d->codec,got?d->pkt:NULL);
  av_packet_unref(d->pkt);
  if (rc<0 && got && conceal(d,rc)) continue;
  if (rc<0) return -1;
 }
}
static void close_media(struct decoder *d) {
 if (d->tempo) sonicDestroyStream(d->tempo);
 d->tempo=NULL;
 swr_free(&d->swr);
 av_packet_free(&d->head);
 avcodec_free_context(&d->codec);
 avformat_close_input(&d->fmt);
 if (d->io) av_freep(&d->io->buffer);
 avio_context_free(&d->io);
}
static int open_codec(struct decoder *d,const AVCodecParameters *p,AVRational clock) {
 const AVCodec *codec=avcodec_find_decoder(p->codec_id);
 if (!codec || !(d->codec=avcodec_alloc_context3(codec)) ||
     avcodec_parameters_to_context(d->codec,p)<0) return 0;
 d->codec->thread_count=1;
 d->codec->pkt_timebase=clock;
 d->codec->err_recognition=AV_EF_CRCCHECK;
 if (p->codec_id==AV_CODEC_ID_AC3 || p->codec_id==AV_CODEC_ID_EAC3) {
  double scale;
  /* Seed dither from the frame, so seeking preserves every sample. */
  if (av_opt_set_int(d->codec->priv_data,"cons_noisegen",1,0)<0 ||
      av_opt_set_double(d->codec->priv_data,"drc_scale",0,0)<0 ||
      av_opt_get_double(d->codec->priv_data,"drc_scale",0,&scale)<0 || scale!=0 ||
      /* the track's own dialogue level, as stock's decoder applies it with every setting (avio_up_audio_set_drc
       * 0x288b2028 never leaves it off, 1.82; same decoder in 1.85) */
      av_opt_set_int(d->codec->priv_data,"target_level",-31,0)<0) return 0;
 }
 return avcodec_open2(d->codec,codec,NULL)>=0;
}
/* Read the same extent as the native WAV route. A short file has no
 * authoritative declared size. The demuxer's data start still bounds
 * seeks by the bytes actually present. */
static int wave_extent(struct decoder *d,struct ub_wav_walk *w) {
 uint8_t header[64];
 w->size=d->size;
 for (;;) {
  if (avio_seek(d->io,w->at,SEEK_SET)<0) return 0;
  int n=avio_read(d->io,header,sizeof header);
  if (n<=0 || d->refused) return 0;
  enum ub_wav_result rc=ub_wav_step(w,header,n);
  if (rc==UB_WAV_MORE) continue;
  if (rc!=UB_WAV_OK) w->pcm.data_bytes=0;
  return avio_seek(d->io,0,SEEK_SET)==0;
 }
}
/* For PCM whose header supplies no speaker names, use the home-cinema
 * order FL FR FC LFE BL BR [SL SR]. UNSPEC alone can hide a bad mask. */
static void unnamed_pcm(AVCodecParameters *p) {
 int n=p->ch_layout.nb_channels;
 if (p->ch_layout.order==AV_CHANNEL_ORDER_UNSPEC && (n==6 || n==8))
  av_channel_layout_default(&p->ch_layout,n);
}
static int open_format(struct decoder *d) {
 d->pos=0;
 d->fmt=avformat_alloc_context();
 uint8_t *buf=av_malloc(8192);
 if (!buf || !d->fmt) { av_free(buf); return 0; }
 d->io=avio_alloc_context(buf,8192,0,d,input,NULL,seek);
 if (!d->io) { av_free(buf); return 0; }
 d->fmt->pb=d->io;
 d->fmt->flags|=AVFMT_FLAG_CUSTOM_IO;
 d->fmt->max_streams=128;
 /* A raw stream starts at the parent's first frame, for the probe (a cut first frame keeps it from naming a DTS
  * stream) and the demuxer (leading junk can hold a false sync it would take as packet 0). */
 unsigned lead=d->start<d->size && d->start<(1u<<19) ? (unsigned)d->start : 0;
 /* FLAC imports its seek points while opening the header. MP3 uses
  * the same flag for approximate seeks, so scope it to FLAC. */
 const AVInputFormat *format=NULL;
 if (av_probe_input_buffer2(d->io,&format,NULL,d->fmt,lead,0)<0) return 0;
 if (!strcmp(format->name,"flac")) d->fmt->flags|=AVFMT_FLAG_FAST_SEEK;
 int wave=!strcmp(format->name,"wav") || !strcmp(format->name,"w64");
 struct ub_wav_walk w={0};
 if (wave && !wave_extent(d,&w)) return 0;
 d->fmt->skip_initial_bytes=d->start<d->size ? d->start : 0;
 /* Only a RIFF extent recovered exactly to physical EOF can ignore
  * the short length. Suppress the demuxer's footer walk inside its PCM. */
 int wrapped=!w.wave64 && !w.rf64_bytes && w.pcm.data_bytes>UINT32_MAX && w.pcm.data_off+w.pcm.data_bytes==w.size;
 if (wrapped) d->io->seekable=0;
 if (avformat_open_input(&d->fmt,NULL,format,NULL)<0) return 0;
 if (wrapped) d->io->seekable=AVIO_SEEKABLE_NORMAL;
 d->wave_samples=0; d->wave_exact=0;
 if (wave) {
  AVCodecParameters *p=d->fmt->streams[0]->codecpar;
  int64_t pos=avio_tell(d->io);
  int bytes=av_get_exact_bits_per_sample(p->codec_id)/8;
  if (!w.pcm.mask && w.pcm.channels==p->ch_layout.nb_channels && w.pcm.container_bits==8*bytes)
   unnamed_pcm(p);
  if (bytes && p->block_align==bytes*p->ch_layout.nb_channels && p->block_align>0 && pos>=0 && pos<d->size) {
   uint64_t len=d->size-pos;
   if (w.pcm.data_bytes && w.pcm.data_off==(uint64_t)pos && w.pcm.rate==(unsigned)p->sample_rate &&
       w.pcm.channels==p->ch_layout.nb_channels && w.pcm.container_bits==8*bytes &&
       (w.wave64 || w.rf64_bytes || w.pcm.data_bytes<=UINT32_MAX || wrapped)) {
    if (wrapped && av_opt_set_int(d->fmt->priv_data,"ignore_length",1,0)<0) return 0;
    len=w.pcm.data_bytes;
    d->wave_exact=!(len%p->block_align);
   }
   d->wave_samples=len/p->block_align;
   /* ff_pcm_read_seek uses this redundant field to compute the byte offset. */
   p->bit_rate=(int64_t)p->sample_rate*p->block_align*8;
  }
 }
 d->mkv=!strncmp(format->name,"matroska",8);
 d->container=d->mkv || !strncmp(format->name,"mov",3);
 d->timed=d->container || !strcmp(format->name,"flac") || !strcmp(format->name,"ogg");
 return 1;
}
static unsigned family(enum AVCodecID codec) {
 static const enum AVCodecID ids[]={AV_CODEC_ID_FLAC,AV_CODEC_ID_AAC,AV_CODEC_ID_AAC_LATM,
  AV_CODEC_ID_MP3,AV_CODEC_ID_MP2,AV_CODEC_ID_OPUS,AV_CODEC_ID_VORBIS,AV_CODEC_ID_ALAC,
  AV_CODEC_ID_AC3,AV_CODEC_ID_EAC3,AV_CODEC_ID_DTS,AV_CODEC_ID_TRUEHD,
  AV_CODEC_ID_PCM_S16LE,AV_CODEC_ID_PCM_S24LE,AV_CODEC_ID_PCM_S32LE,AV_CODEC_ID_PCM_F32LE};
 /* The menu has one PCM name. Keep the actual codec for conversion. */
 switch (codec) {
 case AV_CODEC_ID_PCM_U8: case AV_CODEC_ID_PCM_S16BE: return 13;
 case AV_CODEC_ID_PCM_S24BE: return 14;
 case AV_CODEC_ID_PCM_S32BE: return 15;
 case AV_CODEC_ID_PCM_F64LE: return 16;
 default: break;
 }
 for (unsigned i=0;i<sizeof ids/sizeof ids[0];i++) if (ids[i]==codec) return i+1;
 return 0;
}
static int open_media(struct decoder *d) {
 d->clock=-1; d->packets=0; d->pend=0; d->bad=0; d->hinted=0;
 if (!d->fmt && !open_format(d)) return 0;
 if ((unsigned)d->track>=d->fmt->nb_streams) return 0;
 for (unsigned i=0;i<d->fmt->nb_streams;i++)
  if (i!=(unsigned)d->track) d->fmt->streams[i]->discard=AVDISCARD_ALL;
 AVStream *st=d->fmt->streams[d->track];
 AVCodecParameters *p=st->codecpar;
 AVRational tb=st->time_base;
 int id=family(p->codec_id);
 if (!id || av_dict_get(st->metadata,"enc_key_id",NULL,0)) return 0;
 /* FFmpeg 7.1.6 leaves native Matroska PCM untagged. A_MS/ACM keeps
  * the WAVE tag even if the demuxer dropped a mismatching speaker mask. */
 if (d->mkv && !p->codec_tag && (p->codec_id==AV_CODEC_ID_PCM_S16LE || p->codec_id==AV_CODEC_ID_PCM_S24LE ||
                                 p->codec_id==AV_CODEC_ID_PCM_S32LE || p->codec_id==AV_CODEC_ID_PCM_F32LE))
  unnamed_pcm(p);
 d->coded=id>=9 && id<=12 && !d->force_pcm;
 if (d->coded) {
  /* Packet 0 is AU 0 for the worker's admission (at most its 32 KiB). */
  if (!d->container || next_packet(d)!=1 || d->pkt->size>32768) return 0;
  d->pend=1; d->packet90=0;
  d->origin=d->pkt->pts;
  d->channels=p->ch_layout.nb_channels; d->rate=p->sample_rate;
 } else {
  if (!open_codec(d,p,tb) || next_frame(d)!=1 || !configure(d,d->frame)) return 0;
  d->origin=d->frame->pts;
  d->first=d->frame->nb_samples;
  /* ADTS, LOAS and MP2 carry no timestamps: one packet is one frame of a
   * fixed length, so frame N starts at (N-skip)*label from the first sound.
   * Raw AC-3, E-AC-3, DTS and TrueHD count alike: FFmpeg reads the whole file up to a target to time them itself.
   * Without find_stream_info the MPEG audio demuxer names MP2 as MP3. */
  d->skip=d->packets-1;
  d->label=!d->container && ((d->origin==AV_NOPTS_VALUE && id>=2 && id<=5) || (id>=9 && id<=12)) &&
           tb.num>0 && tb.den>0 && ((int64_t)d->hz*tb.num<=tb.den || !((int64_t)d->first*tb.den%((int64_t)d->hz*tb.num))) ? d->first : 0;
 }
 d->pending=1;
 d->shift=0;
 d->next=d->produced=0;
 if (d->container) {
  if (d->origin==AV_NOPTS_VALUE) return 0;
  d->audio90=av_rescale_q(d->origin,st->time_base,(AVRational){1,90000});
  if (d->audio90>INT64_C(128849018880) || d->audio90< -INT64_C(128849018880)) return 0;
  if (!d->coded) d->shift=d->produced=av_rescale(d->audio90-d->video90,d->out_rate,90000LL*d->num);
  if (!d->mkv && !d->coded && st->duration>0) {
   d->limit=av_rescale_q(st->duration,st->time_base,(AVRational){1,d->hz});
   if (d->limit<=0) return 0;
  }
 }
 if (!d->coded) {
  int64_t trim=(int32_t)ub_bus_get32(d->edit.v)*(int64_t)(d->rate/1000);
  d->shift+=trim; d->produced+=trim;
  /* Only a one-to-one conversion has an exact output count before
   * drain. Keep the existing sample bound and the signed edit shift. */
  if (d->wave_exact && !d->tempo && d->wave_samples<=(INT64_C(1)<<39) && d->in_rate==d->out_rate &&
      d->shift+d->wave_samples>0) d->frames=d->shift+d->wave_samples;
 }
 return 1;
}

static int discover(struct decoder *d) {
 AVFormatContext *f=d->fmt;
 int missing=0;
 d->video=-1;
 for (unsigned i=0;i<f->nb_streams;i++) {
  AVStream *st=f->streams[i];
  if (st->disposition&AV_DISPOSITION_ATTACHED_PIC) continue;
  if (st->codecpar->codec_type==AVMEDIA_TYPE_VIDEO && d->video<0) d->video=i;
  if (st->codecpar->codec_type!=AVMEDIA_TYPE_AUDIO) continue;
  if (d->list.n==16) return -1;
  d->index[d->list.n++]=i;
 }
 if (!d->list.n) return 0;
 if (d->list.n==1 && d->video<0 && !d->container) { d->track=d->index[0]; return 1; }
 /* Fingerprint the first packet of each audio stream (a container's single one
  * too) before discarding any stream. Preserve the first displayed video timestamp. */
 missing=d->list.n+(d->video>=0);
 int seen=0;
 while (missing) {
  AVPacket *pkt=d->pkt;
  if (av_read_frame(f,pkt)<0) return 0;
  if (pkt->stream_index==d->video && !seen && !(pkt->flags&AV_PKT_FLAG_DISCARD)) {
   if (pkt->pts==AV_NOPTS_VALUE) return 0;
   d->video90=av_rescale_q(pkt->pts,f->streams[d->video]->time_base,(AVRational){1,90000});
   if (d->video90< -INT64_C(128849018880) || d->video90>INT64_C(128849018880)) return 0;
   seen=1; missing--;
   f->streams[d->video]->discard=AVDISCARD_ALL;
  }
  for (int j=0;j<d->list.n;j++) {
   uint8_t *t=d->list.row[j];
   if (d->index[j]!=pkt->stream_index || ub_ai_token(t)) continue;
   AVStream *st=f->streams[d->index[j]];
   AVCodecParameters *p=st->codecpar;
   AVDictionaryEntry *lang=av_dict_get(st->metadata,"language",NULL,0), *title=av_dict_get(st->metadata,"title",NULL,0);
   t[8]=family(p->codec_id); t[9]=p->ch_layout.nb_channels;
   t[10]=(!!(st->disposition&AV_DISPOSITION_DEFAULT)) | (!!(st->disposition&AV_DISPOSITION_COMMENT)<<1) |
         (!!(st->disposition&AV_DISPOSITION_VISUAL_IMPAIRED)<<2) | (!!(st->disposition&AV_DISPOSITION_DUB)<<3);
   memcpy(t+11,lang && strlen(lang->value)==3?lang->value:"und",3);
   for (int k=11;k<=13;k++) t[k]|=32;
   if (title) {
    size_t n=strlen(title->value);
    if (!ub_ai_title((uint8_t*)title->value,n)) return 0;
    if (n>37) { n=37; while (n && (title->value[n]&192)==128) n--; }
    memcpy(t+15,title->value,n); t[14]=n;
   }
   ub_bus_put32(t+52,p->sample_rate);
   struct AVSHA *sha=av_sha_alloc();
   uint8_t digest[32];
   if (!sha) return 0;
   t[0]=j;
   av_sha_init(sha,256); av_sha_update(sha,t,56); av_sha_update(sha,pkt->data,pkt->size);
   av_sha_final(sha,digest); av_free(sha); memcpy(t,digest,8);
   if (!ub_ai_token(t)) return 0;
   missing--;
  }
  av_packet_unref(pkt);
 }
 if (!ub_ai_tracks_valid(&d->list)) return 0;
 d->track=d->index[0];
 close_media(d);
 return 1;
}
static int probe(struct decoder *d) {
 uint8_t *b=d->bus.bytes+24;
 int64_t size=as_u64(b);
 uint64_t token=as_u64(b+12);
 memcpy(d->options,b+8,24); memcpy(d->edit.v,b+20,12);
 memcpy(d->edit.map,b+36,2+8u*b[37]);
 d->edit.v[7]&=~6;   /* the parent's two bits beside the choice of PCM */
 if (!ub_ai_valid(d->edit.v) || !ub_ai_map_ok(&d->edit)) return 0;
 d->force_pcm=b[27]&1; d->fold=b[27]&2; d->loud=b[27]&4;
 if (size<=0 || d->codec) return 0;
 if (!d->size) {
  d->size=size;
  d->start=ub_bus_get32(b+32);
  if (!(d->pkt=av_packet_alloc()) || !(d->frame=av_frame_alloc()) ||
      !open_format(d)) return 0;
  int found=discover(d);
  if (!found) return 0;
  if (found<0) {
   unsigned n=as_pack(&d->bus,AS_PROBE+1,0);
   ub_bus_put32(d->bus.bytes+16,(uint32_t)-E2BIG);
   transmit(d,n);
   return 0;
  }
 } else {
  if (!token) return 0;
  /* the track opens as new: the demuxer stands behind the coded answer's packet 0 */
  av_packet_unref(d->pkt);
  close_media(d);
 }
 if (token) {
  if (size!=d->size) return 0;
  int i=0;
  while (i<d->list.n && ub_ai_token(d->list.row[i])!=token) i++;
  if (i==d->list.n) return 0;
  d->track=d->index[i];
 }
 if (d->list.n>1 && !token) {
  unsigned n=d->list.n*56;
  memcpy(b,&d->list,n+1);
  as_put(b+1+n,INT64_MIN); as_put(b+9+n,d->video<0?INT64_MIN:d->video90);
  ub_bus_put16(b+17+n,0);
  return transmit(d,as_pack(&d->bus,AS_PROBE+1,19+n));
 }
 if (!open_media(d)) return 0;
 unsigned au=d->coded?(unsigned)d->pkt->size:0;
 memset(b,0,75);
 b[0]=1; as_put(b+1,token?token:ub_ai_token(d->list.row[0])); b[9]=family(d->fmt->streams[d->track]->codecpar->codec_id);
 b[10]=d->channels; ub_bus_put32(b+53,d->rate);
 b[11]=d->coded?0:d->acts; b[12]=d->coded?d->channels:d->input_channels;
 int label=d->label?(int)d->label:d->origin!=AV_NOPTS_VALUE?d->unit:0;
 ub_bus_put32(b+16,label); ub_bus_put32(b+20,label?d->hz:0);
 if (label && d->unit && d->unit_at>0) ub_bus_put32(b+24,(uint32_t)d->unit_at);
 as_put(b+57,d->audio90); as_put(b+65,d->video<0?INT64_MIN:d->video90);
 ub_bus_put16(b+73,au);
 if (au) memcpy(b+75,d->pkt->data,au);
 unsigned k=token && d->list.n>1 ? d->list.n : 0;   /* a recall's answer also carries the file's list */
 if (k) memcpy(b+75+au,&d->list,1+56*k);
 return transmit(d,as_pack(&d->bus,AS_PROBE+1,75+au+(k?1+56*k:0)));
}

/* READ_CODED: whole packets of the track from the first one at or after
 * lo (TrueHD: a major sync) while they start before hi and fit room, in
 * parts with the first packet's time (90 kHz after packet 0). Matroska
 * Dolby and DTS runs state each packet length after the last part's data.
 * The packet after a reply stays pending across requests. */
static int coded_next(struct decoder *d,unsigned step) {
 int got=next_packet(d);
 if (got<=0) return got;
 int64_t t=d->pkt->pts==AV_NOPTS_VALUE ? INT64_MIN :
           av_rescale_q(d->pkt->pts,d->fmt->streams[d->track]->time_base,(AVRational){1,90000});
 if (t<d->audio90-INT64_C(128849018880) || t>d->audio90+INT64_C(128849018880)) {
  d->packet90=INT64_MIN;
  return step ? -1 : 1;
 }
 d->packet90=t-d->audio90;
 return d->packet90>INT64_C(128849018880) ? -1 : 1;
}
static int part(struct decoder *d,uint32_t at,int64_t t,unsigned flags,unsigned n,unsigned count) {
 uint8_t *b=d->bus.bytes+24;
 ub_bus_put32(b,at); as_put(b+4,t); b[12]=flags;
 b[13]=count; ub_bus_put16(b+14,n);
 memcpy(b+AS_CODED_HEADER,d->pcm,n);
 memcpy(b+AS_CODED_HEADER+n,d->pcm+AS_PART,2*count);
 return transmit(d,as_pack(&d->bus,AS_CODED+1,AS_CODED_HEADER+n+2*count));
}
/* The stream a seek to ts (the track's own timestamp) goes through: a film's video cues, unless the demuxer has
 * read an audio entry within ten seconds before ts that lies no further back in the file than the nearest video
 * cue (a film whose cues stop early would be scanned from its last cue on every seek). An index it has not read
 * yet never counts. */
static int seek_stream(struct decoder *d,int64_t ts) {
 AVStream *st=d->fmt->streams[d->track];
 int cue=d->mkv && d->video>=0?d->video:d->track;
 int near=cue!=d->track?av_index_search_timestamp(st,ts,AVSEEK_FLAG_BACKWARD):-1;
 const AVIndexEntry *e=near>=0?avformat_index_get_entry(st,near):NULL;
 if (e && e->timestamp<=ts && (uint64_t)ts-(uint64_t)e->timestamp<=(uint64_t)av_rescale_q(10,(AVRational){1,1},st->time_base)) {
  AVStream *v=d->fmt->streams[cue];
  int vi=av_index_search_timestamp(v,av_rescale_q(ts,st->time_base,v->time_base),AVSEEK_FLAG_BACKWARD);
  const AVIndexEntry *c=vi>=0?avformat_index_get_entry(v,vi):NULL;
  if (!c || e->pos>=c->pos) cue=d->track;
 }
 return cue;
}
static int coded(struct decoder *d) {
 uint8_t *b=d->bus.bytes+24;
 int64_t lo=as_u64(b),hi=as_u64(b+8),first=INT64_MIN,t=d->pend?d->packet90:INT64_MIN;
 uint32_t room=ub_bus_get32(b+16),sent=0,fill=0;
 int got=d->pend;
 unsigned step=d->mkv ? ub_bus_get16(b+20) : 0, cold=b[22], count=0, flags=AS_LAST, hole=0;
 int64_t near=step/2+180;   /* how far a time may lie from its slot: the nearest slot, and its block's and its lace's rounding to 1 ms */
 if (!d->coded || hi<=lo || lo<0 || hi>INT64_C(128849018880)+180000 || cold>1) return 0;
 if (step && !cold && !got) return 0;
 if ((!step || cold) && (t==INT64_MIN || t<lo-90 || t>lo+90)) {
  AVStream *st=d->fmt->streams[d->track];
  int64_t at=d->audio90+(lo>0?lo:0);
  int cue=seek_stream(d,av_rescale_q(at,(AVRational){1,90000},st->time_base)), thd=st->codecpar->codec_id==AV_CODEC_ID_TRUEHD;
  if (cue!=d->track) at-=22500;   /* a video cue may precede the first audio of its cluster */
  if (av_seek_frame(d->fmt,cue,av_rescale_q(at,(AVRational){1,90000},d->fmt->streams[cue]->time_base),
                    AVSEEK_FLAG_BACKWARD)<0) return 0;
  do got=coded_next(d,step);
  while (got>0 && (d->packet90<lo || (thd && (d->pkt->size<8 || memcmp(d->pkt->data+4,"\xf8\x72\x6f\xba",4)))));
 }
 while (got>0) {
  t=d->packet90;
  if ((sent+fill && t!=INT64_MIN && t>=hi) || (unsigned)d->pkt->size>room-sent-fill) break;
  if (step) {
   /* A recording whose clock runs fast: this frame has no slot of its own and is left out. */
   if ((count || !cold) && t<d->expected90-near && t>=d->expected90-near-step) { got=coded_next(d,step); continue; }
   /* Finish the good prefix first. On the next call a backward packet
    * fails, a forward one begins a new run at its own absolute time. */
   if (count && (t<d->expected90-near || t>d->expected90+near)) break;
   if (t< -90 || (!cold && t<d->expected90-near) || (d->pkt->flags&AV_PKT_FLAG_CORRUPT) ||
       count==AS_PACKETS || !d->pkt->size || d->pkt->size>32768) return 0;
   if (!count && !cold && t>d->expected90+near) flags|=AS_GAP;
   if (!count && ((flags&AS_GAP) || t>=hi)) hole=1, hi=t+90000;   /* look past the first block for a contradictory time */
   if (!count && (cold || (flags&AS_GAP))) d->expected90=t>0 ? (t+step/2)/step*step : 0;   /* span_ordinal's slot */
   d->expected90+=step;
   ub_bus_put16(d->pcm+AS_PART+2*count++,d->pkt->size);
  }
  if (!sent && !fill) {
   if (t==INT64_MIN) return 0;
   first=t;
  }
  for (int k=0;k<d->pkt->size;) {
   unsigned n=FFMIN((unsigned)(AS_CHUNK-fill),(unsigned)(d->pkt->size-k));
   memcpy(d->pcm+fill,d->pkt->data+k,n);
   fill+=n; k+=n;
   if (fill==AS_CHUNK) {
    if (!part(d,sent,first,0,fill,0)) return 0;
    sent+=fill; fill=0;
   }
  }
  got=coded_next(d,step);
 }
 if (got<0 || (got && !sent && !fill)) return 0;
 /* A lone timestamp spike followed by an earlier packet proves no hole. */
 if (hole && got && d->packet90<d->expected90-near-step) return 0;
 if (count) flags|=AS_TIMED;
 d->pend=got>0;
 return part(d,sent,first,flags|(got ? 0 : AS_EOF),fill,count);
}

static int grid_period(const struct decoder *d) {
 return d->in_rate/av_gcd(d->in_rate,d->out_rate);
}

/* The track opened as new, at its first frame: 1 when it is still the track the parent was told about. */
static int reopen(struct decoder *d) {
 int old=d->rate,channels=d->channels;
 close_media(d);
 return open_media(d) && old==d->rate && channels==d->channels;
}
/* Decode at least one full input period before the target so rounding
 * the restart forward to the next grid point cannot skip the target. */
static int restart(struct decoder *d,int64_t start) {
 /* The parent's hint always belongs to the first input grid. */
 if ((!d->swr || d->hz!=d->initial_hz) && !reopen(d)) return 0;
 AVStream *st=d->fmt->streams[d->track];
 /* Seeking beyond PCM data can make the demuxer scan from the old
  * position. For converted audio drain the real tail on its usual grid. */
 int64_t target=av_rescale(start-d->shift,d->in_rate,d->out_rate);
 if (d->wave_samples) target=FFMIN(target,d->wave_samples);
 int64_t anchor=target-FFMAX3(d->hz,st->codecpar->seek_preroll,grid_period(d));
 /* Keep the native seek table or demuxer's built-in index. Never
  * infer a VBR position from average bitrate. */
 AVRational sample={1,d->hz};
 int64_t origin=d->origin;
 int moved=0;
 d->clock=-1; d->lost=0; d->bad=0;
 if (anchor>0 && d->label && d->hint_frame>d->skip && d->hint_frame-d->skip<=anchor/d->label &&
     d->hint_at>0 && d->hint_at<d->size) {
  /* The parent's index names the byte of frame hint_frame. Its packets
   * carry their frame times from there, so a dropped output is counted. */
  origin=0;
  d->clock=d->hint_frame;
  moved=av_seek_frame(d->fmt,d->track,d->hint_at,AVSEEK_FLAG_BYTE)>=0;
  d->hinted=1;
 } else if (anchor>0 && origin!=AV_NOPTS_VALUE && st->time_base.num>0 && st->time_base.den>0) {
  if (d->hinted) {
   if (!reopen(d)) return 0;
   st=d->fmt->streams[d->track];
  }
  if (d->unit && d->hint_frame>0 && d->hint_at>0 && d->hint_at<d->size &&
      av_add_index_entry(st,d->hint_at,av_rescale_q(d->hint_frame*d->unit,sample,st->time_base),0,0,AVINDEX_KEYFRAME)<0) return 0;
  int64_t ts=av_rescale_q(anchor,sample,st->time_base);
  int cue=seek_stream(d,origin+ts);
  /* A video cue may precede the first audio packet in its cluster. */
  if (cue!=d->track) ts-=av_rescale_q(d->hz/4,sample,st->time_base);
  if (ts<0 || origin>INT64_MAX-ts) return 0;
  ts=av_rescale_q(origin+ts,st->time_base,d->fmt->streams[cue]->time_base);
  moved=av_seek_frame(d->fmt,cue,ts,AVSEEK_FLAG_BACKWARD)>=0;
 }
 if (moved) {
  /* The AAC flush hook retains noise and SBR history. Recreate that
   * decoder so a jump cannot inherit the previous position's state. */
  enum AVCodecID id=d->codec->codec_id;
  if ((d->container || d->label) && (id==AV_CODEC_ID_AAC || id==AV_CODEC_ID_AAC_LATM)) {
   avcodec_free_context(&d->codec);
   if (!open_codec(d,st->codecpar,st->time_base)) return 0;
  } else avcodec_flush_buffers(d->codec);
  if (swr_init(d->swr)<0 || !reset_tempo(d)) return 0;
  int first=next_frame(d);
  d->lost=0;   /* a damaged packet skipped here is in the clock already (the hint's frame numbers) */
  if (first==1 && d->frame->pts!=AV_NOPTS_VALUE && d->frame->pts>origin &&
      (origin>=0 || d->frame->pts<=INT64_MAX+origin)) {
   d->next=av_rescale_q(d->frame->pts-origin,st->time_base,sample);
   /* Restore the packet grid across Matroska's rounded timestamps.
    * The first decoded packet may be shorter because of pre-skip. */
   if (d->mkv && d->next>0 && d->next<=anchor+d->hz) {
    int unit=d->codec->codec_id==AV_CODEC_ID_FLAC?d->first:d->frame->nb_samples;
    if (unit<=0) return 0;
    int64_t aligned=d->first+av_rescale(d->next-d->first,1,unit)*unit;
    if (llabs(aligned-d->next)<=av_rescale_q(1,st->time_base,sample)+1) d->next=aligned;
   }
   if (d->next>0 && d->next<=anchor) {
    d->rebase=1;
    d->pending=1;
    return 1;
   }
  }
 }
 return reopen(d);
}

static int decode(struct decoder *d,int64_t start,int64_t end) {
 union { int32_t block[2048*8]; float samples[2048*8]; } data;
 int32_t *block=data.block;
 uint8_t *output=(uint8_t *)&data;
 while (d->hi<end) {
  if (!d->rebase && d->produced>d->hi) {
   int64_t n=FFMIN(d->produced,end)-d->hi;
   if ((d->hi-d->lo+n)*d->stride>(int64_t)sizeof d->pcm) return 0;
   memset(d->pcm+(d->hi-d->lo)*d->stride,0,n*d->stride);
   d->hi+=n;
   if (d->hi==end) break;
  }
  int n=0;
  sonicStream tempo=d->tempo;
  /* Retain two periods so a late duration can trim the exact tail.
   * Drain before reading more input, also across window boundaries. */
  if (tempo && (d->drained || tempo->numOutputSamples>tempo->maxRequired)) {
   int64_t left=d->drained?d->frames-d->produced:tempo->numOutputSamples-tempo->maxRequired;
   if (left<0 || left>tempo->numOutputSamples) return 0;
   if (!left) {
    if (d->hi==start) d->lo=d->hi=d->frames;
    return d->frames>0;
   }
   n=sonicReadFloatFromStream(tempo,data.samples,FFMIN(left,2048));
   for (int j=0;j<n*d->channels;j++) {
    double v=data.samples[j]*2147483648.;
    if (!isfinite(v)) return 0;
    block[j]=lrint(av_clipd(v,INT32_MIN,INT32_MAX));
   }
   goto emit;
  }
  int got=d->pending?d->pending:d->limit && d->next>=d->limit?0:next_frame(d);
  d->pending=0;
  AVFrame *f=d->frame;
  int skip=0;
  if (got<0) return 0;
  if (got==1) {
   if (f->nb_samples<=0) return 0;
   AVChannelLayout in=input_layout(f);
   if (f->format!=d->format || f->sample_rate!=d->hz || in.order!=AV_CHANNEL_ORDER_NATIVE || in.u.mask!=d->layout ||
       in.nb_channels!=d->input_channels) {
    /* Keep this frame pending until the old conversion has emptied. */
    d->pending=1;
    n=swr_convert(d->swr,&output,2048,NULL,0);
    if (n<0) return 0;
    if (n) goto made;
    int hz=d->hz;
    if (!configure(d,f)) { swr_free(&d->swr); return 0; }
    if (hz!=d->hz) {
     d->clock=-1;
     d->next=av_rescale(d->next,d->hz,hz);
     d->lost=av_rescale(d->lost,d->hz,hz);
     d->limit=av_rescale(d->limit,d->hz,hz);
    }
    continue;
   }
   /* A damaged frame (AC-3 repeating its last good block for a truncated one) plays as silence of its length,
    * never as the file's sound. */
   if ((f->flags&AV_FRAME_FLAG_CORRUPT) || f->decode_error_flags)
    av_samples_set_silence(f->extended_data,0,f->nb_samples,f->ch_layout.nb_channels,f->format);
   if (d->lost) { d->produced+=av_rescale(d->lost,d->out_rate,d->in_rate); d->next+=d->lost; d->lost=0; d->pending=1; continue; }
   if (!d->container && d->codec->codec_id==AV_CODEC_ID_FLAC && f->pts!=AV_NOPTS_VALUE && f->pts<d->next) return 0;
   /* Keep sample counts across timestamp rounding. A larger positive discontinuity (a container's, or a dropped
    * raw FLAC frame or Ogg page) contributes silence before this same decoded frame. */
   if (d->timed && d->origin!=AV_NOPTS_VALUE && !d->rebase && f->pts>d->origin) {
    AVRational tb=d->fmt->streams[d->track]->time_base,sample={1,d->hz};
    if (d->origin<0 && f->pts>INT64_MAX+d->origin) return 0;
    int64_t at=av_rescale_q(f->pts-d->origin,tb,sample);
    if (at<0 || at>(INT64_C(1)<<39) || (d->limit && at>=d->limit)) return 0;
    if (at-d->next>av_rescale_q(1,tb,sample)+1) {
     d->produced+=av_rescale(at-d->next,d->out_rate,d->in_rate);
     d->next=at; d->pending=1;
     continue;
    }
   }
   if (d->limit && f->nb_samples>d->limit-d->next) f->nb_samples=d->limit-d->next;
   if (d->rebase) {
    int step=grid_period(d);
    skip=(step-d->next%step)%step;
    if (skip>=f->nb_samples) { d->next+=f->nb_samples; continue; }
    d->produced=d->shift+av_rescale(d->next+skip,d->out_rate,d->in_rate);
    d->rebase=0;
    if (d->produced>start) return 0;
   }
   d->bad=(f->flags&AV_FRAME_FLAG_CORRUPT) || f->decode_error_flags ? d->bad+1 : 0;
   d->next+=f->nb_samples;
  }
  const uint8_t *planes[8]={0};
  if (got) {
   int planar=av_sample_fmt_is_planar(f->format),ch=f->ch_layout.nb_channels;
   for (int i=0;i<(planar?ch:1);i++)
    planes[i]=f->extended_data[i]+skip*av_get_bytes_per_sample(f->format)*(planar?1:ch);
  }
  n=swr_convert(d->swr,&output,2048,got?planes:NULL,got==1?f->nb_samples-skip:0);
  if (got && n==2048) d->pending=2; /* drain buffered input before sending another frame */
  if (n<0) return 0;
made:
  if (tempo) {
   if (!got && !n) {
    d->drained=1;
    d->frames=d->shift+av_rescale_rnd(d->next,d->out_rate,d->in_rate,AV_ROUND_UP);
    memset(data.samples,0,sizeof data.samples);
    for (int pad=0;pad<3*tempo->maxRequired;pad+=2048)
     if (!addFloatSamplesToInputBuffer(tempo,data.samples,2048)) return 0;
   } else if (!addFloatSamplesToInputBuffer(tempo,data.samples,n)) return 0;
   if (!changeSpeed(tempo,tempo->speed)) return 0;
   continue;
  }
  if (!n && !got) {
   if (d->frames && d->frames!=d->produced) return 0;
   d->frames=d->produced;
   if (d->hi==start) d->lo=d->hi=d->frames;
   return d->frames>0;
  }
emit: ;
  int discard=d->produced>=start?0:start-d->produced<n?(int)(start-d->produced):n;
  d->produced+=n;
  n-=discard;
  if (!n) continue;
  if ((uint64_t)(d->hi-d->lo+n)*d->stride>sizeof d->pcm) return 0;
  uint8_t *o=d->pcm+d->stride*(d->hi-d->lo);
  for (int i=discard*d->channels;i<(discard+n)*d->channels;i++) {
   uint32_t v=block[i]>INT32_MAX-128 ? 0x7fffff : ((uint32_t)block[i]+128)>>8;
   *o++=v; *o++=v>>8; *o++=v>>16;
  }
  d->hi+=n;
 }
 return 1;
}

static int32_t sample24(const uint8_t *p) {
 return p[0]+256*p[1]+65536*(int8_t)p[2];
}
/* Translate the exclusive media end only as far as audio exists.
 * A cut that skips beyond EOF ends the track at that boundary. */
static int64_t mapped_end(struct decoder *d) {
 if (!d->frames) return 0;
 int64_t unit=d->rate/1000,end=d->frames;
 for (int i=0;i<ub_ai_rows(&d->edit);i++) {
  int64_t at=unit*ub_ai_at(&d->edit,i);
  if (at && end<=at) break;
  end=d->frames+unit*ub_ai_offset(&d->edit,i);
  if (end<=at) return at?at:-1;
 }
 return end;
}
static int render_pcm(struct decoder *d,int64_t end,int cold) {
 const struct ub_ai_edit *e=&d->edit;
 int rows=ub_ai_rows(e),i=-1;
 int64_t unit=d->rate/1000;
 while (d->hi<end) {
  int64_t begin=d->hi;
  while (i+1<rows && unit*ub_ai_at(e,i+1)<=begin) i++;
  int64_t at=i<0?0:unit*ub_ai_at(e,i),off=unit*ub_ai_offset(e,i);
  int64_t resume=at?at+FFMAX(0,off-unit*ub_ai_offset(e,i-1)):0;
  int64_t next=i+1<rows?unit*ub_ai_at(e,i+1):INT64_MAX;
  if (begin<resume) {
   int64_t stop=FFMIN(end,resume);
   if ((stop-d->lo)*d->stride>(int64_t)sizeof d->pcm) return 0;
   memset(d->pcm+(begin-d->lo)*d->stride,0,(stop-begin)*d->stride);
   d->hi=stop;
   continue;
  }
  if ((cold || (at && begin==resume)) && !restart(d,begin-off)) return 0;
  cold=0;
  /* The decoder counts uninterrupted media samples. Only the retained
   * window uses title time, even for a seek into an inserted silence. */
  int64_t lo=d->lo;
  d->lo-=off; d->hi-=off; d->ready-=off;
  int ok=decode(d,begin-off,FFMIN(end,next)-off);
  d->lo=lo; d->hi=FFMIN(d->hi+off,next); d->ready+=off;
  if (!ok) return 0;
  d->mapped=mapped_end(d);
  if (d->mapped<0) return 0;
  /* A cut may end the title later than the mapped position of the
   * last source sample. A cold read beyond it has an empty window. */
  if (d->mapped && (begin>=d->mapped || d->hi>=d->mapped)) {
   d->hi=d->mapped;
   if (d->hi<d->lo) d->lo=d->hi;
  }
  for (int64_t t=begin;t<d->hi;) {
   int64_t edge=FFMIN(at?t-resume:INT64_MAX,next-t-1);
   if (edge>=5*unit) { t=next-5*unit; continue; }
   uint8_t *p=d->pcm+(t-d->lo)*d->stride;
   for (int j=0;j<d->channels;j++,p+=3) {
    int32_t v=sample24(p)*edge/(5*unit);
    p[0]=v; p[1]=v>>8; p[2]=v>>16;
   }
   t++;
  }
  if (d->hi<=begin || d->hi==d->mapped) break;
 }
 return 1;
}
/* Hold back one 5 ms block. The gain at either end of a block is
 * safe for both its neighbours, including a peak on the first sample. */
static void level(struct decoder *d) {
 int step=d->rate/200, gain=(int8_t)d->edit.v[4];
 if (!gain && d->lift==1) { d->ready=d->hi; return; }
 double scale=pow(10.,gain/40.)*d->lift;
 while (d->ready<d->hi && (d->hi==d->mapped || d->hi-d->ready>=2*step)) {
  uint8_t *p=d->pcm+(d->ready-d->lo)*d->stride;
  /* A preceding unity-gain window can end between blocks. Return to the
   * same 5 ms grid as a cold start after a change to a mix. */
  int n=FFMIN(step-d->ready%step,d->hi-d->ready), span=FFMIN(n+step,d->hi-d->ready);
  double limit=scale;
  for (int i=0;i<span*d->stride;i+=3) {
   int peak=abs(sample24(p+i));
   if (peak*limit>8388607.) limit=8388607./peak;
  }
  double a=d->level?d->level:limit, b=FFMIN(limit,a+scale*.05);
  for (int i=0;i<n;i++) {
   double g=a+(b-a)*(i+1)/n;
   for (int j=0;j<d->channels;j++,p+=3) {
    int32_t v=lrint(g*sample24(p));
    p[0]=v; p[1]=v>>8; p[2]=v>>16;
   }
  }
  d->level=b; d->ready+=n;
 }
}
static int warm(struct decoder *d,int64_t start) {
 int64_t end=start+d->rate*121/100+(d->edit.v[4] || d->lift!=1?d->rate/100:0);
 d->mapped=mapped_end(d);
 if (d->mapped<0) return 0;
 if (d->mapped && end>d->mapped) end=d->mapped;
 int cold=0;
 if (start>=0 && d->mapped && start>=d->mapped) { d->lo=d->hi=d->ready=d->mapped; return 1; }   /* at or past a known end */
 if (start<0 || start>=end) return 0;
 if (start>=d->lo && end<=d->hi) return 1;
 if (start>=d->lo && start<=d->hi) {
  int64_t history=(int64_t)sizeof d->pcm/d->stride-(end-start)-2048;
  if (history>3*d->rate) history=3*d->rate;
  int64_t keep=start-history;
  if (keep>d->lo) {
   memmove(d->pcm,d->pcm+d->stride*(keep-d->lo),d->stride*(d->hi-keep));
   d->lo=keep;
  }
 } else {
  cold=start || d->hi || d->shift<0 || ub_ai_rows(&d->edit);
  d->lo=d->hi=d->ready=start; d->level=0;
 }
 if (!render_pcm(d,end,cold)) return 0;
 if (d->hi<d->ready) d->ready=d->hi;
 level(d);
 return 1;
}

static int pcm(struct decoder *d) {
 struct ub_stream *s=&d->bus;
 uint8_t *b=s->bytes+24;
 uint32_t rev=ub_bus_get32(b),n=ub_bus_get32(b+12);
 uint64_t off=as_u64(b+4);
 if (memcmp(b+16,d->options,24)) {
  unsigned len=as_pack(s,AS_PCM+1,0);
  ub_bus_put32(s->bytes+16,(uint32_t)-EINVAL);
  transmit(d,len);
  d->refused=1;
  return 0;
 }
 d->hint_at=as_u64(b+40); d->hint_frame=as_u64(b+48);
 if (!d->codec || n>AS_PART || off>=(UINT64_C(1)<<43) || (!n && !warm(d,off/d->stride))) return 0;
 uint64_t lo=d->lo*d->stride,hi=d->ready*d->stride,au=d->rate/200*d->stride;
 uint64_t pad=d->ready==d->mapped ? (hi+au-1)/au*au : hi;
 if ((off<lo || off>=pad || n>pad-off) && (n || d->ready!=d->mapped)) return 0;
 ub_bus_put32(b,rev); as_put(b+4,off);
 /* Inward rounding cannot offer part of the next 5 ms unit. Only the
  * actual end permits the reader to round up and fetch zero padding. */
 int64_t end=d->mapped ? (d->mapped*90000+d->rate-1)/d->rate : -1;
 as_put(b+12,(d->lo*90000+d->rate-1)/d->rate);
 as_put(b+20,d->ready==d->mapped ? end : d->ready*90000/d->rate);
 as_put(b+28,end);
 unsigned real=off>=hi?0:hi-off<n?(unsigned)(hi-off):n;
 if (real) memcpy(b+36,d->pcm+(off-lo),real);
 memset(b+36+real,0,n-real);
 return transmit(d,as_pack(s,AS_PCM+1,36+n));
}

/* Damage, or a place that cannot be reached: an answer, not this child's end. The next request is another place and starts cold. */
static int nothing(struct decoder *d,unsigned kind) {
 if (d->closed || d->refused) return 0;
 d->lo=d->hi=d->ready=-1; d->pend=0;
 unsigned len=as_pack(&d->bus,kind+1,0);
 ub_bus_put32(d->bus.bytes+16,(uint32_t)-EIO);
 return transmit(d,len);
}
static int session(struct decoder *d) {
 struct ub_stream *s=&d->bus;
 av_log_set_level(AV_LOG_QUIET);
 if (!transmit(d,as_ack(s->bytes))) return 0;
 for (;;) {
  int n=receive(d);
  if (n<=0) return 0;
  if (!++s->seq) return 0;
  if (n>=62 && s->bytes[61]<=64 && n==62+8*s->bytes[61] && as_match(s,n,AS_PROBE)) { if (!probe(d)) return 0; }
  else if (n==80 && as_match(s,n,AS_PCM)) { if (!pcm(d) && !nothing(d,AS_PCM)) return 0; }
  else if (n==24+AS_CODED_REQUEST && as_match(s,n,AS_CODED)) { if (!coded(d) && !nothing(d,AS_CODED)) return 0; }
  else return 0;
 }
}
/* 1: the session ended by the parent's close of the lane, at any point (exit 0); 0: this child's own failure,
 * or a read the parent answered as failed. */
static int serve(struct decoder *d) {
 return session(d) || (d->closed && !d->refused);
}
static void dispose(struct decoder *d) {
 av_packet_free(&d->pkt); av_frame_free(&d->frame);
 close_media(d);
 free(d);
}
int ub_flac_command(int argc,char **argv) {
 if (argc!=4 || strcmp(argv[1],"--audio-flac")) return -1;
 if (!confine(atoi(argv[2]),atoi(argv[3]))) _exit(71);
 struct decoder *d=calloc(1,sizeof *d);
 if (!d) _exit(71);
 d->bus.fd=1;
 int ok=serve(d);
 dispose(d);
 _exit(ok?0:72);
}
