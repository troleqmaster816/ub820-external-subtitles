/* The exFAT directory, allocation bitmap, size and mapping are real.
 * Only the long repeating data extent is synthesized at pread64. */
static struct {
 struct timespec begin;
 uint64_t start, size, read;
 unsigned calls, damage;
 unsigned slow;           /* ms the clock takes for each 256 KiB */
 uint8_t bytes[262144];
} large_audio;

static int pread_fails;   /* every read fails from now on: the stick gone mid-play */
static ssize_t test_pread64(int fd,void *dst,size_t n,off64_t pos) {
 if (pread_fails) { errno=EIO; return -1; }
 if (large_audio.size && pos>=0 && (uint64_t)pos>=large_audio.start &&
     (uint64_t)pos-large_audio.start<large_audio.size) {
  CHECK(!(pos&4095) && !(n&4095) && n<=sizeof large_audio.bytes && !((uintptr_t)dst&4095));
  size_t phase=(pos-large_audio.start)%sizeof large_audio.bytes;
  size_t first=n<sizeof large_audio.bytes-phase ? n : sizeof large_audio.bytes-phase;
  memcpy(dst,large_audio.bytes+phase,first);
  memcpy((uint8_t*)dst+first,large_audio.bytes,n-first);
  if (large_audio.damage) for (unsigned j=94;j<=185;j+=91) {
   uint64_t bad=large_audio.start+j*32768+2144+47;
   if (bad>=(uint64_t)pos && bad-(uint64_t)pos<n) ((uint8_t*)dst)[bad-pos]^=1;
  }
  large_audio.calls++; large_audio.read+=n; clk+=large_audio.slow*n/sizeof large_audio.bytes;
  return n;
 }
 return pread64(fd,dst,n,pos);
}

static unsigned long_frame=32768;   /* bytes of one 10.67 ms frame: 24.6 Mb/s, or 6.1 with 8192 */
static struct ub_aud_plan *long_track(unsigned frames) {
 reset(); stick_begin();
 struct xf x;
 uint64_t size=(uint64_t)frames*long_frame;
 uint32_t sectors=10000000;
 img_free(&im);
 img_init(&im,sectors);
 img_mbr(&im,0,7,2048,sectors-2048);
 struct xdir root=xf_mkfs(&x,&im,2048,sectors-2048,8);
 uint32_t first=xf_clusters(&x,(size+131071)/131072,XF_CONTIG);
 xf_set(&x,&root,"Long.dts",0x20,3,first,size,size,0);
 put_text("/sys/block/sda/size","10000000\n");
 large_audio.start=xf_clba(&x,first)*512;
 large_audio.size=size;
 large_audio.damage=0; large_audio.calls=0; large_audio.read=0;
 for (unsigned i=0;i*long_frame<sizeof large_audio.bytes;i++) {
  uint8_t *p=large_audio.bytes+i*long_frame;
  xg_peak(p,long_frame,16,16,14);
  p[100]=0x70+i%8;
 }
 stick_ready(UB_UFS_FS_EXFAT);
 struct ub_aud_plan *p=NULL;
 clock_gettime(CLOCK_MONOTONIC,&large_audio.begin);
 CHECK(admit("Long.dts",size,&p)==UB_AUD_ADM_OK && p && !p->end);
 return p;
}
/* What Loader 1 gets of reserve 0's long track for [lo, hi), the worker running until it is there: how many units, each of them the
 * file's own; -1 for silence. */
static int heard_units(struct ub_aud_plan *p,int64_t lo,int64_t hi) {
 static uint8_t au[UB_AUD_CARRY_MAX];
 uint32_t first=lo<=0 ? 0 : (uint32_t)((lo+959)/960);
 int n=0;
 io_auto=1;
 int rc=locate(&aud,&aud.rd[0],p,lo,hi,lo,(uint32_t)(hi-lo),&n);
 io_auto=0;
 if (rc || n<0) return -1;
 for (int j=0;j<n;j++) {
  gather(p,aud.fau_off[j],aud.fau[j].len,au);
  CHECK(aud.fau[j].t==(int64_t)(first+j)*960 && aud.fau[j].len==long_frame &&
        !memcmp(au,large_audio.bytes+((uint64_t)(first+j)*long_frame&(sizeof large_audio.bytes-1)),long_frame));
 }
 LOCK(&aud); p->res.read=0; UNLOCK(&aud);
 return n;
}
/* reserve 0 plays p from here on */
static uint32_t played(struct ub_aud_plan *p) { load(1,2); bind(0,p,0); put_plan(p); start(2); uint32_t h=open_r(0,0); start_el(0,0); return h; }

static void large_exfat(void) {
 struct timespec end;
 struct ub_aud_plan *p=long_track(142308);
 if (!p) return;
 struct ub_ac_view v={.clock_valid=1};
 unsigned passes=0;
 while (passes<60 && !position_at(p,&v)) { CHECK(ub_aud_io_pass(&aud)); passes++; }
 clock_gettime(CLOCK_MONOTONIC,&end);
 /* 24.6 Mb/s: the ring is full before 4 s are in it. Nothing is read twice but the index's first 96 frames. */
 CHECK(position_at(p,&v)==1 && !p->end && p->res.from==0 && p->res.to*32768u>UB_RES_BYTES-2*IO_WINDOW-UB_AUD_CARRY_MAX);
 CHECK(large_audio.calls==1+passes && large_audio.read==65536+(uint64_t)passes*262144 && large_audio.read<=65536+97*32768+262144+UB_RES_BYTES);
 printf("large exFAT %llu B, host to eligible %lld us, %u data reads, %llu B before bind\n",
        (unsigned long long)p->size,(long long)(end.tv_sec-large_audio.begin.tv_sec)*1000000+(end.tv_nsec-large_audio.begin.tv_nsec)/1000,
        large_audio.calls,(unsigned long long)large_audio.read);
 v.x=360*90000;                                                       /* far from the run */
 CHECK(!position_at(p,&v));
 while (ub_aud_io_pass(&aud)) {}
 CHECK(!p->failed && p->end==142308*960 && p->res.count==142308 && aud.io->charged<20000);
 v.x=p->end;
 CHECK(position_at(p,&v)<0);
 played(p);
 for (unsigned i=0;i<2;i++) {
  int64_t lo=(int64_t)(i ? 93 : 131134)*960;
  CHECK(heard_units(p,lo,lo+108000)==113);
  unsigned calls=large_audio.calls;
  CHECK(heard_units(p,lo+960,lo+90000)==93 && large_audio.calls==calls);
 }
 ub_aud_close(&aud,UB_AUD_HANDLE_BASE);
 ub_aud_load_none(&aud); bind(0,NULL,0); while (ub_aud_io_pass(&aud)) {}
 CHECK(!aud.io->charged && !aud.io->rings);
 large_audio.size=0;
}

static unsigned verified;
static const struct ub_aud_fmt *checked;
static int count_prepare(const struct ub_aud_plan *p,uint8_t *au,uint32_t len) { verified++; return checked->prepare(p,au,len); }

/* The index disagrees with the file: what is found there is not its frames, so nothing of it is heard, and it is not looked at again
 * until stock starts the track anew. The same with another stick in the slot. */
static void anchor_replay(void) {
 struct ub_aud_plan *p=long_track(200);
 if (!p) return;
 while (ub_aud_io_pass(&aud)) {}
 uint64_t *a=anchor(p->ctx,1,0);
 played(p);
 forget(p); *a-=4;
 CHECK(heard_units(p,96*960,97*960)==0 && p->res.broken);
 unsigned calls=large_audio.calls;
 CHECK(heard_units(p,96*960,97*960)==0 && large_audio.calls==calls);
 *a+=4;
 start_el(0,0); forget(p);
 CHECK(heard_units(p,96*960,97*960)==1 && !p->res.broken);
 set_size(); start_el(0,0); forget(p);
 CHECK(heard_units(p,0,960)==0 && p->res.broken);
 large_audio.size=0;
}

static void disc_peak(void) {
 /* At 48 kHz, 98,000 bytes in three 512-sample frames is 24.5 Mb/s. */
 reset(); stick_begin();
 uint32_t offset[97]={0};
 for (unsigned j=0;j<96;j++) {
  unsigned n=j%3 ? 32668 : 32664;
  xg_peak(content+offset[j],n,15,15,14);
  offset[j+1]=offset[j]+n;
 }
 CHECK(offset[96]==32*98000);
 stick_file("Peak.dts",content,offset[96],0);
 stick_end();
 struct ub_aud_plan *p=NULL;
 CHECK(!admit("Peak.dts",offset[96],&p) && p);
 if (!p) return;
 while (ub_aud_io_pass(&aud)) {}
 CHECK(!p->failed && p->end==96*960);
 load(1,2); bind(0,p,0); put_plan(p); start(2);
 uint32_t handles[3]={0};
 read_seg_at(0,handles);
 CHECK(n_pes==188 && !p->failed);
 for (unsigned i=0;i+1<n_pes;i+=2) {
  unsigned j=i/2, len=offset[j+1]-offset[j];
  CHECK(pes_v[i].t==j*960 && pes_v[i+1].t==pes_v[i].t);
  CHECK(pes_v[i].len==2012 && pes_v[i+1].len==len-2012 && !memcmp(pes_v[i].es,content+offset[j],len));
 }
}

static void peak_carry(void) {
 struct ub_aud_plan *p=long_track(400);
 if (!p) return;
 while (ub_aud_io_pass(&aud)) {}
 load(1,2); bind(0,p,0); put_plan(p); start(2);
 uint32_t handles[3]={0};
 uint32_t u,n;
 seg_units(0,0,&u,&n);
 handles[0]=open_r(0,0);
 av_base=0;
 piece(handles[0],0,1);
 CHECK(aud.rd[0].front->tail && aud.rd[0].front->unit==1);
 uint64_t ret;
 cp.rc_next=-10101; script=serve_always;
 CHECK(read_at(handles[0],32,UB_CLIP_UNIT_BYTES,&ret)==UB_AUD_PARTIAL && !ret);
 CHECK(aud.rd[0].front->tail && aud.rd[0].front->unit==1);
 piece(handles[0],1,n-1);
 parse_pes(n,0,0);
 CHECK(n_pes==188 && !p->failed);
 for (unsigned i=0;i+1<n_pes;i+=2) {
  CHECK(pes_v[i].len==2012 && pes_v[i+1].len==30756 && pes_v[i].t==pes_v[i+1].t);
  CHECK(!memcmp(pes_v[i].es,large_audio.bytes+((i/2)%8)*32768,32768));
 }
 /* A broken NAVI after the size scan must mute the suffix and still
  * inspect its frames. Isolate two damaged AUs, far apart in the EP. */
 large_audio.damage=1; forget(p);
 read_seg_at(90000,handles);
 CHECK(!p->failed && p->bad.count==2 && p->bad.time[1]==185*960 && n_pes && pes_v[1].len==184);
 /* Force the maximal muted interval even when the real packet
  * spacing above consumes only a fraction of it per chunk. */
 struct ub_aud_reader *rd=&aud.rd[0];
 rd->cor_lo=90000; rd->cor_hi=180000;
 rd->h6=UB_AUD_H6_BUSY;
 rd->ticket++;
 struct ub_aud_fmt fmt=*p->fmt;
 checked=p->fmt; fmt.prepare=count_prepare; p->fmt=&fmt;
 verified=0; io_auto=1;
 CHECK(muted(&aud,rd,p,0,90000,180000,aud.staging,15*32768+128)==FETCH_OK);
 CHECK(verified==94 && !p->failed);
 io_auto=0; p->fmt=checked;
 rd->h6=UB_AUD_H6_IDLE;
 large_audio.size=0;
}

/* A second given up for lateness is silent to its end, although its units come in the middle of it. The next one plays. */
static void ahead_catchup(void) {
 struct ub_aud_plan *p=long_track(552);
 if (!p) return;
 uint32_t h=played(p),u,n;
 seg_units(0,3,&u,&n);
 av_base=u*32;
 memset(av_mem,0,n*UB_CLIP_UNIT_BYTES);
 worker_stands=1; piece(h,u,1); worker_stands=0;
 CHECK(!p->failed && aud.rd[0].front->later && aud.ev.fed_gen[0]==UB_AUD_NONE);
 while (ub_aud_io_pass(&aud)) {}
 piece(h,u+1,n-1);
 parse_pes(n,0,0);
 CHECK(n_pes && !p->failed);
 for (unsigned i=1;i<n_pes;i+=2) CHECK(pes_v[i].len==184);
 seg_units(0,4,&u,&n); read_units(h,u,n); parse_pes(n,0,0);
 CHECK(n_pes && pes_v[1].len==30756 && pes_v[0].t==375*960 && !p->failed);
 large_audio.size=0;
}

/* A second of the track as the reader asks for it. */
static void look_at(struct ub_aud_plan *p,unsigned s) {
 int64_t lo=(int64_t)s*90000-UB_AUD_FILL_EDGE, hi=(int64_t)(s+1)*90000+UB_AUD_FILL_EDGE;
 CHECK(heard_units(p,lo,hi)==(int)((hi+959)/960-(lo<=0 ? 0 : (lo+959)/960)));
}
/* Second after second the worker reads each byte of the file once. A jump, back or forward, finds the same frames. */
static void look_once(void) {
 long_frame=8192;
 struct ub_aud_plan *p=long_track(6000);
 if (!p) return;
 /* Only the donor can settle its unverified scan before another plan takes a copy. */
 struct ub_aud_raw *donor=p->ctx;
 for (int i=0;i<4;i++) scan_child(donor);
 CHECK(donor->drawn && donor->index->known);
 donor->vol.digest^=1;
 struct ub_aud_want w={.media=tmedia,.size=p->size,.path_len=8,.path="Long.dts"};
 uint32_t id=ub_aud_plan_post(&aud,&w);
 for (int i=0;i<4;i++) CHECK(plan_step(&aud));
 struct ub_aud_plan *next=NULL;
 int why;
 CHECK(ub_aud_plan_take(&aud,id,&next,&why,(uint8_t[32]){0})==1 && !why && next);
 if (!next) return;
 CHECK(donor->lost && p->failed && !((struct ub_aud_raw *)next->ctx)->index->known);
 put_plan(p); p=next;
 while (ub_aud_io_pass(&aud)) {}
 played(p);
 large_audio.read=0;
 for (unsigned s=5;s<40;s++) look_at(p,s);
 CHECK(large_audio.read<=(uint64_t)p->res.to*8192-4*94*8192+2*262144);   /* the run from its beginning, once */
 static const unsigned jumps[]={20,21,20,19,3,4,50,51,52,0,1,58,30,31,32,33};
 for (unsigned i=0;i<sizeof jumps/sizeof *jumps;i++) { ub_aud_cancel(&aud,1); start_el(0,0); look_at(p,jumps[i]); }
 while (ub_aud_io_pass(&aud)) {}
 uint32_t held=(p->res.to-p->res.from)*8192;   /* the ring is what is full here, and nothing in it is overwritten */
 CHECK(!p->res.owes && held<=UB_RES_BYTES && held>UB_RES_BYTES-2*IO_WINDOW-UB_AUD_CARRY_MAX);
 /* Lose the volume during a borrow. Its checked bytes stay until packed. A later START cannot revive the slot. */
 struct ub_aud_raw *r=p->ctx;
 int count;
 CHECK(!locate(&aud,&aud.rd[0],p,33*90000,34*90000,33*90000,90000,&count) && count>0 && p->res.read);
 uint8_t before[8192],after[8192];
 gather(p,aud.fau_off[0],8192,before);
 const uint8_t *q;
 CHECK(file_window(r,0,4096,&q)==4096);
 uint8_t window[4096]; memcpy(window,q,sizeof window);
 CHECK(current_media(r) && !memcmp(q,window,sizeof window));
 CHECK(file_window(r,0,4096,&q)==4096);
 r->vol.digest^=1;
 CHECK(!proven(r) && r->lost && !p->failed);
 r->vol.digest^=1;
 gather(p,aud.fau_off[0],8192,after);
 CHECK(!memcmp(before,after,8192));
 p->res.read=0;
 ub_aud_cancel(&aud,1); start_el(0,0);
 CHECK(!file_window(r,0,4096,&q) && !proven(r));
 large_audio.size=0; long_frame=32768;
}
/* A track of 6 Mb/s on a stick of 8 MB/s while its index is still being read. Stock's buffers hold 4 s. Sound begins 1.3 s after the
 * start and must not stop. The worker takes one step whenever stock's thread waits, and while it asks nothing. */
static void slow_wait(void) { if (!ub_aud_io_pass(&aud)) clk+=last_wait_ms; script=slow_wait; }
static void slow_stick(void) {
 long_frame=8192;
 struct ub_aud_plan *p=long_track(60000);
 if (!p) return;
 uint32_t h=played(p); uint64_t ret;
 large_audio.slow=34;
 uint64_t t0=clk, built=0; int64_t least=99999;
 for (uint32_t u=0;u<128*60;u+=128) {
  int64_t due=1300+(int64_t)(u*6768ull/5625), left;
  while ((left=due-(int64_t)(clk-t0))>4000) { if (!built) built=clk-t0; if (!ub_aud_io_pass(&aud)) clk+=20; }
  script=slow_wait;
  CHECK(!read_at(h,u*32,128*UB_CLIP_UNIT_BYTES,&ret));
  if ((left=due-(int64_t)(clk-t0))<least) least=left;
 }
 script=NULL;
 CHECK(!p->failed && !p->end && least>1000 && built && built<2000 && !p->res.silent);
 printf("slow stick: least reserve %lld ms, 4 s of it after %llu ms\n",(long long)least,(unsigned long long)built);
 CHECK(aud.host.read_ms==34);                                         /* the log's longest single read */
 large_audio.slow=0; large_audio.size=0; long_frame=32768;
}

static void map_charge(void) {
 size_t arena=sizeof(struct ub_aud_seg)*UB_AUD_LOADS*UB_CLIP_PI_MAX+
     (2*(sizeof(struct ub_clip_au)+sizeof(uint64_t))+sizeof(struct ub_clip_place)+1)*UB_AUD_SEG_AUS+
     UB_AUD_STAGING+UB_AUD_PACK_MAX+UB_AUD_SIL_BUF+(UB_AUD_READERS+1)*sizeof(struct ub_aud_front);
 size_t total=arena+sizeof(struct ub_aud_io)+IO_STORAGE+MAP_CAP;
 printf("index budget arena=%zu worker=%zu total=%zu\n",arena,sizeof(struct ub_aud_io),total);
 CHECK(IO_STORAGE>=IO_WINDOW+2*IO_ALIGN && (sizeof(void*)!=4 || total<=3812048));   /* the reserves come on top while tracks play: at most two, of this size */
 CHECK(UB_RES_RINGS*(UB_RES_BYTES+UB_AUD_CARRY_MAX+UB_RES_UNITS*sizeof(struct ub_aud_unit)+sizeof(struct ub_thd_fifo))<=17300000);
 struct ub_aud_plan *p=long_track(384);
 if (!p) return;
 struct ub_aud_raw *r=p->ctx;
 CHECK(MAP_CAP==524288 && aud.io->charged==sizeof *r->ext*r->n_ext+
       sizeof *r->index+2012+UB_XG_HS+sizeof(struct anchor_page));
 uint32_t charge=aud.io->charged;
 struct ub_aud_plan *q=NULL;
 CHECK(!admit("Long.dts",p->size,&q) && q && q!=p && aud.io->charged==2*charge);
 if (!q) return;
 CHECK(!p->end && !q->end);
 struct ub_aud_raw *other=q->ctx;
 put_plan(q);
 CHECK(ub_aud_io_pass(&aud) && aud.io->charged==charge);
 uint32_t remaining=524288-aud.io->charged;
 other->ext=map_alloc(other,remaining);
 CHECK(other->ext && aud.io->charged==524288 && !map_alloc(r,1));
 raw_close(other);
 put_plan(p);
 CHECK(ub_aud_io_pass(&aud) && !aud.io->charged);
 large_audio.size=0;
 /* Both three-hour plans can hold a full extent table, the scan FIFO
  * and every 1 s anchor at once, including the final one. */
 for (unsigned k=0;k<2;k++) {
  struct ub_aud_raw *track=aud.io->raw+k;
  track->cbr=(struct ub_aud_cbr){.kind=UB_AUD_F_THD,.fs=1,.au_ticks=75};
  track->ref=(struct ub_aud_desc){.len=80,.d={[19]=171,[20]=32}};
  track->ext=map_alloc(track,4096*sizeof *track->ext);
  CHECK(track->ext && index_start(track,1200,UB_THD_MAX,0));
  if (!track->index) return;
  for (unsigned j=1;j<=10800;j++) CHECK(anchor(track,j,1));
  CHECK(track->charge<=164238 && track->charge>150000);
 }
 for (unsigned k=0;k<2;k++) raw_close(aud.io->raw+k);
 CHECK(!aud.io->charged);
}
