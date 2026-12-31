/* Replay the six stock enable sites against a masked register image. */
static uint32_t filter_read(uint32_t);
#define UB_FILTER_READ filter_read
#include "hosts/bdv/audio_filter.c"
static struct {
 uint32_t pid, type, route, secondary, parser;
 unsigned writes, enables, fail, stale, change;
 unsigned route_reads;
 uint32_t mask, value;
} regs;
static uint32_t filter_read(uint32_t addr) {
 if (addr!=FILTER && addr!=CODEC) regs.route_reads++;
 switch (addr) {
 case 0x40022600: return regs.pid;
 case 0x40023110: return regs.type;
 case 0x400220c8: return regs.route & 1;
 case 0x400236c8: return regs.route >> 1;
 case 0x400220cc: return regs.secondary;
 case 0x400236cc: return regs.secondary >> 1;
 case 0x40022260: return regs.parser;
 default: abort();
 }
}
static int filter_write(uint32_t id,uint32_t addr,uint32_t mask,uint32_t value) {
 CHECK(id==1);
 if (mask & 16) { regs.enables++; return 7; }
 CHECK((addr==FILTER && mask==SUBSTREAM && (!regs.writes || regs.route==1)) || (addr==CODEC && mask==BIT18));
 if (++regs.writes==regs.stale) return 0;
 uint32_t *r=addr==FILTER ? &regs.pid : &regs.type;
 *r=(*r & ~mask) | (value & mask);
 if (regs.change==1) regs.route=1;
 if (regs.change==2) regs.type=16;
 if (regs.change==3) regs.pid^=0x10000;
 regs.change=0;
 /* A failed call can still have changed the register. */
 return regs.writes==regs.fail ? -5 : 0;
}
static const uint32_t sites[]={0x29163ad3,0x29146335,0x2914ab8b,0x29166a43,0x29166bd3,0x2918abc9};
static void commentary_route(void) {
 ub_original_audio_write=filter_write;
 for (unsigned i=0; i<4; i++) {
  uint32_t codec=(unsigned[]){18,20,7,0}[i];
  uint32_t field=(unsigned[]){7,7,6,5}[i]<<29;
  regs=(typeof(regs)){.route=2,.secondary=4,.pid=0x11000000|field,.type=codec|BIT18};
  CHECK(audio_enable(sites[0],1,FILTER,16,16)==7);
  CHECK(regs.enables==1 && regs.type==codec && (regs.pid&SUBSTREAM)==(i<2 ? 0 : field));
  regs.route=3; regs.type|=BIT18;
  CHECK(audio_enable(sites[0],1,FILTER,16,16)==-1 && regs.enables==1);
 }
}

static void dts_filter(void) {
 ub_original_audio_write=filter_write;
 for (unsigned i=0; i<6; i++) {
  uint32_t mask=i<4 ? 16 : 0x1fff0010;
  regs=(typeof(regs)){.route=2,.pid=i<4 ? 0xf1000000 : 0xf2220000,.type=18|BIT18};
  CHECK(audio_enable(sites[i],1,FILTER,mask,0xf1000010)==7);
  CHECK(regs.writes==2 && regs.enables==1 && regs.type==18 && !(regs.pid & SUBSTREAM));
  regs.pid=0x11000010;
  CHECK(audio_enable(sites[i],1,FILTER,mask,0x11000010)==7 && regs.writes==2);
  regs.route=1; regs.parser=0x300; regs.pid=0x11000000;
  CHECK(audio_enable(sites[i],1,FILTER,mask,0x11000010)==7 && regs.pid==0xf1000000 && regs.writes==3);
 }
 for (unsigned k=0; k<11; k++) {
  regs=(typeof(regs)){.route=2,.pid=0xf1000000,.type=18|BIT18};
  if (k<2) regs.fail=k+1;
  else if (k<4) regs.stale=k-1;
  else if (k<7) regs.change=k-3;
  else if (k==7) regs.pid|=16;
  else if (k==8) regs.route=3;
  else regs.secondary=k-8;
  CHECK(audio_enable(sites[0],1,FILTER,16,16)<0 && !regs.enables);
  if (k<4) CHECK(regs.writes==1+k%2); /* stop on the first failure */
 }
 regs=(typeof(regs)){.route=1,.pid=0x11000000,.type=18,.parser=0x10300};
 CHECK(audio_enable(sites[0],1,FILTER,16,16)==7 && !regs.writes);
 regs.route=2; regs.pid=0xf1000000;
 CHECK(audio_enable(sites[5],1,FILTER,0x1fff0010,0x11110010)==7 && !regs.writes);
 CHECK(audio_enable(sites[0]+2,1,FILTER,16,16)==7 && !regs.writes);
 regs.type=20|BIT18;
 CHECK(audio_enable(sites[0],1,FILTER,16,16)==7 && regs.writes==2 && regs.type==20 && regs.pid==0x11000000);
 regs.route=1; regs.parser=0x300;
 CHECK(audio_enable(sites[0],1,FILTER,16,16)==7 && regs.pid==0xf1000000 && regs.type==20);
 for (unsigned codec=18; codec<=20; codec++) {
  if (codec==19) continue;
  regs=(typeof(regs)){.pid=0x11010000,.type=codec,.parser=0x300};
  CHECK(audio_enable(sites[0],1,FILTER,16,16)<0 && !regs.enables);
  regs.route=1;
  CHECK(audio_enable(sites[0],1,FILTER,16,16)==7 && regs.pid==0xf1010000 && regs.writes==1);
 }
 regs=(typeof(regs)){.route=1,.pid=0x51000000,.type=BIT18,.parser=0x300};
 CHECK(audio_enable(sites[0],1,FILTER,16,16)==7 && regs.pid==0x51000000 && !regs.type);
}

static void thd_filter(void) {
 ub_original_audio_write=filter_write;
 for (unsigned field=5;field<=6;field++) {
  unsigned codec=field==6 ? 7 : 0, pid=field<<29 | 0x11000000;
  regs=(typeof(regs)){.route=2,.pid=pid,.type=codec,.parser=0x300};
  CHECK(audio_enable(0x29163ad3,1,FILTER,16,16)==7 && !regs.writes && regs.pid==pid);
  regs.route=3; /* no E-AC-3 state to restore, leave stock in control */
  CHECK(audio_enable(0x29163ad3,1,FILTER,16,16)==7 && !regs.writes);
  regs.route=2;
  regs.type|=BIT18;
  CHECK(audio_enable(0x2918abc9,1,FILTER,0x1fff0010,0x11000010)==7);
  CHECK(regs.pid==pid && regs.type==codec && regs.writes==1 && regs.enables==3);
  regs.type|=BIT18; regs.fail=2;
  CHECK(audio_enable(0x29163ad3,1,FILTER,16,16)<0 && regs.enables==3);
 }
}
static int ec3_write(uint32_t id,uint32_t addr,uint32_t mask,uint32_t value) {
 CHECK(id==1 && addr==FILTER && mask==regs.mask && value==regs.value);
 regs.writes++;
 return regs.fail ? -5 : 7;
}
static void ec3_filter(void) {
 ub_original_audio_write=ec3_write;
 for (unsigned i=0;i<6;i++) for (unsigned route=0;route<4;route++)
  for (unsigned bits=0;bits<64;bits++) {
   uint32_t pid=bits&1 ? 0x11010000 : 0x11000000;
   regs=(typeof(regs)){.route=route,.secondary=(bits>>1)&1,.parser=0x300,
     .type=0x215 | (bits&4 ? BIT18 : 0),.fail=bits&32,
     .pid=(i<4 ? pid : 0x12220000) | (bits&8 ? SUBSTREAM : 0) | (bits&16),
     .mask=i<4 ? 16 : 0x1fff0010,.value=i<4 ? 16 : pid|16};
   CHECK(audio_enable(sites[i],1,FILTER,regs.mask,regs.value)==(regs.fail ? -5 : 7));
   CHECK(regs.writes==1 && !regs.route_reads);
   regs.value&=~16u;
   CHECK(audio_enable(sites[i],1,FILTER,regs.mask,regs.value)==(regs.fail ? -5 : 7));
   CHECK(regs.writes==2 && !regs.route_reads);
  }
 ub_original_audio_write=filter_write;
 for (unsigned i=0; i<3; i++) {
  regs=(typeof(regs)){.route=1,.pid=0x11000000,.type=BIT18|(i==0 ? 20u : i==1 ? 12u : 0u),.parser=0x300};
  CHECK(audio_enable(0x29146335,1,FILTER,16,16)==7 && !(regs.type & BIT18));
  CHECK(regs.pid==(i ? 0x11000000u : 0xf1000000u));
 }
}
