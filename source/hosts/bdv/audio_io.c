/* External audio in apl_bdv: the io worker (audio_io.h). No '/' or '%' (payload code). */
#define _GNU_SOURCE
#include "hosts/bdv/audio_io.h"
#include "hosts/bdv/audio_sink.h"
#include "features/audio/format/cbr.h"
#include "features/subtitles/helper/disc_id.h"
#include "platform/os/payload_thread.h"
#include "platform/os/sha256.h"
#include "platform/log/log.h"
#include "platform/store/ident.h"
#include "platform/store/volume.h"
#include "platform/bus/audio_stream.h"
#include "features/audio/format/wav.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#ifdef UB_HOST_TEST
#define IO_O_DIRECT 0                    /* the tests' disk images are regular files on tmpfs */
#else
#define IO_O_DIRECT O_DIRECT
#endif
#define LOCK(a) pthread_mutex_lock(&(a)->mtx)
#define UNLOCK(a) pthread_mutex_unlock(&(a)->mtx)
#define IO_WINDOW 262144u                 /* the largest pread64: 4 KiB-aligned, so O_DIRECT holds for 512 and 4096 */
#define IO_ALIGN 4096u
#define IO_STORAGE (IO_WINDOW + 2 * IO_ALIGN)   /* alignment slack and the boot-sector page */
#define IO_DRAFT_MS 1000u                /* unchecked reads this old: a running scan compares the stick */
#define IO_FIT_AUS 200u                  /* largest one-second probe here: LPCM at 5 ms */

enum { J_IDLE = 0, J_QUEUED = 1, J_RUN = 2, J_DONE = 3, J_CHOICE = 4 };
enum { S_OPEN = 0, S_LOOKUP = 1, S_MAP = 2, S_PROBE = 3, S_SCAN = 4, S_LANE = 5, S_MORE = -1, S_STAY = -2, S_IDLE = -3 };

/* Only the I/O worker traverses these pages, cursors and interval
 * offsets. Each plan owns its cache, including during replacement. */
#define MAP_CAP (512u*1024u)
struct anchor_page { struct anchor_page *next; uint64_t pos[512]; };
struct cursor { uint64_t at; uint32_t ordinal, have, group, in_group; };
struct raw_index {
 struct cursor scan;
 struct ub_aud_cbr cbr;  /* the file's own coded grammar, also while its plan plays decoded PCM */
 struct ub_thd_grid grid;
 uint32_t major, trim;
 struct anchor_page *pages;
 uint32_t stride, prefix, known, bytes; /* bytes: this block's */
 uint64_t end;           /* a cut or padded tail: the end of the last whole AU */
 /* Exactly on a child's plan of a raw stream (IN_*, or a coded family played as PCM): the child decodes
  * label samples at hz per frame. This index only finds frames for its seeks. */
 uint32_t label, hz;
 uint8_t sha[32];        /* the file's first 64 KiB: with its place, whose index this is */
 uint8_t input, stop;
 uint8_t part[];         /* a unit split between two windows */
};
enum { IN_ADTS=1, IN_LOAS=2, IN_MPEG=3, IN_DD, IN_DTS, IN_THD };   /* 1 to 3: the raw numbers of ub_ai_kind (platform/bus/audio.h); the rest: Dolby and DTS that only a child plays */

/* How a track's reserve is extended: the ring's bytes [cut, in) are not yet whole units. */
struct supply {
 uint64_t next;                        /* the file's byte that comes after them */
 uint32_t in, cut, ord, head;          /* ord: the unit that begins at cut; head: the run's first */
 uint32_t major, safe;
 uint16_t pdr, restart;
 struct ub_thd_fifo *fifo;
 uint32_t resume;                      /* slot of the checked packets held at cut after a gap, zero when none */
 uint8_t resume_eof;
 uint8_t cold;                         /* no unit of this run yet */
};
/* One pooled plan's raw side, closed at RECLAIM. */
struct lane;
struct ub_aud_raw {
 struct ub_aud_io *io;
 int fd;
 uint8_t used, published;              /* under aud_mtx */
 uint8_t drawn, lost;                  /* read since the stick was last compared; a comparison failed: nothing more is read, and nothing it gave is used */
 uint32_t drawn_at;                    /* ms: the first of those reads */
 uint8_t channels;                     /* the original's own count (PROBE), or the PCM channels its child gives out (stream_open) */
 uint8_t autopcm;                      /* UB_AI_AUTO_*: the choice is the original, the plan is PCM (PROBE) */
 /* The outputs decided this plan (the track's coding and rate, asked at asked_at events, in this mixing state). */
 uint8_t asked, coding, fs, mixed;
 uint32_t asked_at;
 /* the hold (audio_io.h ub_aud_holds), under aud_mtx, written only with used (slot_take, slot_free) */
 uint32_t hold_seq, hold_gen;
 uint16_t hold_len;
 char hold_path[UB_AUD_PATH_MAX];
 uint8_t form, acts;                   /* this track's PCM, playing or not: UB_FORM_* the outputs ask for, and those that change it */
 struct ub_ufs_media media;
 struct ub_vol_dev dev;
 struct ub_vol vol;
 struct ub_vol_entry e;
 struct ub_vol_extent *ext;
 uint32_t n_ext, charge;
 struct raw_index *index;
 struct supply supply;
 struct lane *lane;                     /* its decoder, if it needs one */
 uint8_t coded;                        /* a container's cinema track */
 uint8_t hung;                         /* its decoder said nothing new for UB_AUD_GONE_MS */
 struct ub_ai_edit edit;                /* the plan's own: another admission runs while it plays */
 uint32_t ticket;
 struct ub_aud_cbr cbr;
 struct ub_aud_desc ref;               /* the plan's reference, built by its qualified entry's generator (PROBE) */
};

/* A track's own decoder process: its connection and what the last answers said. The worker's alone. */
struct lane {
 struct ub_stream bus;
 struct ub_aud_raw *r;                 /* whose; NULL: none */
 uint32_t revision;
 uint32_t quiet;                       /* ms waited for it since the call began or it was last given input (taken bounds that): nothing else counts */
 uint8_t busy;                         /* a call is in flight; still set after it: the exchange broke off, the connection goes */
 uint8_t options[24];
 uint64_t input_bytes,disk_bytes,checks;
 uint64_t made;                        /* 90 kHz of sound it gave */
 uint64_t taken,next_at;               /* the bytes the call was given so far; where its last read ended */
 int64_t lo,hi,end;
};
struct ub_aud_io {
 struct ub_bdv_audio *audio;
 struct lane lane[UB_AUD_LANES];
 struct ub_ai_tracks tracks;   /* the pending pick's */
 uint32_t cache_len, rings;    /* rings: reserves with memory */
 uint64_t cache_at;
 const uint8_t *cache;
 const struct ub_aud_raw *cache_of;    /* whose file: two decoders may read in turn */
 /* A container's cinema track: AU 0's length and BD coding from the probe, its title shift. */
 uint32_t au;
 uint8_t au_coding;
 int64_t d90;
 uint32_t lead;   /* an elementary coded file's first whole frame, where the child opens it for PCM */
 const char *root, *disc;
 uint8_t *win, *win_mem;               /* aligned data window followed by one aligned boot-sector page */
 uint32_t cuts;                        /* the controller's move count, taken with the film's place (film_locked) */
 uint8_t thread, turn, asked;
 uint32_t tid;                         /* the worker's (atomic) */
 uint64_t cost[3];                     /* the controller's: ub_aud_io_cost's last reading, ms */
 struct ub_aud_sink sink;
 uint32_t events;                      /* a->hdmi_events when the sink was last asked for them */
 uint32_t charged;
 /* the job, under aud_mtx: the newest request and its answer */
 uint32_t seq, want_ticket;
 uint8_t state;
 int done_why;
 struct ub_aud_plan *done_plan;
 uint8_t done_sha[32];
 struct ub_aud_want want;
 uint8_t wait;                         /* what the running admission waits for (ub_aud_plan_take) */
 /* the io thread's own */
 struct ub_aud_want run;
 uint32_t run_ticket;
 int step;
 struct ub_aud_raw *r;
 uint8_t sha[32];
 uint8_t sector[UB_VOL_SECTOR];        /* reserved for ub_vol_check_digest */
 uint8_t head[UB_AUD_PROBE_BYTES];
 uint8_t present[(UB_AUD_NAMES + 7u) / 8u];
 struct ub_clip_au fit_au[IO_FIT_AUS];
 uint64_t fit_off[IO_FIT_AUS];
 struct ub_clip_place fit_place[IO_FIT_AUS];
 struct ub_vol_extent map[UB_VOL_MAP_MAX];
 struct ub_vol_scratch scratch;
 struct ub_aud_plan plan[UB_AUD_PLANS];   /* ref under aud_mtx */
 struct ub_aud_raw raw[UB_AUD_PLANS];
};

#define SPAN_ROOM 4194304u               /* one answer of a container's cinema track at most */
#if defined(__arm__)
#define IO_EXTRA 131072u
_Static_assert(sizeof(struct ub_aud_io)+IO_STORAGE+MAP_CAP+
 sizeof(struct ub_aud_seg)*UB_AUD_LOADS*UB_CLIP_PI_MAX+
 (2*(sizeof(struct ub_clip_au)+sizeof(uint64_t))+sizeof(struct ub_clip_place)+1)*UB_AUD_SEG_AUS+
 UB_AUD_STAGING+UB_AUD_PACK_MAX+UB_AUD_SIL_BUF+
 (UB_AUD_READERS+1)*sizeof(struct ub_aud_front)<=4180760+IO_EXTRA,"ARM audio storage");
#endif

static void *map_alloc(struct ub_aud_raw *r, uint32_t n) {
 if (n>MAP_CAP-r->io->charged) return NULL;
 void *p=malloc(n);
 if (p) { r->charge+=n; r->io->charged+=n; }
 return p;
}

static void io_wake(int fd) {
 uint64_t one = 1;
 ssize_t rc;
 if (fd < 0) return;
 do rc = write(fd, &one, sizeof one); while (rc < 0 && errno == EINTR);
}
static void io_drain(int fd) {
 uint64_t v;
 ssize_t rc;
 if (fd < 0) return;
 do rc = read(fd, &v, sizeof v); while (rc < 0 && errno == EINTR);
}

/* ---------------------------------------------------------------- the stick */

/* One physical window, aligned even at an unaligned file or extent
 * boundary. A boot-sector comparison uses its own page and preserves the data view. */
static uint32_t disk_window(struct ub_aud_raw *r,uint64_t byte,uint64_t len,const uint8_t **data,int checking) {
 uint64_t disk=r->dev.sectors<<9, start=byte & ~(uint64_t)(IO_ALIGN-1);
 if (r->lost || !len || byte>disk || len>disk-byte) return 0;
 uint32_t skip=(uint32_t)(byte-start);
 uint32_t take=len<IO_WINDOW-skip ? (uint32_t)len : IO_WINDOW-skip;
 uint32_t n=(skip+take+IO_ALIGN-1)&~(IO_ALIGN-1);
 if (n>disk-start) n=(uint32_t)(disk-start);
 if (checking && n>IO_ALIGN) return 0;
 ssize_t got;
 struct ub_bdv_audio *a=r->io->audio;
 uint32_t t=(uint32_t)a->stock->now_ms();
 if (!checking) {
  r->io->cache_len=0;
  if (!r->drawn) { r->drawn=1; r->drawn_at=t; }
 }
 uint8_t *win=r->io->win+(checking ? IO_WINDOW : 0);
 do got=pread64(r->fd,win,n,(off64_t)start); while (got<0 && errno==EINTR);
 t=(uint32_t)a->stock->now_ms()-t;
 if (t>__atomic_load_n(&a->host.read_ms,__ATOMIC_RELAXED)) __atomic_store_n(&a->host.read_ms,t,__ATOMIC_RELAXED);
 if (got!=(ssize_t)n) return 0;
 if (r->lane) r->lane->disk_bytes+=n;
 *data=win+skip;
 return take;
}
static int disk_read(struct ub_aud_raw *r, uint64_t lba, uint32_t count, uint8_t *dst, int checking) {
 if (lba >> 54) return -1;
 uint64_t byte=lba<<9, len=(uint64_t)count<<9;
 while (len) {
  const uint8_t *data;
  uint32_t n=disk_window(r,byte,len,&data,checking);
  if (!n) return -1;
  memcpy(dst,data,n);
  byte+=n; len-=n; dst+=n;
 }
 return 0;
}
static int dev_read(void *ctx, uint64_t lba, uint32_t count, uint8_t *buf) {
 return disk_read(ctx,lba,count,buf,0);
}
static int check_read(void *ctx, uint64_t lba, uint32_t count, uint8_t *buf) {
 return disk_read(ctx,lba,count,buf,1);
}
static uint32_t file_window(struct ub_aud_raw *r,uint64_t off,uint64_t len,const uint8_t **data) {
 for (uint32_t i=0;i<r->n_ext;i++) {
  uint64_t bytes=r->ext[i].sectors<<9;
  if (off<bytes) return disk_window(r,(r->ext[i].lba<<9)+off,len<bytes-off ? len : bytes-off,data,0);
  off-=bytes;
 }
 return 0;
}
static int file_read(struct ub_aud_raw *r,uint64_t off,uint64_t len,uint8_t *buf) {
 while (len) {
  const uint8_t *data;
  uint32_t n=file_window(r,off,len,&data);
  if (!n) return -1;
  memcpy(buf,data,n);
  off+=n; len-=n; buf+=n;
 }
 return 0;
}
static struct ub_aud_plan *stream_plan(struct ub_aud_raw *);
/* The stick is still the one this file was opened on. One failure is final for this slot: disk_window reads nothing more for it. */
static int current_media(struct ub_aud_raw *r) {
 struct ub_aud_io *io=r->io;
 struct ub_ufs_media now;
 if (r->lost) return 0;
 if (r->lane) r->lane->checks++;
 struct ub_vol_dev dev=r->dev;
 struct ub_vol check=r->vol;
 dev.read=check_read;
 check.dev=&dev;
 if (ub_ident_sysfs(io->root,&now)==UB_IDENT_READABLE && ub_ident_sysfs_same(&now,&r->media) &&
     !ub_vol_check_digest(&check,io->sector)) {
  r->drawn=0;
  return 1;
 }
 r->lost=1;
 if (io->cache_of==r) io->cache_len=0;
 if (r->published) {   /* refuse a pending pick even if it has enough buffered to bind; let a playing track drain */
  LOCK(io->audio);
  struct ub_aud_plan *p=stream_plan(r);
  if (!p->res.starts) { p->failed=1; ub_ah_changed(&io->audio->host); }
  UNLOCK(io->audio);
  io_wake(io->audio->ctl_fd);
 }
 return 0;
}
/* A decoder can pull several windows per answer. Its results stay private until the last read has been checked. */
static int proven(struct ub_aud_raw *r) {
 return !r->lost && (!r->drawn || current_media(r));
}

/* A container can start inside a gap, before the plan has a context. */
static int prepare_unit(const struct ub_aud_raw *r,uint8_t *au,uint32_t len) {
 const struct ub_aud_cbr *c=&r->cbr;
 if (c->kind == UB_AUD_F_XG) {
  struct ub_aud_struct key;
  struct ub_aud_xll header;
  int rc=ub_xg_read(au,len,&key,&header);
  if (rc) return rc;
  return header.core==c->st.split && (header.rate==13)==(c->fs==4) && ub_aud_goes_on(c,&key) ? 0 : -1;
 }
 if (c->kind == UB_AUD_F_THD) {
  struct ub_thd_frame frame;
  int rc=ub_thd_read(au,len,c->structure.u.thd[0],0,&frame);
  return rc || !frame.major || (frame.fs==c->fs && frame.mono==(c->presentation==1) && frame.pdr==ub_thd_rate(&r->ref)) ? rc : -1;
 }
 if (c->kind!=UB_AUD_F_LPCM) return ub_aud_coded(c,au,len);
 if (len != c->au_bytes) return -1;
 return ub_aud_cbr_prepare(c, au);
}
static int fmt_prepare(const struct ub_aud_plan *p,uint8_t *au,uint32_t len) {
 return prepare_unit(p->ctx,au,len);
}
/* Only validated frames can change the Dolby description used for silence. */
static int dolby_desc(const struct ub_aud_plan *p, const uint8_t *au, uint32_t len, struct ub_aud_desc *d) {
 const struct ub_aud_raw *r = p->ctx;
 if (ub_aud_silence_ref(p->ref_desc.gen,&r->cbr.structure,au,len,d)) return 0;
 if (r->cbr.kind!=UB_AUD_F_THD) ub_dd_pin(d,&p->ref_desc);
 return 1;
}
static const struct ub_aud_fmt dolby_fmt={.prepare=fmt_prepare,.desc=dolby_desc}, plain_fmt={.prepare=fmt_prepare};

static void stream_hint(struct ub_aud_raw *,uint64_t,uint8_t *);
static unsigned scan_pct(struct ub_aud_raw *,int64_t);
static void index_input(struct ub_aud_raw *,const uint8_t *,uint64_t);
static void index_label(struct ub_aud_raw *,const uint8_t *);
static uint32_t au_bytes(unsigned,const uint8_t *,uint32_t);
static uint32_t chain_start(unsigned,const uint8_t *,uint32_t);
static int supply_turn(struct ub_bdv_audio *,unsigned);
static void supply_free(struct ub_aud_raw *);
static int thd_unit(struct ub_aud_raw *,struct ub_thd_grid,uint32_t *,uint32_t,const uint8_t *,uint32_t,struct supply *,uint32_t *);
/* The connection and scratch belong to the I/O thread. The controller
 * can revoke a blocked operation without touching that thread's fd. */
/* For the log: how many reserves and decoders there are now. */
static void use_said(struct ub_aud_io *io) {
 uint32_t n=io->rings<<8;
 for (unsigned i=0;i<UB_AUD_LANES;i++) n+=io->lane[i].r!=NULL;
 __atomic_store_n(&io->audio->host.use,n,__ATOMIC_RELAXED);
}
static void stream_close(struct ub_aud_raw *r) {
 struct lane *l=r->lane;
 if (!l) return;
 ub_log_line("bdv","PCM bytes rev=%u sound=%u input=%llu disk=%llu checks=%llu",l->revision,(unsigned)ub_clip_div(l->made,90000,NULL),
             (unsigned long long)l->input_bytes,(unsigned long long)l->disk_bytes,(unsigned long long)l->checks);
 close(l->bus.fd);
 l->bus.fd=-1; l->r=NULL;
 r->lane=NULL;
 use_said(r->io);
}
static struct ub_aud_plan *stream_plan(struct ub_aud_raw *r) {
 return &r->io->plan[r-r->io->raw];
}
static uint32_t io_now(struct ub_aud_io *io) { return (uint32_t)io->audio->stock->now_ms(); }
/* The call in flight is still wanted. */
static int wanted(struct ub_aud_raw *r) {
 struct ub_aud_io *io=r->io;
 struct ub_bdv_audio *a=io->audio;
 struct ub_aud_plan *p=stream_plan(r);
 LOCK(a);
 int yes=!a->closing && (r->published ? p->ref && !p->failed && !p->muted : io->state==J_RUN && io->want_ticket==io->run_ticket);
 UNLOCK(a);
 return yes;
}
/* What this track's decoder asks for next is in the window already. */
static int at_hand(const struct ub_aud_raw *r) {
 const struct ub_aud_io *io=r->io;
 return r->lane && io->cache_of==r && r->lane->next_at>=io->cache_at && r->lane->next_at-io->cache_at<io->cache_len;
}
/* The decoder's next message, or -1. Meanwhile the worker serves the reserves that need no decoder that is in a call itself: the turn
 * touches published tracks only, never io->head or a lane in a call, and nests once per decoder at most. A track that runs short comes
 * at once; anything else only when the decoder has been quiet for a moment (longer while its next bytes lie in memory: another read
 * throws them away) - and never before an admission, which is more urgent. */
static int stream_recv(struct ub_aud_raw *r) {
 struct ub_aud_io *io=r->io;
 struct lane *l=r->lane;
 struct pollfd fds[2]={{l->bus.fd,POLLIN,0},{io->audio->w.wake_fd,POLLIN,0}};
 if (!r->published) io->turn=1;   /* this is the turn that belongs to a pick */
 for (int ms=r->published ? 0 : 100;;) {   /* an admission is many short exchanges: its decoder may answer first */
  uint32_t from=io_now(io);
  int rc=poll(fds,2,ms);
  if (rc<0 && errno!=EINTR) return -1;
  l->quiet+=io_now(io)-from;
  if (l->quiet>=UB_AUD_GONE_MS) { r->hung=1; return -1; }   /* before its message: one that asks for the same for ever is never silent */
  if (rc>0 && fds[0].revents) {
   int n=as_receive(&l->bus);
   if (n) return wanted(r) ? n : -1;
  }
  if (rc>0 && fds[1].revents) io_drain(fds[1].fd);
  if (!wanted(r)) return -1;
  int far=ms && r->published && (l->quiet>=1000 || !at_hand(r));
  ms=supply_turn(io->audio,far ? 4 : 1) ? 0 : 100;
 }
}

/* All reads are relative to the single pinned file. Only a read into
 * the shared data window invalidates its borrowed view.
 * A read that continues the child's last one reads a window ahead; one it
 * skipped to (an interleaved film's video between audio blocks, a seek)
 * reads only its own span, so the video is never fetched for its audio. */
/* 1: served; 0: the call was revoked (no answer: the child ends cleanly on the close); -1: the read failed or the
 * child asked outside the file (stated to the child, which ends with its failure). */
static int stream_input(struct ub_aud_raw *r,uint64_t at,unsigned n,uint8_t *dst) {
 struct ub_aud_io *io=r->io;
 if (!n || n>AS_PART || at>r->e.size || n>r->e.size-at) return -1;
 struct lane *l=r->lane;
 uint64_t end=at+n,ahead=at==l->next_at?r->e.size:end;
 l->next_at=end;
 while (n) {
  if (!wanted(r)) return 0;
  if (io->cache_of!=r || at<io->cache_at || at-io->cache_at>=io->cache_len) {
   const uint8_t *p;
   unsigned got=file_window(r,at,ahead-at,&p);
   if (!got) return wanted(r)?-1:0;
   io->cache_of=r; io->cache=p; io->cache_at=at; io->cache_len=got;
  }
  unsigned pos=(unsigned)(at-io->cache_at), part=io->cache_len-pos;
  if (part>n) part=n;
  memcpy(dst,io->cache+pos,part);
  at+=part; dst+=part; n-=part;
 }
 return wanted(r);
}
/* The next answer to the call in flight, serving its INPUT pulls. 0: none; a child that says so itself (from this place on it has
 * nothing) keeps its connection and can be asked for another place. */
static int stream_answer(struct ub_aud_raw *r,unsigned kind,unsigned reply) {
 struct lane *l=r->lane;
 struct ub_stream *s=&l->bus;
 uint8_t *b=s->bytes+24;
 for (;;) {
  int got=stream_recv(r);
  int why=got==24 ? (int)ub_bus_get32(s->bytes+16) : 0;
  if (why) {
   ub_bus_put32(s->bytes+16,0);
   if (!as_match(s,got,kind+1) || !proven(r)) return 0;
   l->busy=0;
   return why==-E2BIG ? why : 0;
  }
  if (got>=24 && (!reply || got==(int)(24+reply)) && as_match(s,got,kind+1)) {
   if (!proven(r)) return 0;
   l->quiet=0;
   return got-24;
  }
  if (got!=36 || !++s->input || !as_match(s,got,AS_INPUT)) return 0;
  unsigned n=ub_bus_get32(b+8);
  uint64_t at=as_u64(b);
  l->input_bytes+=n;
  int in=stream_input(r,at,n,b+8);
  if (in<0) {   /* a failed read is bdv's fact: the child hears it before the close, never as a revocation */
   unsigned len=as_pack(s,AS_INPUT+1,0);
   ub_bus_put32(s->bytes+16,(uint32_t)-EIO);
   ub_bus_send_frame(s->fd,s->bytes,len);
  }
  if (in<=0 || ub_bus_send_frame(s->fd,s->bytes,as_pack(s,AS_INPUT+1,8+n))<=0) return 0;
  if ((l->taken+=n)<=2*r->e.size+(4u<<20)) l->quiet=0;   /* a decoder that reads is at work, but no call needs the file more than twice */
 }
}
/* One request and its answer; more: further answers follow, the last one ends the call. */
static int stream_call(struct ub_aud_raw *r,unsigned kind,unsigned bytes,unsigned reply,int more) {
 struct lane *l=r->lane;
 struct ub_stream *s=&l->bus;
 l->busy=1; l->taken=l->quiet=0;
 if (!++s->seq || ub_bus_send_frame(s->fd,s->bytes,as_pack(s,kind,bytes))<=0) return 0;
 int n=stream_answer(r,kind,reply);
 if (n>0 && !more) l->busy=0;
 return n;
}
/* n 0: the second from off on is decoded, lo, hi and end say what the child has; else its bytes, left in the message at 36. */
static int stream_pcm(struct ub_aud_raw *r,uint64_t off,unsigned n) {
 struct lane *l=r->lane;
 if (!l || n>AS_PART) return 0;
 uint8_t *b=l->bus.bytes+24;
 memset(b,0,56);
 ub_bus_put32(b,l->revision); as_put(b+4,off); ub_bus_put32(b+12,n);
 memcpy(b+16,l->options,24);
 if (!n) stream_hint(r,ub_clip_div(off,r->cbr.au_bytes,NULL)*450,b);
 if (!stream_call(r,AS_PCM,56,36+n,0) || ub_bus_get32(b)!=l->revision || as_u64(b+4)!=off) return 0;
 int64_t lo=as_u64(b+12),hi=as_u64(b+20),end=as_u64(b+28);
 if (end==-1) end=0;
 if (lo<0 || hi<=0 || lo>hi || (lo==hi && (n || hi!=end)) || hi>INT64_C(128849018880) || (end && hi>end) || end>INT64_C(128849018880) ||
     (l->end && l->end!=end)) return 0;
 if (n && (lo!=l->lo || hi!=l->hi)) return 0;
 if (!n) { l->lo=lo; l->hi=hi; l->end=end; }
 return 1;
}
static struct lane *lane_free(struct ub_aud_io *io) {
 for (unsigned i=0;i<UB_AUD_LANES;i++) if (!io->lane[i].r) return io->lane+i;
 return NULL;
}
static int stream_open(struct ub_aud_raw *r) {
 struct ub_aud_io *io=r->io;
 struct ub_aud_want *w=&io->run;
 struct lane *l=r->lane;
 uint8_t ack[40];
 if (w->token && l) {
  if (!current_media(r)) return 0;
  l->revision=w->rev;
  goto probe;
 }
 if (l || !w->rev || !w->owner || w->size>INT64_MAX || !(l=lane_free(io))) return 0;
 io->tracks.n=0;
 memset(l,0,sizeof *l);
 l->bus.fd=as_connect(w->owner);
 if (l->bus.fd<0) return 0;
 l->r=r; r->lane=l; l->revision=w->rev;
 use_said(io);
 struct ub_bus_hdr h={UB_BUS_MAGIC,1,1,UB_BUS_K_LANE_HELLO,0,0,24,0,0,0};
 uint8_t *f=l->bus.bytes;
 ub_bus_hdr_put(f,&h);
 ub_bus_put32(f+24,ub_bus_build_id()); ub_bus_put32(f+28,w->rev);
 as_put(f+32,w->boot); ub_bus_put32(f+40,w->load); ub_bus_put32(f+44,w->media_gen);
 as_ack(ack);
 l->busy=1; r->hung=0;
 if (ub_bus_send_frame(l->bus.fd,f,48)<=0 || stream_recv(r)!=40 || memcmp(f,ack,40)) return 0;
 l->busy=0;
probe: ;
 uint8_t *b=l->bus.bytes+24;
 unsigned map=ub_ai_mapsize(&w->edit);
 if (map>sizeof w->edit.map) return 0;
 ub_ai_options(l->options,w->pick?w->pick:w->rev,w->token,w->pcm,&w->edit);
 l->options[19]|=(uint8_t)(r->form<<1);
 as_put(b,w->size); memcpy(b+8,l->options,24);
 memcpy(b+36,w->edit.map,map);
 ub_bus_put32(b+32,io->lead);
 int n=stream_call(r,AS_PROBE,36+map,0,0);
 if (n==-E2BIG) return n;
 if (n<75 || !b[0] || b[0]>16) return 0;
 unsigned au=ub_bus_get16(b+17+56*b[0]);
 int tail=n-(19+56*b[0]+(int)au);   /* a recall's answer: the file's list after its AU */
 if ((tail && (b[0]!=1 || !w->token || b[75+au]<2 || b[75+au]>16 || tail!=1+56*b[75+au])) || (b[0]>1 && au)) return 0;
 if (tail) { memcpy(&io->tracks,b+75+au,tail); if (!ub_ai_tracks_valid(&io->tracks)) return 0; }
 if (b[0]>1) {
  if (w->token) return 0;
  memcpy(&io->tracks,b,1+56*b[0]);
  return ub_ai_tracks_valid(&io->tracks)?2:0;
 }
 int coded=b[9]>=9 && b[9]<=12 && !w->pcm;
 if ((w->token && as_u64(b+1)!=w->token) || !b[9] || b[9]>16 || coded!=(au>0)) return 0;
 /* A container's single track names its own token: a one-row list, also when the request named that track. */
 if (!tail && as_u64(b+1)) {
  uint8_t *row=io->tracks.row[0];
  memset(&io->tracks,0,sizeof io->tracks);
  io->tracks.n=1; memcpy(row,b+1,8); row[8]=b[9]; row[9]=b[12]; memcpy(row+11,"und",3); memcpy(row+52,b+53,4);
 }
 if (coded) {
  /* A cinema track passes through: AU 0 for the raw admission. Its
   * time after the first video (audio only: after zero) shifts the plan. */
  static const uint8_t family[]={0,0x84,0x82,0x83};
  int64_t a90=as_u64(b+57),v90=as_u64(b+65);
  if (v90==INT64_MIN) v90=0;
  if (au>UB_AUD_CARRY_MAX || a90<-INT64_C(128849018880) || a90>INT64_C(128849018880) ||
      v90<-INT64_C(128849018880) || v90>INT64_C(128849018880)) return 0;
  memcpy(io->head,b+75,au);
  io->au=au; io->au_coding=family[b[9]-9]; io->d90=a90-v90+ub_ai_native_shift(&w->edit);
  return 3;
 }
 struct ub_wav_pcm pcm={.channels=b[10],.rate=ub_bus_get32(b+53),.container_bits=24,.valid_bits=24};
 if (ub_aud_lpcm_fmt(&pcm,&r->cbr)) return 0;
 r->acts=b[11];
 r->channels=b[10];
 if (r->index) index_label(r,b);
 if (!r->index) index_input(r,b,w->size);
 l->lo=l->hi=0;
 r->cbr.count=UINT64_MAX;
 r->cbr.structure.coding=UB_AUD_LPCM_CODING;
 memcpy(r->cbr.structure.u.lpcm,r->cbr.st.priv,4);
 return 1;
}

/* aud_mtx held: every outcome of a turn reaches the reader waiting on it. */
static void wake_readers(struct ub_bdv_audio *a,const struct ub_aud_plan *p) {
 for (unsigned i=0;i<UB_AUD_READERS;i++) if (a->rd[i].open && a->rd[i].plan==p) ub_aud_wake(a->rd[i].wake_fd);
}
/* The decoder of a published track ended by itself, or the track needs it no more. */
static int lane_turn(struct ub_bdv_audio *a) {
 int gone=0;
 for (unsigned i=0;i<UB_AUD_LANES;i++) {
  struct ub_aud_raw *r=a->io->lane[i].r;
  if (!r || !r->published) continue;
  struct pollfd fd={a->io->lane[i].bus.fd,POLLIN,0};
  struct ub_aud_plan *p=stream_plan(r);
  int dead=poll(&fd,1,0)>0;
  LOCK(a);
  int left=p->failed || !p->ref || a->closing || p->muted;
  UNLOCK(a);
  if (left || dead || r->lost) { stream_close(r); gone=1; }   /* what is there still plays; the next step finds no decoder */
 }
 return gone;
}

/* A slot taken and freed, under aud_mtx: the hold's path and attachment change with used, never apart. */
static void slot_take_locked(struct ub_aud_raw *r, const struct ub_aud_want *w) {
 r->used = 1;
 r->hold_seq++;
 r->hold_gen = w->media_gen;
 r->hold_len = w->path_len;
 memcpy(r->hold_path, w->path, w->path_len);
}
static void slot_free_locked(struct ub_aud_raw *r) {
 r->used = 0;
 r->hold_seq++;
 r->hold_gen = 0;
 r->hold_len = 0;
}
_Static_assert(UB_AUD_PLANS == sizeof ((struct ub_aud_host *)0)->prot_seq / sizeof (uint32_t), "a hold per plan slot");
_Static_assert(UB_AUD_PLANS <= 16u, "the unacknowledged slots fit a u16");
void ub_aud_holds(struct ub_bdv_audio *a, struct ub_aud_hold out[UB_AUD_PLANS]) {
 struct ub_aud_io *io = a->io;
 memset(out, 0, sizeof *out * UB_AUD_PLANS);
 if (!io) return;
 LOCK(a);
 for (uint32_t i = 0; i < UB_AUD_PLANS; i++) {
  out[i].seq = io->raw[i].hold_seq; out[i].media_gen = io->raw[i].hold_gen; out[i].held = io->raw[i].used;
 }
 UNLOCK(a);
}
int ub_aud_hold_path(struct ub_bdv_audio *a, unsigned slot, uint32_t seq, uint8_t *out) {
 struct ub_aud_io *io = a->io;
 int n = -1;
 if (slot >= UB_AUD_PLANS) return -1;
 if (!io) return seq ? -1 : 0;
 LOCK(a);
 if (io->raw[slot].hold_seq == seq) { n = io->raw[slot].hold_len; memcpy(out, io->raw[slot].hold_path, (size_t)n); }
 UNLOCK(a);
 return n;
}

static void map_free(struct ub_aud_raw *r, void *p, uint32_t n) {
 free(p);
 r->charge-=n; r->io->charged-=n;
}
static void index_drop(struct ub_aud_raw *r) {
 struct raw_index *x=r->index;
 if (!x) return;
 for (struct anchor_page *p=x->pages,*next;p;p=next) { next=p->next; map_free(r,p,sizeof *p); }
 map_free(r,x,x->bytes);
 r->index=NULL;
}
static void raw_close(struct ub_aud_raw *r) {
 if (r->io->cache_of==r) r->io->cache_len=0;
 stream_close(r);
 supply_free(r);
 if (r->fd >= 0) close(r->fd);
 r->fd = -1;
 index_drop(r);
 r->io->charged-=r->charge;
 r->charge=0;
 free(r->ext);
 r->ext = 0;
 r->n_ext = 0;
}

/* ---------------------------------------------------------------- RECLAIM */

/* A published plan nobody holds: its descriptor closes and its slot is free (one per pass). */
static int reclaim(struct ub_bdv_audio *a) {
 struct ub_aud_io *io = a->io;
 uint32_t i;
 for (i = 0; i < UB_AUD_PLANS; i++) {
  struct ub_aud_raw *r = &io->raw[i];
  int gone;
  LOCK(a);
  gone = r->published && !io->plan[i].ref;
  if (gone) r->published = 0;
  UNLOCK(a);
  if (!gone) continue;
  raw_close(r);
  LOCK(a);
  slot_free_locked(r);   /* nobody holds the plan */
  UNLOCK(a);
  return 1;
 }
 return 0;
}

/* ---------------------------------------------------------------- the disc */

/* This disc's clip names 90000..99999: every BDMV/CLIPINF entry "NNNNN.<any>" in that range (more names
 * than stock opens is only fewer free names). 0, or -1 when the folder cannot be read whole. */
static int disc_names(struct ub_aud_io *io) {
 static const char tail[] = "/BDMV/CLIPINF";
 char path[256];
 size_t n = strlen(io->disc);
 DIR *d;
 struct dirent64 *de;
 int rc;
 memset(io->present, 0, sizeof io->present);
 if (n + sizeof tail > sizeof path) return -1;
 memcpy(path, io->disc, n);
 memcpy(path + n, tail, sizeof tail);
 if (!(d = opendir(path))) return -1;
 for (;;) {
  uint32_t v = 0, i;
  errno = 0;
  if (!(de = readdir64(d))) break;
  for (i = 0; i < 5u && de->d_name[i] >= '0' && de->d_name[i] <= '9'; i++) v = v * 10u + (uint32_t)(de->d_name[i] - '0');
  if (i == 5u && de->d_name[5] == '.' && v >= UB_CLIP_NAME_FIRST && v <= UB_CLIP_NAME_LAST)
   io->present[(v - UB_CLIP_NAME_FIRST) >> 3] |= (uint8_t)(1u << ((v - UB_CLIP_NAME_FIRST) & 7u));
 }
 rc = errno ? -1 : 0;
 closedir(d);
 return rc;
}

/* One MM open: the disc's clip names and its identifier (engage's ub_disc_id, the same code), both bound to
 * that open's epoch by the answer. An unreadable id leaves the names usable (only the identity is unknown). */
static int disc_step(struct ub_bdv_audio *a) {
 uint32_t e = ub_aud_disc_wanted(a);
 char id[33];
 if (!e) return 0;
 if (ub_disc_id(a->io->disc, id)) id[0] = 0;
 ub_aud_disc_answer(a, e, disc_names(a->io) ? 0 : a->io->present, id);
 return 1;
}

/* ---------------------------------------------------------------- plan admission */

/* Check full one-second segments at four delay phases. The packer itself
 * plans those segments (ub_clip_seg_plan returns 0, nothing left out). */
static int fits(struct ub_aud_io *io, const struct ub_aud_cbr *c) {
 const int64_t phase[4] = { 0, 1, c->au_ticks >> 1, (int64_t)c->au_ticks - 1 };
 struct ub_clip_geom g;
 struct ub_clip_seg sg;
 uint32_t s, k;
 if (ub_clip_geom_make(45000u * 60u, 45000u * 64u, 0, 0, &g)) return 0;
 for (k = 0; k < 4u; k++)
  for (s = 1; s + 1u < g.segs; s++) {
   int n;
   ub_clip_seg_of(&g, s, phase[k], &sg);
   n = ub_aud_cbr_aus(c, sg.lo, sg.hi, io->fit_au, io->fit_off, IO_FIT_AUS);
   if (n < 0 || ub_clip_seg_plan(&g, &sg, io->fit_au, (uint32_t)n, &c->st, phase[k], io->fit_place) != 0) return 0;
  }
 return 1;
}

static int vol_why(const struct ub_vol *v) { return v->err == UB_VOL_E_IO || v->err == UB_VOL_E_IDENTITY ? UB_AUD_ADM_STICK : UB_AUD_ADM_LAYOUT; }

static int step_open(struct ub_bdv_audio *a) {
 struct ub_aud_io *io = a->io;
 const struct ub_aud_want *w = &io->run;
 struct ub_ufs_media now;
 struct ub_aud_raw *r = 0;
 uint32_t bs, i;
 char path[256];
 size_t n = strlen(io->root);
 if (!w->path_len || w->path_len > UB_AUD_PATH_MAX) return UB_AUD_ADM_MISSING;
 if (!ub_ufs_media_verifiable(&w->media) || ub_ident_sysfs(io->root, &now) != UB_IDENT_READABLE ||
     !ub_ident_sysfs_same(&now, &w->media) || ub_ident_block_size(io->root, w->media.disk, &bs) || bs != UB_VOL_SECTOR ||
     n + 9u > sizeof path)
  return UB_AUD_ADM_STICK;
 LOCK(a);
 for (i = 0; i < UB_AUD_PLANS && !r; i++)
  if (!io->raw[i].used) { r = &io->raw[i]; slot_take_locked(r, w); }
 UNLOCK(a);
 if (!r) return UB_AUD_ADM_BUSY;
 io_wake(a->ctl_fd);   /* the loop states the hold to engage before the device is read */
 io->r = r;
 r->drawn = r->lost = 0;
 memset(&r->vol, 0, sizeof r->vol);
 memset(&r->cbr, 0, sizeof r->cbr);
 memset(&r->supply, 0, sizeof r->supply);
 stream_plan(r)->end=0;
 stream_plan(r)->res=(struct ub_aud_reserve){.from=UB_RES_NONE,.to=UB_RES_NONE,.count=UINT32_MAX,.owes=1};
 r->coded=0;
 memset(&r->ref, 0, sizeof r->ref);
 r->media = w->media;
 memcpy(path, io->root, n);
 memcpy(path + n, "/dev/sd", 7);
 path[n + 7u] = (char)('a' + w->media.disk);
 path[n + 8u] = 0;
 r->fd = open(path, O_RDONLY | IO_O_DIRECT | O_CLOEXEC);
 if (r->fd < 0) return UB_AUD_ADM_STICK;
 r->dev = (struct ub_vol_dev){ dev_read, r, w->media.disk_sectors };
 if (ub_vol_open_pinned(&r->vol, &r->dev, &w->media, &io->scratch)) return vol_why(&r->vol);
 return S_MORE;
}

static int step_lookup(struct ub_aud_io *io) {
 struct ub_aud_raw *r = io->r;
 int rc = ub_vol_lookup_path_utf8(&r->vol, io->run.path, io->run.path_len, &r->e);
 if (rc == 1 || (!rc && r->e.dir)) return UB_AUD_ADM_MISSING;
 if (rc) return vol_why(&r->vol);
 if (r->e.size != io->run.size) return UB_AUD_ADM_CHANGED;
 if (!r->e.vdl_ok) return UB_AUD_ADM_LAYOUT;
 return S_MORE;
}

static int step_map(struct ub_aud_io *io) {
 struct ub_aud_raw *r = io->r;
 uint32_t n = 0;
 if (r->vol.fs->map(&r->vol, &r->e, io->map, UB_VOL_MAP_MAX, &n)) return vol_why(&r->vol);
 if (!n) return UB_AUD_ADM_FORMAT;                      /* an empty file */
 if (!(r->ext = map_alloc(r,sizeof *r->ext * n))) return UB_AUD_ADM_STICK;
 memcpy(r->ext, io->map, sizeof *r->ext * n);
 r->n_ext = n;
 return S_MORE;
}

/* Count only the current coded AU. Zero requests another window.
 * Header bytes of a split AU survive in this cursor's own scratch. */
static int frame_size(const struct ub_aud_cbr *c,const uint8_t *p,unsigned n,uint64_t left) {
 if (c->kind==UB_AUD_F_LPCM) return n<c->au_bytes ? 0 : (int)c->au_bytes;
 if (c->kind==UB_AUD_F_THD) return n<8 ? 0 : ub_thd_size(p)<8 ? -1 : (int)ub_thd_size(p);
 if (c->kind==UB_AUD_F_DTS || c->kind==UB_AUD_F_XG) {
  if (n<UB_DTS_HEADER) return 0;
  struct ub_aud_struct key;
  unsigned core=ub_dts_key(p,&key);
  if (!core) return -1;
  if (!c->st.split) return !(p[4]&128) && left!=core ? -1 : (int)core;
  if (core!=c->st.split) return -1;
  if (n<core+9) return 0;
  const uint8_t *ex=p+core;
  unsigned hs=1+(((ex[5]<<3)|(ex[6]>>5))&255);
  if (n<core+hs) return 0;
  struct ub_aud_xll h;
  unsigned len=ub_exss(p,ex,&h);
  if (!len || (h.rate==13)!=(c->fs==4) || (h.xbr || h.xxch)!=(c->coding==0x85) || (!(p[4]&128) && left!=len) ||
      ub_xg_crc(ex+5,hs-5)) return -1;
  return (int)len;
 }
 if (n<6) return 0;
 unsigned bytes=ub_dd_bytes(p,n);
 if (bytes<8 || (c->st.split && c->st.split!=bytes) ||
     ((p[5]>>3)<=8)!=(c->kind==UB_AUD_F_AC3 || c->st.split)) return -1;
 if (c->kind==UB_AUD_F_EAC3) {
  if (!c->st.split && (p[4]>>4)!=c->structure.u.eac3[0]) return -1;
  if (c->structure.u.eac3[4]>=UB_DD_DEPENDENT) {
   if (n<bytes+6) return 0;
   unsigned more=ub_dd_bytes(p+bytes,n-bytes);
   if (more<8 || p[bytes+2]>>6!=1 || p[bytes+4]>>4!=c->structure.u.eac3[0]) return -1;
   bytes+=more;
  }
 }
 return (int)bytes;
}

static uint64_t *anchor(struct ub_aud_raw *r,uint32_t group,int append) {
 struct anchor_page **p=&r->index->pages;
 for (unsigned i=group>>9;i;i--) {
  if (!*p) return NULL;
  p=&(*p)->next;
 }
 if (!*p && append) {
  *p=map_alloc(r,sizeof **p);
  if (*p) (*p)->next=NULL;
 }
 return *p ? &(*p)->pos[group&511] : NULL;
}

static int index_start(struct ub_aud_raw *r,unsigned stride,unsigned prefix,uint32_t start) {
 uint32_t bytes=sizeof(struct raw_index)+prefix;
 struct raw_index *x=map_alloc(r,bytes);
 if (!x) return 0;
 r->index=x;
 *x=(struct raw_index){.scan={.at=start},.cbr=r->cbr,.stride=stride,.prefix=prefix,.bytes=bytes};
 memcpy(x->sha,r->io->sha,32);
 uint64_t *first=anchor(r,0,1);
 if (!first) return 0;
 *first=start;
 return 1;
}

/* The same file is played already, natively or as PCM: go on from its index (the scan with its split header, the
 * TrueHD FIFO and every anchor) instead of reading the file again. Only this worker reads and frees indexes. */
static int index_take(struct ub_aud_raw *r) {
 struct ub_aud_io *io=r->io;
 for (unsigned i=0;i<UB_AUD_PLANS;i++) {
  struct ub_aud_raw *o=io->raw+i;
  struct raw_index *x=o->published ? o->index : NULL, *y;
  if (!x || x->input || o->e.size!=r->e.size || memcmp(x->sha,io->sha,32) || !ub_ident_sysfs_same(&o->media,&r->media) ||
      o->hold_len!=r->hold_len || memcmp(o->hold_path,r->hold_path,r->hold_len) || !proven(o)) continue;
  if (!(y=map_alloc(r,x->bytes))) return 0;
  memcpy(y,x,x->bytes);
  r->index=y;
  y->pages=NULL; y->label=y->hz=0; y->stop=0;
  struct anchor_page **to=&y->pages;
  for (const struct anchor_page *p=x->pages;p;p=p->next,to=&(*to)->next) {
   if (!(*to=map_alloc(r,sizeof **to))) { index_drop(r); return 0; }
   **to=*p;
   (*to)->next=NULL;
  }
  return 1;
 }
 return 0;
}

/* The grammar a raw suffix names, and that stream's first frame: after
 * an ID3v2 tag, at its first chain. The child's demuxer starts there too
 * (probe request bytes 28-31), so both count frames from the same byte. */
static unsigned raw_input(const char *path,unsigned n) {
 const struct ub_ai_kind *k=ub_ai_kind(path,n);
 return k ? k->raw : 0;   /* the table's raw grammar numbers are IN_ADTS, IN_LOAS, IN_MPEG */
}
static uint64_t raw_start(unsigned input,const uint8_t *h,uint64_t size) {
 uint32_t n=size<UB_AUD_PROBE_BYTES ? (uint32_t)size : UB_AUD_PROBE_BYTES;
 uint64_t first=0;
 if (size>=10 && !memcmp(h,"ID3",3))
  first=10+((h[6]&127u)<<21|(h[7]&127u)<<14|(h[8]&127u)<<7|(h[9]&127u))+(h[5]&16 ? 10 : 0);
 return first<n ? first+chain_start(input,h+first,n-(uint32_t)first) : first;
}
static void index_raw(struct ub_aud_raw *r,unsigned input,uint32_t label,uint32_t hz,uint64_t first,uint64_t size) {
 if (!label || label>8192 || hz<8000 || hz>192000) return;
 /* A dependent follows its Dolby leader, an HD header follows the aligned core. */
 unsigned prefix=input==IN_DD ? 8198 : input==IN_DTS ? 16394 : input==IN_THD ? UB_DTS_HEADER : 8;
 uint32_t bytes=sizeof(struct raw_index)+prefix;
 struct raw_index *x=first<size ? map_alloc(r,bytes) : NULL;
 if (!x) return;
 r->index=x;
 *x=(struct raw_index){.scan={.at=first},.stride=(uint32_t)ub_clip_div(hz+label-1,label,NULL),.prefix=prefix,.label=label,.hz=hz,.input=input,
                       .bytes=bytes};
 uint64_t *a=anchor(r,0,1);
 if (a) *a=first;
 else x->stop=1;
}
/* The child's probe answer marks a raw stream: label samples per frame at hz (b+16, b+20), and the byte of its first
 * packet when the demuxer passed over some (b+24). Without room for anchors the child seeks alone. */
static void index_input(struct ub_aud_raw *r,const uint8_t *b,uint64_t size) {
 unsigned input=b[9]==2 ? IN_ADTS : b[9]==3 ? IN_LOAS : b[9]==4 || b[9]==5 ? IN_MPEG : 0;
 uint32_t first=ub_bus_get32(b+24);
 if (input && input==raw_input(r->io->run.path,r->io->run.path_len))
  index_raw(r,input,ub_bus_get32(b+16),ub_bus_get32(b+20),first ? first : r->io->lead,size);
}
static uint64_t walk_end(const struct ub_aud_raw *r) { return r->index->end ? r->index->end : r->e.size; }
/* An index made before the child serves it when both count the same frames, from the same one and of the same length. */
static void index_label(struct ub_aud_raw *r,const uint8_t *b) {
 struct raw_index *x=r->index;
 uint32_t label=ub_bus_get32(b+16),hz=ub_bus_get32(b+20),first=ub_bus_get32(b+24);
 const uint64_t *a=anchor(r,0,0);
 if (!label || (x->input ? (uint64_t)label*x->hz!=(uint64_t)x->label*hz || (first && a && first!=*a) :
                (uint64_t)label*90000!=(uint64_t)hz*x->cbr.au_ticks)) { index_drop(r); return; }
 x->label=label; x->hz=hz;
 x->stop|=x->scan.at==walk_end(r);
}
static uint64_t input_time(struct ub_aud_raw *r,int64_t t) {
 const struct ub_ai_edit *e=&r->edit;
 int i=ub_ai_rows(e)-1;
 while (i>=0 && t<90LL*ub_ai_at(e,i)) i--;
 t-=90LL*((int32_t)ub_bus_get32(e->v)+ub_ai_offset(e,i));
 int num,den;
 ub_ai_ratio(e,&num,&den);
 return t<0?0:ub_clip_div((uint64_t)t*num,den,NULL);
}
/* The frame that starts two seconds before t: the child decodes one
 * second of history before its window. */
static uint64_t frame_before(const struct raw_index *x,uint64_t t) {
 return t>180000 ? ub_clip_div((t-180000)*x->hz,90000u*x->label,NULL) : 0;
}
/* How far the index of a raw file the child decodes is on its way to title time t: 1 to 99 percent, 0 when it is there or has
 * stopped. Before the child's answer (label 0) the file's own units count the time. */
static unsigned scan_pct(struct ub_aud_raw *r,int64_t t) {
 const struct raw_index *x=r->index;
 uint64_t at=x && !x->stop && t>=0 ? input_time(r,t) : 0;
 if (at<=180000) return 0;
 uint64_t need=x->label ? frame_before(x,at) : ub_clip_div(at-180000,x->cbr.au_ticks,NULL);
 return !need || need<x->known ? 0 : 1+(unsigned)ub_clip_div((uint64_t)x->known*98,(uint32_t)need,NULL);
}
/* A TrueHD decoder starts only at a major sync, at most UB_THD_SPAN units on from any anchor. */
static int hint_major(struct ub_aud_raw *r,uint64_t *at,uint64_t *frame) {
 const uint8_t *p=NULL;
 uint64_t base=0,end=walk_end(r);
 uint32_t n=0;
 for (unsigned i=0;i<=UB_THD_SPAN;i++) {
  if (*at+8>end) return 0;
  if (!p || *at+8>base+n) { base=*at; n=file_window(r,base,end-base,&p); if (n<8) return 0; }
  const uint8_t *u=p+(*at-base);
  if (!memcmp(u+4,"\xf8\x72\x6f\xba",4)) return 1;
  if (ub_thd_size(u)<8) return 0;
  *at+=ub_thd_size(u); ++*frame;
 }
 return 0;
}
/* Name the anchor at or before that frame in the warm request (b+40 its
 * byte, b+48 its frame). Zero leaves the child to its own seeking: also for a coded file whose index stopped at
 * damage before the target, where FFmpeg reads on and a hint would decode the whole stretch. */
static void stream_hint(struct ub_aud_raw *r,uint64_t t,uint8_t *b) {
 struct raw_index *x=r->index;
 if (!x || !x->label || !x->known) return;
 uint64_t f=frame_before(x,input_time(r,t)), thd=x->input ? x->input==IN_THD : x->cbr.kind==UB_AUD_F_THD, tail=thd ? UB_THD_SPAN+1 : 1;
 if (f>=x->known && x->scan.at!=walk_end(r)) return;
 if (f+tail>x->known) f=x->known>tail ? x->known-tail : 0;
 uint32_t g=(uint32_t)ub_clip_div(f,x->stride,NULL);
 uint64_t *a=anchor(r,g,0), at, frame=(uint64_t)g*x->stride;
 if (!a || !g) return;
 at=*a;
 if (thd && !hint_major(r,&at,&frame)) return;
 as_put(b+40,at); as_put(b+48,frame);
}

/* Frame lengths of the raw streams the child decodes without timestamps
 * (ISO 13818-7 ADTS, 14496-3 LOAS, 11172-3 and 13818-3 Layers II, III). Only
 * whole headers count. The child's decoder checks everything else. */
static uint32_t mpeg_hz(const uint8_t *p) {
 static const uint16_t base[3]={44100,48000,32000};
 unsigned v=p[1]>>3&3;
 return base[p[2]>>2&3]>>(v==3 ? 0 : v==2 ? 1 : 2);
}
/* The duration belongs to the whole unit, including its companions. A missing
 * duration on a later HD unit or TrueHD minor leaves the current grid in force. */
struct duration { unsigned samples,hz; };
static int hd_size(const uint8_t *p,unsigned n,struct duration *time,int check) {
 static const unsigned clocks[]={32000,44100,48000};
 if (n<10) return 0;
 unsigned wide=p[5]>>5&1;
 unsigned header=1+(((p[5]<<8|p[6])>>(wide ? 1 : 5))&(wide ? 4095 : 255));
 unsigned bytes=1+(wide ? (p[6]&1u)<<19|p[7]<<11|p[8]<<3|p[9]>>5 : (p[6]&31u)<<11|p[7]<<3|p[8]>>5);
 if (header<10 || header>=bytes || (check && (header>n || ub_xg_crc(p+5,header-5)))) return -1;
 if (time && (p[8+wide]&16)) {
  unsigned clock=p[8+wide]>>2&3, blocks=(p[8+wide]&3)<<1|p[9+wide]>>7;
  if (clock==3) return -1;
  *time=(struct duration){512*(blocks+1),clocks[clock]};
 }
 return (int)bytes;
}
/* DTS CD words can be little endian or carry only fourteen bits. Normalize
 * the fixed fields locally. The decoder and the index use the physical bytes. */
static int dts_size(const uint8_t *p,unsigned n,uint64_t left,struct duration *time,int check) {
 static const unsigned rates[16]={0,8000,16000,32000,0,0,11025,22050,44100,0,0,12000,24000,48000};
 if (n<16) return 0;
 if (ub_dts_hd(p)) return hd_size(p,n,time,check);
 unsigned swap=p[0]>=0xfe, packed=p[swap]==0x1f, width=packed ? 14 : 16;
 uint8_t h[10];
 if (swap || packed) {
  unsigned bits=0,have=0;
  for (unsigned i=0,j=0;j<sizeof h;i+=2) {
   bits=bits<<width|((p[i+swap]<<8|p[i+1-swap])&((1u<<width)-1));
   for (have+=width;have>=8 && j<sizeof h;have-=8) h[j++]=(uint8_t)(bits>>(have-8));
  }
  p=h;
 }
 unsigned core=((p[5]&3u)<<12|p[6]<<4|p[7]>>4)+1, at=(core+3)&~3u;
 *time=(struct duration){32u*(1+((p[4]&1)<<6|p[5]>>2)),rates[p[8]>>2&15]};
 if (memcmp(p,"\x7f\xfe\x80\x01",4) || core<96 || !time->hz) return -1;
 if (packed) return 2*(int)ub_clip_div(8*core+13,14,NULL);
 if (swap || left<at+10) return (int)core;
 if (n<at+10) return 0;
 if (!ub_dts_hd(p+at)) return (int)core;
 int extra=hd_size(p+at,n-at,NULL,check);
 return extra>0 ? (int)at+extra : extra;
}
static int cinema_size(unsigned input,const uint8_t *p,unsigned n,uint64_t left,struct duration *time,int check) {
 static const unsigned rates[]={48000,44100,32000};
 if (n<UB_DTS_HEADER) return 0;
 if (input==IN_DTS) return dts_size(p,n,left,time,check);
 if (input==IN_THD) {
  unsigned bytes=ub_thd_size(p);
  if (!memcmp(p+4,"\xf8\x72\x6f\xba",4)) {
   if ((p[8]>>4&7)>2) return -1;
   *time=(struct duration){40,p[8]&128 ? 44100 : 48000};
  }
  return bytes<8 ? -1 : (int)bytes;
 }
 unsigned sw=p[0]==0x77, id=p[5^sw]>>3, code=p[4^sw], fs=code>>6, blocks=code>>4&3;
 if (p[sw]!=0x0b || p[1^sw]!=0x77 || fs==3 || id>16 || id==9 || id==10) return -1;
 unsigned size=id<=8 ? ub_ac3_bytes(code&63,fs) : 2*(((p[2^sw]&7u)<<8|p[3^sw])+1);
 if (size<8) return -1;
 *time=(struct duration){id<=8 || blocks==3 ? 1536 : 256*(blocks+1),rates[fs]};
 while (left>=size+6 && size<=8192) {
  if (n<size+6) return 0;
  const uint8_t *q=p+size;
  if (q[0]!=0x0b || q[1]!=0x77 || q[5]>>3<=10 || q[2]>>6!=1) break;
  size+=2*(((q[2]&7u)<<8|q[3])+1);
 }
 return (int)size;
}
static int input_size(unsigned input,const uint8_t *p,unsigned n,uint64_t left,struct duration *time) {
 static const uint32_t rates[13]={96000,88200,64000,48000,44100,32000,24000,22050,16000,12000,11025,8000,7350};
 if (input>=IN_DD) return cinema_size(input,p,n,left,time,0);
 static const uint16_t kbps[2][15]={{0,32,48,56,64,80,96,112,128,160,192,224,256,320,384},
                                    {0,8,16,24,32,40,48,56,64,80,96,112,128,144,160}};
 static const uint16_t layer3[15]={0,32,40,48,56,64,80,96,112,128,160,192,224,256,320};
 if (n<(input==IN_ADTS ? 7u : 3u)) return 0;
 if (input==IN_LOAS) return p[0]!=0x56 || (p[1]&0xe0)!=0xe0 ? -1 : 3+((p[1]&31)<<8|p[2]);
 if (input==IN_ADTS) {
  unsigned f=p[2]>>2&15;
  if (f>=13) return -1;
  *time=(struct duration){1024u*(1+(p[6]&3)),rates[f]};
  unsigned len=(p[3]&3u)<<11|p[4]<<3|p[5]>>5;
  return p[0]!=0xff || (p[1]&0xf6)!=0xf0 || len<7 ? -1 : (int)len;
 }
 unsigned v=p[1]>>3&3, b=p[2]>>4, three=(p[1]&6)==2;
 if (p[0]!=0xff || (p[1]&0xe0)!=0xe0 || (!three && (p[1]&6)!=4) || v==1 || !b || b==15 || (p[2]>>2&3)==3) return -1; /* never free format */
 *time=(struct duration){three && v!=3 ? 576 : 1152,mpeg_hz(p)};
 return (int)ub_clip_div((three && v!=3 ? 72000u : 144000u)*(three && v==3 ? layer3[b] : kbps[v!=3][b]),time->hz,NULL)+(p[2]>>1&1);
}
/* The first frame says how long every frame lasts, and whether it only carries an encoder's tag, which the child's demuxer
 * passes over. The child's answer confirms both (index_label), or the index goes. */
static void index_head(struct ub_aud_raw *r,unsigned input,uint64_t size) {
 struct duration time={0};
 uint8_t p[64];
 uint64_t at=r->io->lead;
 if (at+sizeof p>size || file_read(r,at,sizeof p,p)) return;
 int len=input_size(input,p,sizeof p,size-at,&time);
 if (len<=0) return;
 unsigned one=(p[1]>>3&3)==3, three=(p[1]&6)==2, tag=p[3]>>6==3 ? (one ? 21 : 13) : one ? 36 : 21;   /* behind the side info */
 if (input==IN_MPEG && three && (((!memcmp(p+tag,"Xing",4) || !memcmp(p+tag,"Info",4)) && p[tag+7]&3) || !memcmp(p+36,"VBRI",4))) at+=len;
 index_raw(r,input,time.samples,time.hz,at,size);
}

/* One AU's length from its headers: a decoded raw grammar (input), or
 * AC-3, E-AC-3 and DTS with its ExSS (0). 0 when no header starts here. */
static uint32_t au_bytes(unsigned input,const uint8_t *p,uint32_t n) {
 if (!n) return 0;
 if (!input) input=p[0]==0x0b || p[0]==0x77 ? IN_DD : IN_DTS;
 struct duration time={0};
 int len=input_size(input,p,n,n,&time);
 /* A recording cut inside a DTS core can leave its HD part first.
  * Only a chain of HD units can start a coreless track. */
 if (input==IN_DTS && len>0 && ub_dts_hd(p) && (unsigned)len+4<=n && !ub_dts_hd(p+len)) return 0;
 return len>0 ? (uint32_t)len : 0;
}
/* A DD+ dependent substream (strmtyp 1) belongs to the frame before it:
 * it can continue a chain, never start one. p holds an accepted header. */
static int leads(unsigned input,const uint8_t *p) {
 return input || p[0]!=0x0b || p[5]>>3<=10 || p[2]>>6!=1;
}
/* A copy cut from a recording can start inside a frame. Keep byte 0
 * when its frame leads to another header (or past the probe), else
 * start at the first three chained frames, never at a lone sync. */
static uint32_t chain_start(unsigned input,const uint8_t *p,uint32_t n) {
 uint32_t l=au_bytes(input,p,n);
 if (l && leads(input,p) && (l>=n || au_bytes(input,p+l,n-l))) return 0;
 for (uint32_t s=0;s<n;s++) {
  uint32_t at=s,k=0,len;
  while (k<3 && at<n && (len=au_bytes(input,p+at,n-at))) { at+=len; k++; }
  if (k==3 && leads(input,p+s)) return s;
 }
 return 0;
}

static int close_group(struct ub_aud_raw *r,struct cursor *c) {
 struct raw_index *x=r->index;
 c->in_group=0;
 uint64_t *a=anchor(r,++c->group,1);
 if (!a) return -1;
 *a=c->at; x->known=c->ordinal;
 return 0;
}

/* One physical window of the index's scan. Carried over: a split header, a split TrueHD unit, and a Dolby or DTS frame whose
 * companion's header lies in the next window (x->prefix). */
static int walk_window(struct ub_aud_raw *r) {
 struct raw_index *x=r->index;
 struct cursor *c=&x->scan;
 uint64_t file=walk_end(r), start=c->at+c->have;
 const uint8_t *data;
 int thd=!x->input && x->cbr.kind==UB_AUD_F_THD;
 if (start>=file) return -1;
 uint32_t n=file_window(r,start,file-start,&data);
 if (!n) return -1;
 while (c->at<start+n) {
  uint32_t i=(uint32_t)(c->at+c->have-start), avail=n-i, timing;
  const uint8_t *header=c->have ? x->part : data+i;
  unsigned have=c->have+avail;
  if (c->have) {
   if (have>x->prefix) have=x->prefix;
   memcpy(x->part+c->have,data+i,have-c->have);
  }
  struct duration time={0};
  int size=x->input ? input_size(x->input,header,have,file-c->at,&time) : frame_size(&x->cbr,header,have,file-c->at);
  /* HE-AAC doubles both the sample count and rate. Only their ratio counts. */
  if (size>0 && time.hz && (uint64_t)time.samples*x->hz!=(uint64_t)x->label*time.hz) return -1;
  int more=size>=0 && (!size || (thd && have<(unsigned)size));
  if (more && have<x->prefix && start+n<file) {
   if (!c->have) memcpy(x->part,header,avail);
   c->have=have;
   return 0;
  }
  if (more || size<0 || (unsigned)size>UB_AUD_CARRY_MAX || (unsigned)size>file-c->at) {
   /* Less than one AU of cut frame or padding at the physical end ends
    * the file at the last whole AU. Anything earlier stays an error. */
   if (r->e.size-c->at>=UB_AUD_CARRY_MAX || !c->ordinal) return -1;
   x->end=c->at;
   c->have=0;
   return c->in_group ? close_group(r,c) : 0;
  }
  if (thd && thd_unit(r,x->grid,&x->major,c->ordinal,header,(uint32_t)size,NULL,&timing)) return -1;
  if (c->at+size==file && (x->cbr.kind==UB_AUD_F_DTS || x->cbr.kind==UB_AUD_F_XG))
   x->trim=((31-((header[4]>>2)&31))*15)>>3; /* deficit at 48 kHz, rounded end up */
  /* Companion lookahead can straddle the window after a whole AU.
   * Keep the next header's bytes from the old window, so at+have never precedes start. */
  c->have=c->have>(unsigned)size ? c->have-size : 0;
  if (c->have) memmove(x->part,x->part+size,c->have);
  c->at+=size;
  c->ordinal++;
  if ((++c->in_group==x->stride || c->at==file) && close_group(r,c)) return -1;
 }
 return 0;
}

/* ---------------------------------------------------------------- container bitstreams */

/* The ordinal of the span's first AU from its time T (ticks after AU 0).
 * TrueHD: a major's 16-bit output timing is exact modulo 65536 samples,
 * T only within two roundings. Unwrap, then divide:
 * k = nearest((S*T-75*D)/(75*65536)), N = D+65536*k, g = N/S. */
static int64_t span_ordinal(struct ub_aud_raw *r,int64_t T,const uint8_t *au,uint32_t have) {
 unsigned ticks=r->cbr.au_ticks, spa=r->cbr.fs==4 ? 80 : 40, len;
 uint32_t rem;
 struct ub_thd_frame f;
 if (T<-90 || T>INT64_C(128849018880)) return -1;
 if (r->cbr.kind!=UB_AUD_F_THD) return (int64_t)ub_clip_div((uint64_t)(T<0 ? 0 : T)+(ticks>>1),ticks,NULL);
 len=have<8 ? 0 : ub_thd_size(au);
 if (!len || len>have || ub_thd_read(au,len,r->cbr.structure.u.thd[0],1,&f) || !f.major) return -1;
 int64_t D=(uint16_t)(f.time.output-stream_plan(r)->grid.output), num=(int64_t)spa*T-75*D;
 uint64_t q=ub_clip_div(num<0 ? (uint64_t)-num : (uint64_t)num,75u*65536u,&rem);
 if (2ull*rem==75ull*65536u) return -1;            /* a tie names no wrap */
 q+=2ull*rem>75ull*65536u;
 int64_t N=D+65536*(num<0 ? -(int64_t)q : (int64_t)q);
 uint64_t g=N<0 ? 0 : ub_clip_div((uint64_t)N,spa,&rem);
 return N<0 || rem ? -1 : (int64_t)g;
}

/* One window of r's index: the places a jump can start from, and the file's end. A stop at damage leaves the rest without them. */
static void scan_child(struct ub_aud_raw *r) {
 struct raw_index *x=r->index;
 int good=!walk_window(r), whole=x->scan.at==walk_end(r);
 if (good && !whole && io_now(r->io)-r->drawn_at<IO_DRAFT_MS) return;
 if (!proven(r)) good=whole=0;
 if (good && !whole) return;
 x->stop=1;
 /* Before the child opens, a PCM pick can already have walked to EOF.
  * Only a native plan counts these frames. PCM counts decoded 5 ms units. */
 if (whole && r->published && !stream_plan(r)->decoded) {
  struct ub_aud_plan *p=stream_plan(r);
  LOCK(r->io->audio);
  if (p->res.count==UINT32_MAX) p->res.count=x->known, p->end=(int64_t)x->known*x->cbr.au_ticks-x->trim;
  UNLOCK(r->io->audio);
  ub_aud_wake(r->io->audio->ctl_fd);
 }
 ub_log_line("bdv","audio index frames=%u at=%llu end=%d",x->known,(unsigned long long)x->scan.at,good);
}
/* pct: how far the index is on its way to place at, 0: the way there is known. */
static void waits_set(struct ub_aud_raw *r,uint32_t at,unsigned pct) {
 struct ub_aud_reserve *v=&stream_plan(r)->res;
 LOCK(r->io->audio);
 v->waits=(uint8_t)pct; v->blind=at;
 UNLOCK(r->io->audio);
}
/* aud_mtx held. The pick can prepare at its provisional place until the controller has a fresh record. */
static int64_t film_locked(struct ub_aud_io *io) {
 const struct ub_aud_host *h=&io->audio->host;
 if (h->film_known) io->run.position=h->core.view.x;
 io->cuts=h->moved;
 return io->run.position;
}
static int64_t film(struct ub_aud_io *io) {
 LOCK(io->audio);
 int64_t x=film_locked(io);
 UNLOCK(io->audio);
 return x;
}
/* ---------------------------------------------------------------- the supply */

/* A track's reserve (audio.h) is extended here and nowhere else, whatever the track comes from: its file, a container's cinema
 * track or a decoder's PCM. The bytes go into the ring as they come; every whole unit joins the run. */
static uint32_t ordinal(const struct ub_aud_raw *r,int64_t t) { return t<=0 ? 0 : (uint32_t)ub_clip_div((uint64_t)t,r->cbr.au_ticks,NULL); }
/* Its memory: 0 when it is refused. The turn asks only while a ring is free. */
static int supply_open(struct ub_aud_raw *r) {
 struct ub_aud_reserve *v=&stream_plan(r)->res;
 struct supply *s=&r->supply;
 if (v->mem) return 1;
 if (r->cbr.kind==UB_AUD_F_THD) {
  unsigned minor=ub_thd_minor(r->ref.d[20]>>4), spa=r->cbr.fs==4 ? 80 : 40;
  s->pdr=ub_thd_rate(&r->ref);
  s->restart=ub_clip_div(128*r->ref.len+s->pdr-1,s->pdr,NULL);
  if (s->restart+127*ub_clip_div(128*minor+s->pdr-1,s->pdr,NULL)>128*spa) return 0;
 }
 uint8_t *m=malloc(UB_RES_BYTES+UB_AUD_CARRY_MAX+UB_RES_UNITS*sizeof *v->unit+sizeof *s->fifo);
 if (!m) return 0;
 struct ub_aud_unit *unit=(struct ub_aud_unit *)(void *)(m+UB_RES_BYTES+UB_AUD_CARRY_MAX);
 s->fifo=(struct ub_thd_fifo *)(void *)(unit+UB_RES_UNITS);
 r->io->rings++;
 use_said(r->io);
 LOCK(r->io->audio);
 v->unit=unit; v->mem=m;
 UNLOCK(r->io->audio);
 return 1;
}
static void supply_free(struct ub_aud_raw *r) {
 struct ub_aud_reserve *v=&stream_plan(r)->res;
 LOCK(r->io->audio);
 uint8_t *m=v->mem;
 v->mem=NULL; v->from=v->to=v->hole=UB_RES_NONE;
 UNLOCK(r->io->audio);
 if (m) { free(m); r->io->rings--; use_said(r->io); }
}
/* aud_mtx held: stock has an element of this track open. */
static int reads(struct ub_bdv_audio *a,const struct ub_aud_plan *p) {
 for (unsigned i=0;i<UB_AUD_READERS;i++) if (a->rd[i].open && a->rd[i].plan==p) return 1;
 return 0;
}
/* The run begins anew at unit ord, with the file's byte next. */
static void supply_at(struct ub_aud_raw *r,uint32_t ord,uint64_t next) {
 struct ub_aud_reserve *v=&stream_plan(r)->res;
 struct supply *s=&r->supply;
 s->next=next; s->resume=0; s->in=s->cut=0; s->ord=s->safe=ord; s->major=ord-8; s->cold=1;
 memset(s->fifo,0,sizeof *s->fifo);
 LOCK(r->io->audio);
 v->from=v->to=ord;
 UNLOCK(r->io->audio);
}
static uint32_t supply_room(const struct ub_aud_raw *r) {
 const struct ub_aud_reserve *v=&r->io->plan[r-r->io->raw].res;
 const struct supply *s=&r->supply;
 uint32_t used=s->in-(s->cold || v->from==s->ord ? s->cut : v->unit[v->from&(UB_RES_UNITS-1)].pos);
 return !s->cold && s->ord-v->from>=UB_RES_UNITS-2048 ? 0 : UB_RES_BYTES-used;
}
static void supply_put(struct ub_aud_raw *r,const uint8_t *b,uint32_t n) {
 uint8_t *m=stream_plan(r)->res.mem;
 while (n) {
  uint32_t at=r->supply.in&(UB_RES_BYTES-1), k=UB_RES_BYTES-at<n ? UB_RES_BYTES-at : n;
  memcpy(m+at,b,k);
  if (at<UB_AUD_CARRY_MAX) memcpy(m+UB_RES_BYTES+at,b,k<UB_AUD_CARRY_MAX-at ? k : UB_AUD_CARRY_MAX-at);
  r->supply.in+=k; b+=k; n-=k;
 }
}
/* One TrueHD unit of ordinal g: its rate, grid and majors, and with a FIFO the decoder's input buffer. safe: the last major a
 * silent restart can follow. */
static int thd_unit(struct ub_aud_raw *r,struct ub_thd_grid grid,uint32_t *major,uint32_t g,const uint8_t *au,uint32_t len,struct supply *s,uint32_t *timing) {
 const struct ub_aud_cbr *c=r->index ? &r->index->cbr : &r->cbr;
 struct ub_thd_frame f;
 unsigned spa=c->fs==4 ? 80 : 40;
 if (ub_thd_read(au,len,c->structure.u.thd[0],1,&f)) return -1;
 if (f.major && (f.fs!=c->fs || f.mono!=(c->presentation==1))) return -1;
 uint16_t output=grid.output+spa*g, delay=output-f.time.input;
 if (f.major && f.time.output!=output) return -1;
 *timing=(f.major<<16)|delay;
 if (f.major) {
  if (g && g!=1 && g-*major<8) return -1;
  if (s && f.pdr!=s->pdr) return -1;
  if (s && g && s->fifo->delay+spa>=s->fifo->cost+s->restart) s->safe=g;
  *major=g;
 } else if (!g || g-*major>=UB_THD_SPAN) return -1;
 return s ? ub_thd_push(s->fifo,len,delay,spa,s->pdr) : 0;
}
/* The whole units among the bytes put so far. left: the track's bytes from the first uncut one on (UINT64_MAX: more follow). Less than
 * one unit of cut frame or padding at the end ends the track at its last whole one. 0, or -1: what follows is not its frames. */
static int supply_cut(struct ub_aud_raw *r,uint64_t left) {
 struct ub_aud_plan *p=stream_plan(r);
 struct ub_aud_reserve *v=&p->res;
 struct supply *s=&r->supply;
 int thd=r->cbr.kind==UB_AUD_F_THD, end=0, bad=0, first=s->cold;
 unsigned trim=0;
 uint32_t was=s->ord;
 while (!end && left) {
  if (!s->cold && s->ord-(first ? s->head : v->from)>=UB_RES_UNITS-1) break;   /* the rest is cut when its reader has gone on */
  uint32_t have=s->in-s->cut, timing=0x10000;
  const uint8_t *au=v->mem+(s->cut&(UB_RES_BYTES-1));
  int size=have ? frame_size(&r->cbr,au,have,left) : 0;
  if (size>=0 && (!size || (uint32_t)size>have) && left>have) break;
  if (size<=0 || (uint32_t)size>have || size>(int)UB_AUD_CARRY_MAX) {
   if (left>=UB_AUD_CARRY_MAX || !s->ord) bad=1; else end=1;
   break;
  }
  if (thd && s->cold) {   /* a decoder starts at a major */
   if (size<8 || memcmp(au+4,"\xf8\x72\x6f\xba",4)) { s->cut+=size; s->ord++; left-=left==UINT64_MAX ? 0 : (uint32_t)size; continue; }
   s->major=s->ord-8; s->safe=s->ord;
  }
  if (thd && thd_unit(r,p->grid,&s->major,s->ord,au,(uint32_t)size,s,&timing)) { bad=1; break; }
  if (s->cold) first=1, s->cold=0, s->head=s->ord;
  if (left==(uint32_t)size && (r->cbr.kind==UB_AUD_F_DTS || r->cbr.kind==UB_AUD_F_XG)) trim=((31-((au[4]>>2)&31))*15)>>3;
  v->unit[s->ord&(UB_RES_UNITS-1)]=(struct ub_aud_unit){s->cut,timing,(uint32_t)size};
  s->cut+=size; s->ord++;
  if (left!=UINT64_MAX) left-=(uint32_t)size;
 }
 if (!left) end=1;
 if (r->lane) r->lane->made+=(uint64_t)(s->ord-was)*r->cbr.au_ticks;
 LOCK(r->io->audio);
 if (first && !s->cold) v->from=v->to=s->head;
 if (!s->cold) v->to=thd && !end ? s->safe : s->ord;
 if (end) { v->count=s->ord; p->end=(int64_t)s->ord*r->cbr.au_ticks-trim; }
 UNLOCK(r->io->audio);
 return -bad;
}
/* One step of r's supply towards place at, for each kind of track. move: there is no run there yet, it is begun. 0: it cannot be had.
 * From a file: one window. Where the way to the place is not known yet, one window of the file's index is the step (waits: percent). */
static int fill_file(struct ub_aud_raw *r,uint32_t at,int move) {
 struct supply *s=&r->supply;
 struct raw_index *x=r->index;
 uint64_t end=x ? walk_end(r) : r->cbr.data_off+r->cbr.count*r->cbr.au_bytes;
 if (move) {
  if (!x) supply_at(r,at,ub_aud_cbr_off(&r->cbr,at));
  else {
   if (at>=x->known) {
    if (x->stop) return 0;   /* behind the index's damage */
    waits_set(r,at,1+(unsigned)ub_clip_div((uint64_t)x->known*98,at+1,NULL));
    scan_child(r);
    return 1;
   }
   uint32_t g=(uint32_t)ub_clip_div(at,x->stride,NULL);
   if (r->cbr.kind==UB_AUD_F_THD && g) g--;
   uint64_t *a=anchor(r,g,0);
   if (!a) return 0;
   waits_set(r,at,0);
   supply_at(r,g*x->stride,*a);
  }
 }
 if (s->next<end) {
  const uint8_t *q;
  uint32_t room=supply_room(r), n=file_window(r,s->next,end-s->next<room ? end-s->next : room,&q);
  if (!n || !proven(r)) return 0;
  supply_put(r,q,n);
  s->next+=n;
 }
 return !supply_cut(r,end-s->next+(s->in-s->cut));
}
/* A held run already occupies the byte ring. Advance only time until its first
 * slot is reached. At most one second per turn, as for packets with sound. */
static int fill_gap(struct ub_aud_raw *r) {
 struct supply *s=&r->supply;
 struct ub_aud_reserve *v=&stream_plan(r)->res;
 uint32_t stop=s->ord+ub_clip_div(90000,r->cbr.au_ticks,NULL);
 s->cold=0;
 while (s->ord<s->resume && s->ord<stop)
  v->unit[s->ord++&(UB_RES_UNITS-1)]=(struct ub_aud_unit){.pos=s->cut};
 LOCK(r->io->audio); v->to=s->ord; UNLOCK(r->io->audio);
 if (s->ord<s->resume) return 1;
 s->resume=0;
 return !supply_cut(r,s->resume_eof ? s->in-s->cut : UINT64_MAX);
}
/* A container's cinema track: a continuous run of packets, up to a second. */
static int fill_coded(struct ub_aud_raw *r,uint32_t at,int move) {
 struct lane *l=r->lane;
 struct supply *s=&r->supply;
 uint8_t *b=l->bus.bytes+24;
 unsigned ticks=r->cbr.au_ticks;
 int64_t slack=(r->cbr.kind==UB_AUD_F_THD ? UB_THD_SPAN : 1)*(int64_t)ticks+90, T=0, from;
 if (move) supply_at(r,at,0);
 if (s->resume) return fill_gap(r);
 int cold=s->cold && s->in==s->cut;
 from=(int64_t)s->ord*ticks;
 if (cold) from=from>slack ? from-slack : 0;
 uint32_t base=s->in, got=0, room=supply_room(r);
 if (room>SPAN_ROOM) room=SPAN_ROOM;
 as_put(b,from); as_put(b+8,from+90000+(cold ? slack : 0)); ub_bus_put32(b+16,room);
 ub_bus_put16(b+20,r->cbr.kind==UB_AUD_F_THD ? 0 : ticks); b[22]=cold;
 int n=stream_call(r,AS_CODED,AS_CODED_REQUEST,0,1);
 unsigned flags,count,len;
 for (;;) {
  if (n<AS_CODED_HEADER || ub_bus_get32(b)!=got) return 0;
  flags=b[12]; count=b[13]; len=ub_bus_get16(b+14);
  if ((unsigned)n!=AS_CODED_HEADER+len+2*count || len>AS_CHUNK || len>room-got ||
      (got && as_u64(b+4)!=(uint64_t)T) || (!(flags&AS_LAST) && (flags || count || len!=AS_CHUNK))) return 0;
  T=as_u64(b+4);
  supply_put(r,b+AS_CODED_HEADER,len);
  got+=len;
  if (flags&AS_LAST) break;
  n=stream_answer(r,AS_CODED,0);
 }
 l->busy=0;
 int eof=flags&AS_EOF, gap=flags&AS_GAP;
 if (flags>15 || !!(flags&AS_TIMED)!=!!count || (gap && (!count || cold)) || (!got && (!eof || count))) return 0;
 uint8_t *mem=stream_plan(r)->res.mem;
 int64_t g=s->ord, tolerance=90;
 if (got && (T< -90 || T>INT64_C(128849018880))) return 0;
 if (got && (cold || gap)) g=span_ordinal(r,T,mem+(base&(UB_RES_BYTES-1)),got);
 if (count) tolerance=ticks/2+180;   /* as the child counts */
 if (got && (g<0 || T<g*ticks-tolerance || T>g*ticks+tolerance)) goto timing_changed;
 if (count) {
  /* No gap becomes visible until every packet is one whole AU. A count
   * alone would miss two AUs in one packet followed by a split AU. */
  if (r->cbr.kind==UB_AUD_F_THD || count>AS_PACKETS || base!=s->cut || (!cold && g<s->ord)) return 0;
  const uint8_t *sizes=b+AS_CODED_HEADER+len;
  uint32_t pos=0;
  for (unsigned i=0;i<count;i++) {
   unsigned bytes=ub_bus_get16(sizes+2*i);
   uint8_t *au=mem+((base+pos)&(UB_RES_BYTES-1));
   if (!bytes || bytes>UB_AUD_CARRY_MAX || bytes>got-pos) return 0;
   if (frame_size(&r->cbr,au,bytes,eof ? got-pos : UINT64_MAX)!=(int)bytes) {
    /* Keep whole frames before an incompatible join, never an unproved gap. */
    if (pos && !gap && g<=s->ord) {
     s->ord=(uint32_t)g; s->in=base+pos;
     supply_cut(r,UINT64_MAX);
    }
    return 0;
   }
   if (!i && (gap || g>s->ord) && prepare_unit(r,au,bytes)) return 0;
   pos+=bytes;
  }
  if (pos!=got) return 0;
  if (g>s->ord) {
   s->resume=(uint32_t)g; s->resume_eof=!!eof;
   return fill_gap(r);
  }
 }
 s->ord=(uint32_t)g;
 if (!supply_cut(r,eof ? s->in-s->cut : UINT64_MAX)) return 1;
timing_changed:
 ub_log_line("bdv","audio coded timing changed rev=%u t90=%lld: choose PCM",l->revision,(long long)T);
 return 0;
}
/* A decoder's PCM: the second it has just decoded. */
static int fill_pcm(struct ub_aud_raw *r,uint32_t at,int move) {
 struct lane *l=r->lane;
 struct supply *s=&r->supply;
 unsigned au=r->cbr.au_bytes;
 if (move) {
  unsigned pct=scan_pct(r,(int64_t)at*450);
  waits_set(r,at,pct);
  if (pct) { scan_child(r); return 1; }
  supply_at(r,at,0);
 }
 int ok=stream_pcm(r,(uint64_t)s->ord*au,0);
 uint32_t to=ok ? (uint32_t)ub_clip_div((uint64_t)l->hi+(l->end && l->hi==l->end ? 449 : 0),450,NULL) : 0;
 while (ok && s->ord<to) {
  uint32_t n=(uint32_t)ub_clip_div(AS_PART,au,NULL), room=(uint32_t)ub_clip_div(supply_room(r),au,NULL);
  if (n>to-s->ord) n=to-s->ord;
  if (n>room) n=room;
  if (!n) break;
  ok=stream_pcm(r,(uint64_t)s->ord*au,n*au);
  if (!ok) break;
  supply_put(r,l->bus.bytes+24+36,n*au);
  ok=!supply_cut(r,UINT64_MAX);
 }
 if (ok && l->end) {
  struct ub_aud_plan *p=stream_plan(r);
  LOCK(r->io->audio);
  p->end=l->end; p->res.count=(uint32_t)ub_clip_div(l->end+449,450,NULL);
  UNLOCK(r->io->audio);
 }
 return ok;
}
/* The run remembers the place it is begun for: when the file has nothing from there up to its first unit, that is a gap, silent, and no
 * reason to begin again. So the same place is never begun twice. */
static int supply_fill(struct ub_aud_raw *r,uint32_t at,int move) {
 if (move) { LOCK(r->io->audio); stream_plan(r)->res.hole=at; UNLOCK(r->io->audio); }
 if (!supply_open(r) || (stream_plan(r)->decoded && !r->lane)) return 0;
 return !r->lane ? fill_file(r,at,move) : r->coded ? fill_coded(r,at,move) : fill_pcm(r,at,move);
}

/* aud_mtx held. The next track follows the film (at x) until its first START. Its run has UB_RES_READY of film to catch up, and half of
 * that whenever it had. Only an overtake in the same run earns a head start or counts towards refusal. */
static void supply_chase(struct ub_aud_raw *r,int64_t x) {
 struct ub_aud_plan *p=stream_plan(r);
 struct ub_aud_reserve *v=&p->res;
 uint32_t film=ordinal(r,x-p->d90-UB_RES_BEHIND), ready=ub_clip_div(UB_RES_READY,r->cbr.au_ticks,NULL);
 int run=v->from!=UB_RES_NONE && v->cuts==r->io->cuts;
 if (v->cuts!=r->io->cuts) {   /* another place: the head start was for the last one, and so is a run that does not reach here */
  v->cuts=r->io->cuts; v->lead=0;
  if (v->from!=UB_RES_NONE && (film<v->hole || (int64_t)film-v->to>ready)) v->from=v->to=UB_RES_NONE;
 }
 v->at=run && film<v->from ? v->from : film;   /* begun ahead of the film: it will come */
 if (!run) v->due=v->at+ready;
 else if (v->at<=v->to) v->due=v->to+ready/2;
 else if (r->io->audio->stock->off_speed()) v->due=v->at+ready;   /* a film that is wound on says nothing about the track */
 else if (v->at>=v->due) {
  if (++v->outrun>=UB_RES_TRIES) v->broken=1;
  v->lead=v->at-v->to+ready;
  v->from=v->to=UB_RES_NONE;
 }
 if (v->from==UB_RES_NONE && v->at<v->count && v->lead<v->count-v->at) { v->at+=v->lead; v->due=v->at+ready; }
}
/* aud_mtx held. What this track is owed: -1 nothing, else how urgent it is (0 first). Until its first START a track follows the film;
 * from then on it is owed only while stock reads it. It is owed while its run neither reaches the track's end nor is full
 * (UB_RES_FULL ahead, or the ring) - and never behind a step that gained nothing (broken), until stock starts it anew.
 * 0: it is read and has less than UB_RES_READY; 1: the next track, which the film has overtaken; 2: what its decoder asks for next is in
 * memory already, and another track's reads would throw it away; 3: the next track, until it is ready; 4: whatever is owed besides.
 * Every other turn (io->turn) belongs to a pick: then 2 waits as well, and so does 0 with UB_AUD_SPARE in memory, or after UB_AUD_POOR of
 * silence. A searching track also yields, unless the pick waits for that very index. move: the place lies outside the run. */
static int supply_owed(struct ub_aud_raw *r,int64_t x,int *move) {
 struct ub_aud_io *io=r->io;
 struct ub_aud_plan *p=stream_plan(r);
 struct ub_aud_reserve *v=&p->res;
 int live=p->ref && !p->failed && !p->muted, next=live && !v->starts;
 if (next) supply_chase(r,x);
 if (v->at==UB_RES_NONE) return -1;   /* started, not read yet: what is there may be just what is asked for */
 /* A place just past the run is reached by going on: a new start could stay behind the film for ever. */
 int in=v->mem && v->from!=UB_RES_NONE && v->at>=v->hole && ((int64_t)v->at-v->to)*r->cbr.au_ticks<=(int64_t)UB_RES_READY;
 /* A run that is left is closed here: a reader that comes back must not find what the next step overwrites. */
 if (!in || v->at>=v->from) v->from=v->hole=in && v->at<v->to ? v->at : v->to;
 uint32_t ahead=in ? (v->to-v->from)*r->cbr.au_ticks : 0;
 int owes=live && !v->broken && (next || reads(io->audio,p)) && v->at<v->count &&
          !(in && (v->to>=v->count || ahead>=UB_RES_FULL || supply_room(r)<IO_WINDOW+UB_AUD_CARRY_MAX));
 if (in) v->waits=0;
 if (v->owes && !owes) io_wake(io->audio->ctl_fd);
 v->owes=(uint8_t)owes;
 *move=!in;
 if (!owes || (!v->mem && io->rings>=UB_RES_RINGS)) return -1;
 /* Only scheduling. index_take still verifies the file and drive before any reuse. */
 int same=v->waits && (io->state==J_QUEUED || io->state==J_RUN) && io->want.size==r->e.size &&
          io->want.path_len==r->hold_len && !memcmp(io->want.path,r->hold_path,r->hold_len);
 if (same) io->wait=v->waits;
 int spare=io->turn && ((v->waits && !same) || ahead>=UB_AUD_SPARE || v->silent>=UB_AUD_POOR);
 return ahead>=UB_RES_READY ? (at_hand(r) && !io->turn ? 2 : 4) : next ? (v->outrun ? 1 : 3) : spare ? 4 : 0;
}
/* What a step has read, decoded or learnt so far. A window of the index that ends inside a frame's header has moved only have: a
 * fragment of the file can end there. */
static uint64_t supply_gain(const struct ub_aud_raw *r) {
 const struct raw_index *x=r->index;
 return r->supply.next+r->supply.in+r->supply.ord+(x ? x->scan.at+x->scan.have : 0);
}
/* The most urgent step that is owed, up to last. A step gains something, learns the track's end, or its run is broken there: so no step
 * comes twice for nothing, and with nothing owed the worker sleeps. 1: a step was taken or a ring came back. */
static int supply_turn(struct ub_bdv_audio *a,unsigned last) {
 struct ub_aud_io *io=a->io;
 struct ub_aud_raw *best=NULL;
 unsigned rank=last+1;
 int move=0;
 LOCK(a);   /* keep the move decision and its place together across START and cancel */
 int64_t x=film_locked(io);
 for (unsigned i=0;i<UB_AUD_PLANS;i++) {
  struct ub_aud_raw *r=io->raw+i;
  struct ub_aud_plan *p=io->plan+i;
  int m=0;
  if (!r->published || (r->lane && r->lane->busy)) continue;
  int back=(!p->ref || p->failed || p->muted) && p->res.mem && !p->res.read, k=supply_owed(r,x,&m);
  if (back) { UNLOCK(a); supply_free(r); return 1; }
  if (k>=0 && (unsigned)k<rank) { rank=k; best=r; move=m; }
 }
 if (!best) { UNLOCK(a); return 0; }
 struct ub_aud_reserve *v=&stream_plan(best)->res;
 uint32_t at=v->at, starts=v->starts;
 if (move) v->from=v->to=UB_RES_NONE;
 UNLOCK(a);
 if (move) best->supply.next=best->supply.in=best->supply.ord=0;
 uint64_t was=supply_gain(best);
 int gained=supply_fill(best,at,move) && supply_gain(best)!=was;
 if (best->lane && (best->lane->busy || best->lost)) stream_close(best);
 LOCK(a);
 const struct ub_aud_plan *p=stream_plan(best);
 int broken=!gained && v->at<v->count && (v->to==UB_RES_NONE || v->to<v->count) && v->starts==starts && p->ref && !p->failed && !p->muted;
 if (broken) { v->broken=1; ub_ah_changed(&a->host); }
 wake_readers(a,p);
 UNLOCK(a);
 if (broken) ub_log_line("bdv","audio nothing more ticket=%u from unit %u, asked for %u",best->ticket,best->supply.ord,at);
 io_wake(a->ctl_fd);
 return 1;
}
/* What is left of the stick: the index of a live track goes on, the newest first. */
static int scan_turn(struct ub_bdv_audio *a) {
 struct ub_aud_io *io=a->io;
 struct ub_aud_raw *best=NULL;
 for (unsigned i=0;i<UB_AUD_PLANS;i++) {
  struct ub_aud_raw *r=io->raw+i;
  if (!r->published || !r->index || r->index->stop) continue;
  LOCK(a);
  int run=io->plan[i].ref && !io->plan[i].failed && !io->plan[i].muted;
  UNLOCK(a);
  if (run && (!best || r->ticket>best->ticket)) best=r;
 }
 if (best) scan_child(best);
 return best!=NULL;
}

enum { S_CHOICE=-77 };
/* The one admission gate (qual.h): the stream's tuple has a qualified entry, and the plan's silence is that entry's
 * generator, its reference built from the structure the probe read and the AU it read it from (head: AU 0). */
static int qualified(struct ub_aud_io *io,const uint8_t *head) {
 struct ub_aud_raw *r=io->r;
 struct ub_aud_cbr *c=&r->cbr;
 struct ub_aud_tuple t;
 const struct ub_aud_qual *q;
 struct ub_aud_sil sh;
 ub_aud_cbr_tuple(c, &t);
 if (!(q = ub_aud_qual_find(&t, 0)) || ub_aud_silence_ref(q->gen, &c->structure, head, c->au_bytes, &r->ref)) {
  ub_log_line("bdv","audio refused ticket=%u coding=%x %s",io->run_ticket,c->coding,
              q ? "no matching silence" : "unqualified layout or rate");
  return UB_AUD_ADM_UNQUALIFIED;
 }
 /* its silence shares the file's frame grid, and the FILL window covers the longest time between two AUs that carry
  * the whole description (otherwise a segment could begin inside a stretch its neighbour turned into silence) */
 if (ub_aud_silence_shape(&r->ref, &sh) || sh.dur != c->au_ticks || sh.span > (c->coding==0x83 ? UB_THD_EDGE : UB_AUD_FILL_EDGE) ||
     !sh.len || sh.len > UB_AUD_CARRY_MAX) return UB_AUD_ADM_UNQUALIFIED;
 return UB_AUD_ADM_OK;
}
/* AU 0 of a native file (n bytes of head, size bytes to its end): its grammar in r->cbr and its reference in r->ref,
 * or why it is refused. coding: the family its suffix or its container names (0: WAV or AC-3). */
static int coded_head(struct ub_aud_io *io,const uint8_t *head,uint32_t n,uint64_t size,unsigned coding) {
 struct ub_aud_cbr *c=&io->r->cbr;
 struct ub_aud_struct key;
 unsigned core=coding==0x82 && n>=UB_DTS_HEADER ? (unsigned)ub_dts_key(head,&key) : 0;
 unsigned first=0;
 if (core && n>=core+9) {
  const uint8_t *e=head+core;
  if (n>=core+1+(((e[5]<<3)|(e[6]>>5))&255)) first=ub_xg_size(head,e);
 }
 if (coding==0x83) {
  struct ub_thd_frame f;
  if (n<8 || (first=ub_thd_size(head))>n || ub_thd_read(head,first,0,0,&f)) {
   ub_log_line("bdv","audio refused ticket=%u unsupported TrueHD major, bed or rate",io->run_ticket);
   return UB_AUD_ADM_FORMAT;
  }
  *c=(struct ub_aud_cbr){.kind=UB_AUD_F_THD,.coding=0x83,.fs=f.fs,.presentation=f.mono ? 1 : f.sub==1 ? 3 : 6,
      .st={.stream_type=0x83,.sid=0xfd,.ext=0x72},.au_ticks=UB_THD_TICKS,.au_bytes=first,
      .structure={.coding=0x83,.u.thd={f.sub,0,0,(f.fs==4) | f.mono*2}}};
 } else if (first) {
  *c=(struct ub_aud_cbr){.kind=UB_AUD_F_XG,.coding=0x86,
      .st={.stream_type=0x86,.sid=0xfd,.ext=0x71,.ext2=0x72},
      .au_ticks=UB_DTS_TICKS,.au_bytes=UB_AUD_CARRY_MAX,.count=512};
  struct ub_aud_xll header;
  if (first>n || first>UB_AUD_CARRY_MAX || ub_xg_read(head,first,&c->structure,&header)) {
   ub_log_line("bdv","audio refused ticket=%u unsupported DTS-HD frame or XLL layout",io->run_ticket);
   return UB_AUD_ADM_FORMAT;
  }
  c->st.split=header.core; c->channels=header.channels;
  c->presentation=header.channels==1 ? 1 : header.channels==2 ? 3 : 6;
  c->fs=header.rate==13 ? 4 : 1;
  if (!fits(io,c)) return UB_AUD_ADM_FORMAT; /* four seconds at the maximum size */
  c->count=0;
  c->au_bytes=first;
 } else {
  int why=ub_aud_cbr_probe(head,n,size,c);
  if (why || c->au_bytes>UB_AUD_CARRY_MAX) {
   const char *reason=why==UB_AUD_CBR_SHORT ? "incomplete frame" :
                      why==UB_AUD_CBR_UNKNOWN ? "unknown raw stream" :
                      "unsupported layout, rate or frame header";
   ub_log_line("bdv","audio refused ticket=%u %s",io->run_ticket,reason);
   return UB_AUD_ADM_FORMAT;
  }
  /* The suffix gates installation for a family. Only the AU supplies the BD coding. */
  if (coding != (c->kind==UB_AUD_F_DTS ? 0x82 : c->kind==UB_AUD_F_EAC3 ? 0x84 : 0)) return UB_AUD_ADM_FORMAT;
  if (c->kind==UB_AUD_F_LPCM && !fits(io,c)) return UB_AUD_ADM_FORMAT;
 }
 return qualified(io,head);
}
/* The frame index of a coded file that starts at byte s, for its own route or its child's seeks: another plan's of the
 * same file, else a new one. 0: no room. */
static int index_open(struct ub_aud_raw *r,uint32_t s) {
 const struct ub_aud_cbr *c=&r->cbr;
 int dts=c->kind==UB_AUD_F_DTS || c->kind==UB_AUD_F_XG;
 if (index_take(r) ||
     index_start(r,dts ? 96 : ub_clip_div(89999,c->au_ticks,NULL)+1,
                 dts ? c->st.split+UB_XG_HS : c->kind==UB_AUD_F_THD ? UB_THD_MAX : 4102,s)) return 1;
 index_drop(r);
 return 0;
}
/* Why a track of r's family, chosen as the original, has to play as PCM here (UB_AI_AUTO_*), or 0. */
static unsigned auto_pcm(struct ub_aud_io *io) {
 struct ub_aud_raw *r=io->r;
 const struct ub_aud_cbr *c=&r->cbr;
 const char *why="sync file";
 if (!r->lane) ub_aud_sink_ask(&io->sink);   /* the child's start has just asked */
 r->form=(uint8_t)ub_aud_sink_form(&io->sink);
 r->acts=ub_aud_channels(c)>2 ? UB_FORM_STEREO : 0;   /* while the original plays: what its PCM would be. A child's PCM states its own */
 unsigned out=ub_ai_sync_pcm(&io->run.edit) ? UB_AI_AUTO_PCM|UB_AI_AUTO_FILE : 0;
 if (!out && (c->coding==0x83 || (c->coding==0x84 && c->structure.u.eac3[4]!=UB_DD_PAIR))) {
  /* every other format has a core or a form that each output takes */
  r->asked=1; r->coding=c->coding; r->fs=c->fs; r->asked_at=io->events; r->mixed=!!io->audio->stock->mixes();
  if (!ub_aud_sink_takes(&io->sink,io->audio->stock,c->coding,c->fs,&why)) out=UB_AI_AUTO_PCM;
  ub_log_line("bdv","audio output ticket=%u coding=%x fs=%u original=%d: %s",io->run_ticket,c->coding,c->fs,!out,why);
 } else if (out) ub_log_line("bdv","audio output ticket=%u coding=%x fs=%u original=0: %s",io->run_ticket,c->coding,c->fs,why);
 return out;
}
/* The controller learns what the admission waits for. */
static void tell(struct ub_aud_io *io,unsigned wait) {
 LOCK(io->audio);
 int woke=io->wait!=wait;
 io->wait=(uint8_t)wait;
 UNLOCK(io->audio);
 if (woke) io_wake(io->audio->ctl_fd);
}
/* The original is refused. PCM, chosen or automatic, still needs a whole first frame of the
 * named family, the checksum it carries (Dolby, DTS-HD) and a following header unless this is the end. */
static int cinema_pcm(struct ub_aud_raw *r,const uint8_t *p,unsigned n,uint64_t size,unsigned coding) {
 unsigned input=coding==0x82 ? IN_DTS : coding==0x83 ? IN_THD : IN_DD;
 struct duration time={0}, next={0};
 int len=cinema_size(input,p,n,size,&time,1);
 if (len<=0 || (unsigned)len>n || !time.hz || (input==IN_DD && !leads(0,p))) return 0;
 if (size>(unsigned)len && cinema_size(input,p+len,n-len,size-len,&next,0)<=0) return 0;
 if (input==IN_DD) {
  unsigned sw=p[0]==0x77, crc=0;
  if ((p[5^sw]>>3>8)!=(coding==0x84)) return 0;
  for (unsigned i=2;i<(unsigned)len;i++) crc=ub_aud_crc(p+(i^sw),1,0x8005,16,crc);
  if (crc) return 0;
 }
 index_raw(r,input,time.samples,time.hz,r->io->lead,r->e.size);
 return 1;
}
static int step_probe(struct ub_aud_io *io) {
 struct ub_aud_raw *r = io->r;
 struct ub_aud_cbr *c = &r->cbr;
 struct ub_sha256 h;
 char hex[65];
 uint32_t n = io->run.size < UB_AUD_PROBE_BYTES ? (uint32_t)io->run.size : UB_AUD_PROBE_BYTES, i, k;
 if (file_read(r, 0, n, io->head)) return UB_AUD_ADM_STICK;
 ub_sha256_init(&h);
 ub_sha256_feed(&h, io->head, n);
 ub_sha256_end(&h, hex);
 for (i = 0; i < 32u; i++) {
  uint8_t b = 0;
  for (k = 0; k < 2u; k++) { char x = hex[2u * i + k]; b = (uint8_t)(b << 4 | (uint8_t)(x <= '9' ? x - '0' : x - 'a' + 10)); }
  io->sha[i] = b;
 }
 if (io->run.sha_known && memcmp(io->sha, io->run.sha, 32)) return UB_AUD_ADM_CHANGED;
 /* Only the coded family is selected by suffix. */
 unsigned coding = ub_ai_filter_coding(io->run.path,io->run.path_len);
 int own=ub_ai_decode(io->run.path,io->run.path_len), raw=ub_ai_elementary(io->run.path,io->run.path_len), pcm=io->run.pcm;
 r->autopcm=r->asked=r->channels=r->acts=0;
 r->edit=io->run.edit; r->ticket=io->run_ticket;
 /* A coded stream that does not start on a frame starts at its first
  * chain of whole frames (AC-3, E-AC-3, DTS), natively and decoded to PCM
  * alike: the child opens it there. The child's own files, WAV, TrueHD and
  * aligned files keep byte 0. */
 uint32_t s=own || coding==0x83 || (n>=4 && (ub_wav_riff(io->head) || !memcmp(io->head,"riff",4))) ? 0 : chain_start(0,io->head,n);
 if (s) ub_log_line("bdv","audio start ticket=%u at byte %u",io->run_ticket,s);
 unsigned input=own ? raw_input(io->run.path,io->run.path_len) : 0;
 io->lead=input ? (uint32_t)raw_start(input,io->head,io->run.size) : s;   /* only a child reads it */
 if (input && input!=IN_LOAS) index_head(r,input,io->run.size);
 if (!own && (raw || !pcm)) {
  int why=coded_head(io,io->head+s,n-s,io->run.size-s,coding);
  if (why && raw && cinema_pcm(r,io->head+s,n-s,io->run.size-s,coding)) {
   if (!pcm) r->autopcm=UB_AI_AUTO_PCM|UB_AI_AUTO_FILE|UB_AI_AUTO_TRACK;
   memset(c,0,sizeof *c);
   io->run.pcm=1;
   return S_MORE;
  }
  if (!pcm && why) return why;
  if (!why) r->channels=(uint8_t)ub_aud_channels(c);
  if (why || c->kind==UB_AUD_F_LPCM) raw=0;   /* a head only the child reads, or a WAV under another name */
  if (!pcm && raw) r->autopcm=(uint8_t)auto_pcm(io);
  int index=raw && index_open(r,s);
  if (!pcm && !r->autopcm) return index || !raw ? UB_AUD_ADM_OK : UB_AUD_ADM_BUSY;
  /* Played as PCM: the file's own index finds the child's seek points. Without one the child seeks alone. */
  if (!index) ub_log_line("bdv","PCM without an index ticket=%u",io->run_ticket);
  memset(c,0,sizeof *c);
  io->run.pcm=1;
 }
 return S_MORE;
}
/* The index reaches the film's place before any decoder is asked for. The film goes on meanwhile. */
static int step_scan(struct ub_aud_io *io) {
 unsigned pct=scan_pct(io->r,film(io));
 tell(io,pct);
 if (pct) scan_child(io->r);
 return pct ? S_STAY : S_MORE;
}
/* The decoder's first second, before anything is promised: a place it cannot give is the admission's answer. */
static int first_fill(struct ub_aud_raw *r) {
 struct ub_aud_io *io=r->io;
 struct ub_aud_plan *p=stream_plan(r);
 struct ub_thd_frame f;
 int64_t t=film(io)-(r->coded ? io->d90 : 0)-UB_RES_BEHIND;
 p->grid=(struct ub_thd_grid){0};
 if (r->cbr.kind==UB_AUD_F_THD) {
  if (ub_thd_read(io->head,r->cbr.au_bytes,r->cbr.structure.u.thd[0],1,&f)) return 0;
  p->grid=f.time;
 }
 uint32_t at=ordinal(r,t);
 p->res.cuts=io->cuts;
 p->res.due=at+ub_clip_div(UB_RES_READY,r->cbr.au_ticks,NULL);   /* as every run of a track on its way: supply_chase */
 return supply_fill(r,at,1);
}
/* The child's part: a decoder and a reserve of its own, as soon as one of each is free. */
static int step_lane(struct ub_aud_io *io) {
 struct ub_aud_raw *r=io->r;
 struct ub_aud_cbr *c=&r->cbr;
 tell(io,0);
 if (!r->lane && (!lane_free(io) || io->rings>=UB_RES_RINGS)) return S_IDLE;
 r->edit=io->run.edit;   /* a chosen track brings its own */
 ub_aud_sink_ask(&io->sink);   /* at every start: a change of the HDMI(SUB) row in Setup sends no event */
 r->form=(uint8_t)ub_aud_sink_form(&io->sink);
 if (!r->asked) r->asked_at=io->events;
 int ok=stream_open(r);
 if (ok==2) return S_CHOICE;
 if (ok==-E2BIG) return UB_AUD_ADM_TRACK_LIMIT;
 if (ok==3) {                              /* a container's cinema track: AU 0 */
  int why=coded_head(io,io->head,io->au,io->au,io->au_coding);
  if (!why) r->autopcm=(uint8_t)auto_pcm(io);
  if (!why && !r->autopcm) {
   r->coded=1;
   ok=first_fill(r);
   if (ok) return UB_AUD_ADM_OK;
   r->coded=0;
  }
  if (r->lost) return UB_AUD_ADM_STICK;
  /* The same child answers again, for PCM. The original cannot be played from here (a first unit no output rule
   * covers, a timing break in front of this place): it is the file, not the outputs, so nothing asks again. */
  if (!r->autopcm) {
   r->autopcm=UB_AI_AUTO_PCM|UB_AI_AUTO_FILE|(why ? UB_AI_AUTO_TRACK : 0);
   ub_log_line("bdv","audio original refused ticket=%u why=%d: PCM",io->run_ticket,why);
  }
  index_drop(r);
  supply_free(r);
  if (r->lane) r->lane->end=0;
  memset(c,0,sizeof *c);
  io->run.pcm=1;
  if (!io->run.token) io->run.token=ub_ai_token(io->tracks.row[0]);
  ok=stream_open(r);
 }
 if (r->hung) return UB_AUD_ADM_STICK;
 if (ok!=1 || !fits(io,c)) return UB_AUD_ADM_FORMAT;
 int why=qualified(io,io->head);
 if (!why && !first_fill(r)) why=r->hung ? UB_AUD_ADM_STICK : UB_AUD_ADM_FORMAT;
 if (why) return why;
 ub_log_line("bdv","PCM ready rev=%u end90=%lld ch=%u fs=%u form=%u",r->lane->revision,(long long)r->lane->end,c->channels,c->fs,r->form&r->acts);
 return UB_AUD_ADM_OK;
}

/* The running admission's end: a plan with one reference for the request, or its slot back. */
static void finish(struct ub_bdv_audio *a, int why) {
 struct ub_aud_io *io = a->io;
 struct ub_aud_raw *r = io->r;
 struct ub_aud_plan *p = r ? &io->plan[r - io->raw] : 0;
 if (why == UB_AUD_ADM_OK) {
  const uint8_t *u = r->cbr.kind==UB_AUD_F_THD ? r->cbr.structure.u.thd : r->cbr.structure.u.eac3;
  /* TrueHD with four substreams carries objects; an independent E-AC-3 frame names its JOC bit, and
   * the admission refuses JOC in a 7.1 pair, so a pair is known to carry none */
  uint8_t objects = r->cbr.kind==UB_AUD_F_THD ? UB_AI_OBJECTS_KNOWN|(u[0]>=4) : r->cbr.kind==UB_AUD_F_EAC3 ?
                    UB_AI_OBJECTS_KNOWN|(u[4]==1) : r->cbr.kind==UB_AUD_F_XG ? UB_AI_DTS_HD : r->cbr.kind==UB_AUD_F_LPCM ? UB_AI_PCM : 0;
  objects|=r->autopcm;
  if (r->form&r->acts&UB_FORM_STEREO) objects|=UB_AI_FOLD;
  struct ub_aud_reserve res = p->res;
  struct ub_thd_frame f;
  *p = (struct ub_aud_plan){ .pooled = 1, .res = res, .end = p->end, .ticks = (uint16_t)r->cbr.au_ticks,
                             .substreams = r->cbr.kind==UB_AUD_F_THD ? u[0] : 0, .objects = objects,
                             .channels = r->channels ? r->channels : r->cbr.channels,
                             .coding = r->cbr.coding, .presentation = r->cbr.presentation, .fs = r->cbr.fs,
                             .media_gen = io->run.media_gen, .size = io->run.size, .st = r->cbr.st,
                             .decoded = !!r->lane, .coded = r->coded, .d90 = r->coded ? io->d90 : r->lane ? 0 : ub_ai_native_shift(&io->run.edit),
                             .fmt = r->cbr.kind==UB_AUD_F_LPCM || r->cbr.kind==UB_AUD_F_DTS || r->cbr.kind==UB_AUD_F_XG ? &plain_fmt : &dolby_fmt,
                             .ctx = r, .ref_desc = r->ref };
  if (r->cbr.kind==UB_AUD_F_THD && !ub_thd_read(io->head+(r->lane ? 0 : io->lead),r->cbr.au_bytes,r->cbr.structure.u.thd[0],1,&f)) {
   p->grid=f.time;
   if (r->index) r->index->grid=f.time;
  }
  if (!r->lane && !r->index) { p->res.count=(uint32_t)r->cbr.count; p->end=(int64_t)(r->cbr.count*r->cbr.au_ticks); }
  else if (!r->lane && r->index->scan.at==walk_end(r)) {   /* an index taken over that reached the end */
   p->res.count=r->index->known; p->end=(int64_t)r->index->known*r->cbr.au_ticks-r->index->trim;
  }
 } else if (r) {
  raw_close(r);
  LOCK(a);
  slot_free_locked(r);   /* refused */
  UNLOCK(a);
 }
 LOCK(a);
 if (why == UB_AUD_ADM_OK) { p->ref = 1; r->published = 1; }
 if (io->state == J_RUN && io->run_ticket == io->want_ticket) {
  io->state = J_DONE;
  io->done_why = why;
  io->done_plan = why == UB_AUD_ADM_OK ? p : 0;
  if (why==UB_AUD_ADM_STICK) memset(io->done_sha,0,32);
  else memcpy(io->done_sha,io->sha,32);
 } else if (why == UB_AUD_ADM_OK) ub_aud_plan_put_locked(a, p);   /* superseded: RECLAIM closes it */
 UNLOCK(a);
 io->r = 0;
 io_wake(a->ctl_fd);
}

static int plan_step(struct ub_bdv_audio *a) {
 struct ub_aud_io *io = a->io;
 int queued, running, why;
 LOCK(a);
 queued = io->state == J_QUEUED;
 if (queued) { io->state = J_RUN; io->run = io->want; io->run_ticket = io->want_ticket; }
 running = io->state == J_RUN;
 int waiting=io->state==J_CHOICE;
 UNLOCK(a);
 if (waiting) {
   struct pollfd peer={io->r->lane->bus.fd,POLLIN,0};
   if (poll(&peer,1,0)<=0) return 0;
   LOCK(a);
   if (io->state==J_CHOICE) io->state=J_RUN;
   UNLOCK(a);
   finish(a,UB_AUD_ADM_STICK);
   return 1;
 }
 if ((queued || !running) && io->r) {                     /* replaced or cancelled */
  raw_close(io->r);
  LOCK(a);
  slot_free_locked(io->r);
  UNLOCK(a);
  io->r = 0;
 }
 if (queued) { io->step = S_OPEN; memset(io->sha, 0, sizeof io->sha); }
 if (!running) return 0;
 switch (io->step) {
 case S_OPEN: why = step_open(a); break;
 case S_LOOKUP: why = step_lookup(io); break;
 case S_MAP: why = step_map(io); break;
 case S_PROBE: why = step_probe(io); break;
 case S_SCAN: why = step_scan(io); break;
 default: why = step_lane(io); break;
 }
 /* Only intermediate steps may keep unchecked reads. A list, refusal or plan is an answer. */
 int answer=why!=S_MORE && why!=S_STAY && why!=S_IDLE;
 if (io->r && (io->r->lost || (answer && io->r->vol.fs && !proven(io->r)))) why=UB_AUD_ADM_STICK;
 if (why==S_CHOICE) {
  LOCK(a);
  if (io->state==J_RUN && io->run_ticket==io->want_ticket) io->state=J_CHOICE;
  UNLOCK(a);
  io_wake(a->ctl_fd);
 } else if (why == S_MORE) io->step++;
 else if (why != S_STAY && why != S_IDLE) finish(a, why);
 return why != S_IDLE;
}

int ub_aud_choose(struct ub_bdv_audio *a,uint32_t ticket,const struct ub_ai_topic *t,int64_t position) {
 struct ub_aud_io *io=a->io;
 LOCK(a);
 int ok=io && io->state==J_CHOICE && io->want_ticket==ticket && io->run.rev==t->pick &&
        io->run.media_gen==t->h.media && t->token;
 if (ok) {
  io->run.token=t->token; io->run.rev=t->h.rev; io->run.pcm=t->pcm;
  io->run.edit=t->edit;
  io->run.position=position;
  io->state=J_RUN;
 }
 UNLOCK(a);
 if (ok) io_wake(a->w.wake_fd);
 return ok;
}
uint32_t ub_aud_plan_post(struct ub_bdv_audio *a, const struct ub_aud_want *w) {
 struct ub_aud_io *io = a->io;
 uint32_t t;
 if (!io) return 0;
 LOCK(a);
 if (!++io->seq) io->seq = 1;
 t = io->want_ticket = io->seq;
 io->want = *w;
 io->wait=0;
 io->state = J_QUEUED;
 ub_aud_plan_put_locked(a, io->done_plan);              /* an unclaimed answer is nobody's now */
 io->done_plan = 0;
 UNLOCK(a);
 io_wake(a->w.wake_fd);
 return t;
}

int ub_aud_plan_take(struct ub_bdv_audio *a, uint32_t ticket, struct ub_aud_plan **plan, int *why, uint8_t sha[32]) {
 struct ub_aud_io *io = a->io;
 int rc;
 if (!io) return -1;
 LOCK(a);
 if (!ticket || ticket != io->want_ticket) rc = -1;
 else if (!plan) {
  ub_aud_plan_put_locked(a,io->done_plan);
  io->done_plan=NULL;
  io->state=J_IDLE;
  io->want_ticket=0;
  rc=-1;
 } else if (io->state==J_CHOICE) {
  if (!a->host.waiting.tracks.n) { a->host.waiting.tracks=io->tracks; a->host.dirty=1; }
  a->host.choosing=1;
  rc=0; *why=0;
 } else if (io->state != J_DONE) { rc = 0; *why = io->wait; }
 else {
  *plan = io->done_plan;
  *why = io->done_why;
  /* Only decoder plans supply a track list for the page while preparing. A native pick must
   * never inherit the previous file's tracks. */
  if (io->done_plan && io->done_plan->decoded && io->tracks.n)
   { a->host.waiting.tracks=io->tracks; a->host.dirty=1; }
  memcpy(sha, io->done_sha, 32);
  io->done_plan = 0;
  io->state = J_IDLE;
  io->want_ticket = 0;
  rc = 1;
 }
 UNLOCK(a);
 if (!plan) io_wake(a->w.wake_fd);
 return rc;
}

/* ---------------------------------------------------------------- the thread */

/* The outputs may have changed: an HDMI event came, or stock's mixing went on or off. Ask the sink, then judge each
 * playing plan once more: whether the original goes out where the outputs decided that, and how a child's PCM does.
 * p->again says that the other form is due, and clears when it no longer is. */
static void sink_turn(struct ub_bdv_audio *a) {
 struct ub_aud_io *io=a->io;
 uint32_t events=__atomic_load_n(&a->hdmi_events,__ATOMIC_ACQUIRE);
 if (!io->asked || events!=io->events) {
  io->asked=1;                         /* the first time before a TV re-synchronises for the film */
  io->events=events;                   /* before the question: an event during it asks again */
  ub_aud_sink_ask(&io->sink);
 }
 if (a->stock->off_speed()) return;   /* the mixing state is not the film's now; judged after it */
 for (unsigned i=0;i<UB_AUD_PLANS;i++) {
  struct ub_aud_raw *r=io->raw+i;
  struct ub_aud_plan *p=io->plan+i;
  const struct raw_index *x=r->index;
  const char *why="PCM";
  int original=r->asked && !(r->autopcm&UB_AI_AUTO_FILE), pcm=p->decoded && !p->coded;
  if (!r->published || !(original || pcm)) continue;
  int mixed=!!a->stock->mixes();
  if (r->asked_at==events && (!original || r->mixed==mixed)) continue;
  LOCK(a);
  int run=p->ref && !p->failed && !p->muted;
  UNLOCK(a);
  if (!run) continue;
  int again=original && ub_aud_sink_takes(&io->sink,a->stock,r->coding,r->fs,&why)==!!r->autopcm;
  /* The original of a raw file needs its whole index: it would end where the scan met damage. */
  if (again && r->autopcm && ub_ai_elementary(r->hold_path,r->hold_len) && (!x || (x->stop && x->scan.at!=walk_end(r)))) again=0;
  else again|=pcm && ((ub_aud_sink_form(&io->sink)^r->form)&r->acts);
  r->asked_at=events; r->mixed=(uint8_t)mixed;
  LOCK(a);
  int wake=p->again!=again;
  p->again=(uint8_t)again;
  UNLOCK(a);
  if (wake) {
   ub_log_line("bdv","audio output changed coding=%x fs=%u pcm=%d again=%d: %s",r->coding,r->fs,!!r->autopcm,again,why);
   ub_aud_wake(a->ctl_fd);
  }
 }
}
int ub_aud_io_pass(struct ub_bdv_audio *a) {
 struct ub_aud_io *io=a->io;
 io_drain(a->w.wake_fd);
 if (reclaim(a)) return 1;
 if (lane_turn(a)) return 1;
 if (disc_step(a)) return 1;
 sink_turn(a);
 io->turn^=1;
 return supply_turn(a,2) || plan_step(a) || supply_turn(a,4) || scan_turn(a);
}

void ub_aud_io_loop(struct ub_bdv_audio *a, const volatile int *stop) {
 while (!stop || !__atomic_load_n(stop, __ATOMIC_ACQUIRE))
  if (!ub_aud_io_pass(a)) {
   int ms=stop ? 5 : -1;
   struct pollfd fds[1+UB_AUD_LANES]={{a->w.wake_fd,POLLIN,0}};
   for (unsigned i=0;i<UB_AUD_LANES;i++) fds[1+i]=(struct pollfd){a->io->lane[i].r ? a->io->lane[i].bus.fd : -1,POLLIN,0};
   if (a->io->lane[0].r || a->io->lane[1].r) { poll(fds,1+UB_AUD_LANES,ms); continue; }
   a->stock->wait(a->w.wake_fd, (uint32_t)ms);
  }
}

static uint64_t field(const char **p) {
 uint64_t n=0;
 while (**p==' ') ++*p;
 for (;**p>='0' && **p<='9';++*p) n=n*10+(unsigned)(**p-'0');
 return n;
}
/* /proc/self/task/tid/name as text, or "". */
static const char *task_file(uint32_t tid,const char *name,char *b,size_t n) {
 snprintf(b,n,"/proc/self/task/%u/%s",tid,name);
 int fd=open(b,O_RDONLY|O_CLOEXEC);
 ssize_t got=fd<0 ? 0 : read(fd,b,n-1);
 if (fd>=0) close(fd);
 b[got>0 ? got : 0]=0;
 return b;
}
/* The 42nd field of a task's stat, in 10 ms: how long its reads waited for the disk. The third follows the name's ")"; -1: there is none. */
static int64_t disk_wait(const char *b) {
 const char *p=strrchr(b,')');
 if (!p) return -1;
 for (unsigned i=2;i<42;i++) do if (!*++p) return -1; while (*p!=' ');
 return (int64_t)field(&p);
}
/* schedstat: ns on a CPU, ns ready without one. Both 4.4 kernels count all three (SCHED_INFO, TASK_DELAY_ACCT). */
void ub_aud_io_cost(struct ub_bdv_audio *a,struct ub_aud_cost *c) {
 struct ub_aud_io *io=a->io;
 uint32_t tid=io ? __atomic_load_n(&io->tid,__ATOMIC_RELAXED) : 0;
 *c=(struct ub_aud_cost){-1,-1,-1};
 if (!tid) return;
 char b[512];
 uint64_t now[2];
 const char *p=task_file(tid,"schedstat",b,sizeof b);
 int ok=*p!=0;
 now[0]=ub_clip_div(field(&p),1000000,NULL); now[1]=ub_clip_div(field(&p),1000000,NULL);
 if (ok) { c->cpu=(int)(now[0]-io->cost[0]); c->ready=(int)(now[1]-io->cost[1]); io->cost[0]=now[0]; io->cost[1]=now[1]; }
 int64_t disk=disk_wait(task_file(tid,"stat",b,sizeof b));
 if (disk<0) return;
 c->disk=(int)(disk*10-(int64_t)io->cost[2]); io->cost[2]=(uint64_t)disk*10;
}

static void *io_thread(void *u) {
 struct ub_bdv_audio *a=u;
 __atomic_store_n(&a->io->tid,a->stock->tid(),__ATOMIC_RELAXED);
 ub_aud_io_loop(u, 0);
 return 0;
}

int ub_aud_io_init(struct ub_bdv_audio *a, const char *root, const char *disc) {
 struct ub_aud_io *io;
 uint32_t i;
 if (a->io) return 0;
 if (!(io = malloc(sizeof *io))) return -1;
 memset(io, 0, sizeof *io);
 if (!(io->win_mem = malloc(IO_STORAGE))) { free(io); return -1; }
 io->win = (uint8_t *)(((uintptr_t)io->win_mem + IO_ALIGN - 1u) & ~(uintptr_t)(IO_ALIGN - 1u));
 io->audio=a;
 io->root = root;
 io->disc = disc;
 for (i = 0; i < UB_AUD_PLANS; i++) { io->raw[i].io = io; io->raw[i].fd = -1; }
 LOCK(a);
 a->io = io;
 UNLOCK(a);
 return 0;
}

int ub_aud_io_start(struct ub_bdv_audio *a, const char *root, const char *disc) {
 pthread_t t;
 if (ub_aud_io_init(a, root, disc)) return -1;
 if (__atomic_exchange_n(&a->io->thread, 1, __ATOMIC_ACQ_REL)) return 0;
 if (ub_payload_thread_start(&t, io_thread, a)) { __atomic_store_n(&a->io->thread, 0, __ATOMIC_RELEASE); return -1; }
 (void)pthread_detach(t);
 return 0;
}
