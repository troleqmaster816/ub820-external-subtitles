/* One access unit's headers per BD coding (frame.h). Payload code: no '/' or '%'. */
#include "features/audio/format/frame.h"
#include <string.h>
#include "features/audio/clip/geometry.h"

/* ---------------------------------------------------------------- bits, sums */

/* MSB first. Positions are bits. A short read leaves pos past end. */
struct br { const uint8_t *p; uint32_t pos, end; };
static uint32_t take(struct br *b, unsigned n) {
 uint32_t v=0;
 if (b->pos > b->end || n > b->end-b->pos) { b->pos=b->end+1; return 0; }
 for (; n; n--,b->pos++) v=(v<<1) | ((b->p[b->pos>>3]>>(7-(b->pos&7)))&1);
 return v;
}

static void skip(struct br *b, unsigned n) {
 if (b->pos>b->end || n>b->end-b->pos) b->pos=b->end+1;
 else b->pos+=n;
}

static uint32_t be16(const uint8_t *p) { return (uint32_t)p[0] << 8 | p[1]; }
static uint32_t be32(const uint8_t *p) { return be16(p) << 16 | be16(p + 2); }


/* CRC of width 8 or 16 bits, most significant bit first, no final xor */
uint32_t ub_aud_crc(const uint8_t *p, uint32_t n, uint32_t poly, uint32_t width, uint32_t init) {
 uint32_t c = init, top = 1u << (width - 1u), mask = (top << 1) - 1u, i, k;
 for (i = 0; i < n; i++) {
  c ^= (uint32_t)p[i] << (width - 8u);
  for (k = 0; k < 8u; k++) c = (c & top ? c << 1 ^ poly : c << 1) & mask;
 }
 return c;
}
static uint32_t parity(const uint8_t *p, uint32_t n) { uint32_t x = 0, i; for (i = 0; i < n; i++) x ^= p[i]; return x; }

/* ---------------------------------------------------------------- AC-3 and E-AC-3 (ATSC A/52, Annex E) */

/* AC-3 frmsizecod alternates between two word counts at 44.1 kHz. */
unsigned ub_ac3_bytes(unsigned code,unsigned fs) {
 static const uint16_t kbps[]={32,40,48,56,64,80,96,112,128,160,192,224,256,320,384,448,512,576,640};
 if (code>=38 || fs>2) return 0;
 unsigned k=kbps[code>>1];
 return fs==0 ? 4*k : fs==2 ? 6*k : 2*((unsigned)ub_clip_div(320*k,147,NULL)+(code&1));
}
/* Six bytes identify one syncframe. Grouping belongs to the AU reader. */
unsigned ub_dd_bytes(const uint8_t *p, unsigned n) {
 if (n<6 || be16(p)!=0x0b77) return 0;
 unsigned id=p[5]>>3;
 if (id==8 || id==6) return ub_ac3_bytes(p[4],0);
 return id>=11 && id<=16 && !(p[4]&0xc0) ? 2*((be16(p+2)&2047)+1) : 0;
}

/* A/52 BSI for the admitted 48 kHz layouts. Check the protected
 * bytes before treating a damaged metadata bit as a layout change. */
static int ub_dd_frame(const uint8_t *p, uint32_t n, struct ub_aud_dd_frame *f) {
 if (n<8 || be16(p)!=0x0b77) return UB_AUD_FRAME_BAD;
 *f=(struct ub_aud_dd_frame){.bsid=p[5]>>3};
 struct br b={p,0,0};
 if (f->bsid==8 || f->bsid==6) {
  f->bytes=ub_ac3_bytes(p[4],0);
  if (!f->bytes || f->bytes>n) return UB_AUD_FRAME_BAD;
  unsigned split=2u*((f->bytes>>2)+(f->bytes>>4));
  if (ub_aud_crc(p+2,split-2,0x8005,16,0) || ub_aud_crc(p+split,f->bytes-split,0x8005,16,0))
   return UB_AUD_FRAME_CORRUPT;
  f->acmod=p[6]>>5;
  if (!f->acmod) return UB_AUD_FRAME_BAD;   /* 1+1 */
  f->numblkscod=3;
  /* Centre mix level with three front channels, surround mix level
   * with surrounds, Dolby Surround mode for 2/0. */
  b=(struct br){p,51+2*((f->acmod&1) && f->acmod!=1)+2*!!(f->acmod&4)+2*(f->acmod==2),f->bytes*8u};
  f->lfeon=take(&b,1);
  skip(&b,5);                         /* dialnorm */
  if (take(&b,1)) skip(&b,8);         /* compression */
  if (take(&b,1)) skip(&b,8);         /* language */
  if (take(&b,1)) skip(&b,7);         /* mix level and room type */
  skip(&b,2);                         /* copyright and original */
  if (take(&b,1)) skip(&b,14);
  if (take(&b,1)) skip(&b,14);
  if (take(&b,1)) skip(&b,(take(&b,6)+1)*8);
 } else {
  if (f->bsid<11 || f->bsid>16) return UB_AUD_FRAME_BAD;
  f->bytes=2*((be16(p+2)&2047)+1);
  if (f->bytes<8 || f->bytes>n) return UB_AUD_FRAME_BAD;
  if (ub_aud_crc(p+2,f->bytes-2,0x8005,16,0)) return UB_AUD_FRAME_CORRUPT;
  f->strmtyp=p[2]>>6;
  f->numblkscod=(p[4]>>4)&3;
  f->acmod=(p[4]>>1)&7;
  f->lfeon=p[4]&1;
  if (f->strmtyp>1 || (p[2]&0x38) || (p[4]&0xc0) ||
      (f->strmtyp ? (p[4]&15)!=10 : (p[4]&15)<14 && (p[4]&15)!=2 && (p[4]&15)!=4)) return UB_AUD_FRAME_BAD;
  unsigned blocks=f->numblkscod==3 ? 6 : f->numblkscod+1;
  b=(struct br){p,50,f->bytes*8u};    /* through dialnorm */
  if (take(&b,1)) skip(&b,8);
  if (f->strmtyp && take(&b,1)) f->chanmap=take(&b,16);
  if (take(&b,1)) {                   /* mixing metadata, 3/2 or 3/1 */
   if (f->acmod>2) skip(&b,14);
   if (f->lfeon && take(&b,1)) skip(&b,5);
   if (!f->strmtyp) {
    if (take(&b,1)) skip(&b,6);
    if (take(&b,1)) skip(&b,6);
    unsigned mix=take(&b,2);
    if (mix==1) skip(&b,5);
    if (mix==2) skip(&b,12);
    if (mix==3) skip(&b,(take(&b,5)+2)*8);
    if (f->acmod==1 && take(&b,1)) skip(&b,14); /* paninfo */
    if (take(&b,1)) for (unsigned i=0;i<blocks;i++)
     if (blocks==1 || take(&b,1)) skip(&b,5);
   }
  }
  if (take(&b,1)) {                   /* informational metadata */
   skip(&b,f->acmod==7 ? 7 : f->acmod==2 ? 9 : 5);
   if (take(&b,1)) skip(&b,8);
   skip(&b,1);
  }
  if (!f->strmtyp && blocks!=6) { f->group_bit=b.pos; skip(&b,1); }
  if (take(&b,1)) {
   unsigned extra=take(&b,6);
   if (take(&b,8)&1) f->joc_bit=b.pos-1;               /* ec3_extension_type_a */
   skip(&b,extra*8);
  }
 }
 if (b.pos>b.end) return UB_AUD_FRAME_BAD;
 f->hdr_bits=b.pos;
 return UB_AUD_FRAME_OK;
}

int ub_dd_read(const uint8_t *p, unsigned n, struct ub_aud_struct *key, struct ub_dd *dd) {
 struct ub_aud_dd_frame *f=dd->f;
 if (n<8 || n>UB_AUD_DD_FRAMES*4096u) return -1;
 if (be16(p)!=0x0b77) return 1;
 int rc=ub_dd_frame(p,n,f);
 if (rc) return rc;
 if (f->strmtyp) return -1;
 dd->n=1;
 int core=f->bsid<=8;
 unsigned blocks=f->numblkscod==3 ? 6 : f->numblkscod+1;
 if (n>4096*blocks) return -1; /* 6.144 Mb/s at 48 kHz */
 if (f->bytes<n) {
  if (f->joc_bit || f->acmod!=7 || !f->lfeon) return -1;
  rc=ub_dd_frame(p+f->bytes,n-f->bytes,f+1);
  if (rc) return rc;
  if (f[1].bytes!=n-f->bytes || f[1].numblkscod!=f->numblkscod || f[1].joc_bit || f[1].chanmap!=0x1a00) return -1;
  dd->n=2;
 }
 if (core && dd->n==1)
  *key=(struct ub_aud_struct){.coding=0x81,.u.ac3={p[4],f->bsid,f->acmod,f->lfeon}};
 else
  *key=(struct ub_aud_struct){.coding=0x84,.u.eac3={f->numblkscod,16,f->acmod,f->lfeon,
      dd->n==1 ? !!f->joc_bit : core ? UB_DD_PAIR : UB_DD_DEPENDENT}};
 return 0;
}

/* ETSI TS 102 114 §§5–7. The core reader needs only the fixed fields
 * before HCRC. A termination frame is legal only at physical EOF. */
int ub_dts_key(const uint8_t *p,struct ub_aud_struct *key) {
 if (be32(p)!=0x7ffe8001 || (be16(p+4)&0x1fc)!=15*4 || ((p[4]&128) && (p[4]&124)!=124)) return 0;
 unsigned bytes=((be32(p+4)>>4)&16383)+1;
 unsigned m=(be16(p+7)>>6)&63, l=(p[10]>>1)&3, ext=p[10]>>5;
 if (bytes<96 || bytes>2032 || !ub_dts_bed(m) ||
     (p[8]&0x3c)!=0x34 || (p[9]&16) || l==3) return 0;
 if (!(p[10]&16)) ext=0;
 else if (m!=9 || !l || (ext && ext!=2)) return 0;
 else if (!ext) ext=1;
 *key=(struct ub_aud_struct){.coding=0x82,.u.dts={16,m,13,l,ext}};
 return bytes;
}
static unsigned ones(unsigned m) {
 unsigned n=0;
 for (;m;m&=m-1) n++;
 return n;
}
unsigned ub_dts_speakers(unsigned m) { return ones(m)+ones(m&0xae66); }

/* One asset with explicit speaker assignments. Bound all metadata by
 * the declared descriptor, including optional downmix and remaps. */
unsigned ub_exss(const uint8_t *core,const uint8_t *ex,struct ub_aud_xll *h) {
 struct ub_aud_struct key;
 unsigned split=ub_dts_key(core,&key);
 if (!split || !ub_dts_hd(ex) || ex[5]>>5) return 0;
 unsigned xch=key.u.dts[4]==1, x96=key.u.dts[4]==2;
 struct br b={ex,43,72};
 unsigned hs=take(&b,8)+1, size=take(&b,16)+1;
 if (hs<10 || (hs&3) || size<=hs || (size&3)) return 0;
 b.end=(hs-2)*8;
 if (!take(&b,1) || take(&b,5)!=16) return 0; /* 48 kHz reference, 512 samples */
 if (take(&b,1)) skip(&b,36);
 if (take(&b,6) || !take(&b,1) || take(&b,8)!=1) return 0;
 unsigned mix[4], nm=0;
 if (take(&b,1)) {
  skip(&b,2);
  unsigned width=4*(take(&b,2)+1);
  nm=take(&b,2)+1;
  for (unsigned i=0;i<nm;i++) mix[i]=ub_dts_speakers(take(&b,width));
 }
 *h=(struct ub_aud_xll){.core=split,.hs=hs,.asset_pos=b.pos};
 if (take(&b,16)+1!=size-hs) return 0;
 unsigned start=b.pos, end=start+8*(take(&b,9)+1);
 if (end>b.end || take(&b,3)) return 0;
 b.end=end;
 if (take(&b,1)) skip(&b,4);
 if (take(&b,1)) skip(&b,24);
 if (take(&b,1)) skip(&b,(take(&b,10)+1)*8);
 h->depth=take(&b,5)+1; h->rate=take(&b,4);
 unsigned ch=take(&b,8)+1, mode=key.u.dts[1];
 if ((h->depth!=16 && h->depth!=24) || (h->rate!=12 && h->rate!=13) ||
     ch>8 || (xch && ch!=7) || (x96 && h->rate!=13)) return 0;
 h->channels=ch; h->xch=xch;
 h->sets=ch==8 ? 2 : xch ? 3 : 1; /* HRA layout. XLL supplies its own set count. */
 unsigned mapped=take(&b,1);
 if (!mapped && (mode!=4 || ch!=2 || take(&b,3)!=2)) return 0; /* matrix stereo */
 unsigned stereo=ch>2 && take(&b,1), six=ch>6 && take(&b,1);
 if (mapped && !take(&b,1)) return 0;
 unsigned width=mapped ? 4*(1+take(&b,2)) : 0;
 unsigned mask=mapped ? take(&b,width) : 2;
 unsigned bed=ub_dts_bed(mode) | (key.u.dts[3] ? 8 : 0);
 /* A surround pair may have another name. An extended bed starts with 5.1. */
 if (ub_dts_speakers(mask)!=ch) return 0;
 if (ch<=6 ? ub_dts_speakers(bed)!=ch || ((mask^bed)&0x1b) :
     bed!=15 || (mask&11)!=11 || (ch==7 && mask!=0x1f)) return 0;
 h->speakers=mapped ? mask : UB_EXSS_LTRT;
 unsigned sets=mapped ? take(&b,3) : 0, sp[7];
 for (unsigned i=0;i<sets;i++) sp[i]=ub_dts_speakers(take(&b,width));
 for (unsigned i=0;i<sets;i++) {
  unsigned n=take(&b,5)+1;
  for (unsigned j=0;j<sp[i];j++) skip(&b,5*ones(take(&b,n)));
 }
 unsigned drc=take(&b,1);
 if (drc) skip(&b,8);
 h->dialogue=take(&b,1) ? take(&b,5) : UB_EXSS_NO_LEVEL;
 if (drc && stereo) skip(&b,8);
 if (nm && take(&b,1)) {
  skip(&b,7); skip(&b,take(&b,2)==3 ? 8 : 3);
  unsigned per=take(&b,1);
  for (unsigned i=0;i<nm;i++) skip(&b,per ? 6*mix[i] : 6);
  for (unsigned i=0;i<nm;i++)
   for (unsigned j=0;j<ch+2*stereo+6*six;j++) skip(&b,6*ones(take(&b,mix[i])));
 }
 if (take(&b,2)) return 0;
 unsigned ext=take(&b,12);
 h->pos_xll=b.pos;
 /* The component mask includes the core extensions XCh (8) and X96 (4). */
 if (ext==0x21+8*xch || ext==0x61 || ext==0x41) {
  if (ext&32) h->xbr=take(&b,14)+1;
  if (ext&64) h->xxch=take(&b,14)+1;
  if (ch!=(h->xxch ? 8u : xch ? 7u : 6u) || h->rate!=12 || h->xbr+h->xxch!=size-hs || split+size>8000) return 0;
 } else {
  if (ext!=0x201+8*xch+4*x96 || take(&b,16)+1!=size-hs) return 0;
  if (take(&b,1)) {
   skip(&b,4);
   unsigned delay=take(&b,take(&b,5)+1);
   h->offset=take(&b,16);
   if (h->offset || delay) h->fragment=2;
  } else h->fragment=1;
  h->id_pos=b.pos;
  skip(&b,3);
 }
 return b.pos<=b.end ? split+size : 0;
}

/* One channel set, or two for 6.1 (the core's five and the XCh back
 * centre, as the ExSS already checked). The sets' sizes fit the XBR. */
static int xbr_header(const uint8_t *x,unsigned n) {
 if (n<8 || be32(x)!=0x655e315e) return -1;
 unsigned hs=(x[4]>>2)+1, two=x[4]&3;
 if (hs<8 || hs>=n || two>1 || (two && n<10)) return -1;
 if (ub_xg_crc(x+4,hs-4)) return 1;
 unsigned size=(be16(x+5)>>2)+1+(two ? ((be32(x+6)>>12)&16383)+1 : 0);
 return size<=n-hs ? 0 : -1;
}
int ub_dts_check(const uint8_t *p,unsigned n,struct ub_aud_struct *key) {
 unsigned core=n>=UB_DTS_HEADER ? (unsigned)ub_dts_key(p,key) : 0;
 if (!core || n<core) return -1;
 if ((p[4]&2) && ub_xg_crc(p+4,9)) return UB_AUD_FRAME_CORRUPT;
 unsigned ext=key->u.dts[4];
 if (ext) {
  unsigned i=16;
  for (;i+6<=core;i+=4) {
   unsigned left=core-i, word=be16(p+i+4);
   if (ext==2 && be32(p+i)==0x1d95f262 && (word>>4)+1==left) break;
   if (ext==1 && be32(p+i)==0x5a5a5a5a && (word>>6)+1==left && ((word>>2)&15)==1) break;
  }
  /* An XCh core may lead an HRA ExSS (6.1). */
  if (i+6>core || (n!=core && ext!=1)) return -1;
 }
 if (n==core) return 0;
 struct ub_aud_xll h;
 const uint8_t *e=p+core;
 if (n-core<9 || (((be16(e+5)>>5)&255)+1)>n-core || ub_exss(p,e,&h)!=n || !(h.xbr || h.xxch)) return -1;
 if (ub_xg_crc(e+5,h.hs-5)) return 1;
 const uint8_t *x=e+h.hs;
 int rc=h.xbr ? xbr_header(x,h.xbr) : 0;
 if (rc) return rc;
 if (h.xxch) {
  const uint8_t *y=x+h.xbr;
  if (h.xxch<12 || be32(y)!=0x47004a03) return -1;
  unsigned a=(y[4]>>2)+1;
  if (a<9 || a>=h.xxch) return -1;
  unsigned z=(y[a]>>1)+1;
  unsigned set=((be32(y+4)>>4)&16383)+1;
  if (z<3 || z>=set || set>h.xxch-a) return -1;
  if (ub_xg_crc(y+4,a-4) || ((y[4]&2) && ub_xg_crc(y+a,z))) return 1;
 }
 key->coding=0x85; key->u.dts[4]=h.channels;
 key->speakers=h.speakers; key->depth=h.depth;
 return 0;
}

uint32_t ub_xg_size(const uint8_t *core,const uint8_t *ex) {
 struct ub_aud_xll h;
 unsigned total=ub_exss(core,ex,&h);
 return total && !h.xbr && !h.xxch ? total : 0;
}

uint16_t ub_xg_crc(const uint8_t *p, uint32_t n) { return (uint16_t)ub_aud_crc(p,n,0x1021,16,0xffff); }

static int xg_set(const uint8_t *p, uint32_t n, unsigned k, unsigned lsb, uint32_t *at, struct ub_aud_xll *h) {
 unsigned ch=k ? h->channels-6 : h->sets==2 ? 6 : h->channels; /* 7.1 adds a pair, 6.1 a back centre */
 struct ub_aud_xll_set *set=h->set+k;
 set->start=*at;
 set->channels=ch;
 struct br b={p,*at*8,n*8};
 uint32_t bytes=take(&b,10)+1;
 if (bytes<4 || bytes>n-*at) return -1;
 if (ub_xg_crc(p+*at,bytes)) return 1;
 *at+=bytes;
 b.end=(*at-2)*8;
 if (take(&b,4)!=ch-1) return -1;
 b.pos+=ch; /* per-frame residual mask */
 unsigned pcm=take(&b,5)+1;
 if (pcm>h->depth || take(&b,5)+1!=h->depth || take(&b,4)!=h->rate || take(&b,4)) return -1;
 if (h->speakers==UB_EXSS_LTRT) {
  if (take(&b,1)) return -1; /* no coefficients */
  set->static_end=b.pos;
  goto coding;
 }
 if (take(&b,1)!=!k) return -1;
 unsigned mix=take(&b,1), rows=6;
 /* Without fold-down coefficients only an XCh core preserves the rear centre on 5.1. */
 if (k && h->channels==7 && !h->xch && !mix) return -1;
 if (mix) {
  static const uint8_t count[]={1,2,2,3,3,4,4,0};
  skip(&b,1);
  if (!k && !(rows=count[take(&b,3)])) return -1;
 }
 if (!take(&b,1) && h->sets>1) return -1;
 if (mix) skip(&b,9*rows*(ch+k));
 if (!take(&b,1)) return -1;
 set->mask=take(&b,h->mask_bits);
 set->static_end=b.pos;
 if (ones(set->mask)!=ch || (k && (set->mask & h->set[0].mask))) return -1;
coding:
 if (take(&b,1) && ch>1) {
  for (unsigned i=0; i<ch; i++) if (take(&b,ch==2 ? 1 : ch<=4 ? 2 : 3)>=ch) return -1;
  for (unsigned i=0; i<ch/2; i++) if (take(&b,1)) b.pos+=7;
 }
 unsigned bits=0;
 for (unsigned i=0; i<ch; i++) {
  unsigned order=take(&b,4);
  bits+=order ? order*8 : 2;
 }
 if (lsb) bits+=lsb+8u*ch;
 return b.pos+bits<=b.end ? 0 : -1;
}

int ub_xg_read(const uint8_t *au, uint32_t len, struct ub_aud_struct *key, struct ub_aud_xll *h) {
 struct ub_aud_struct base;
 if (len<UB_DTS_HEADER || len>32768) return -1;
 unsigned split=ub_dts_key(au,&base);
 /* Stock MA sync (AVCORE 1.82 and 1.85, 0x8139c4) needs a dword-sized core.
  * ub_exss accepts padding too: the PCM decoder reads the dialogue level through it. */
 if (!split || (split&3) || len<split+9) return -1;
 if ((au[4]&2) && ub_xg_crc(au+4,9)) return UB_AUD_FRAME_CORRUPT;
 const uint8_t *ex=au+split;
 unsigned hs=((be16(ex+5)>>5)&255)+1;
 if (hs<10 || hs>=len-split) return -1;
 if (ub_xg_crc(ex+5,hs-5)) return 1;
 if (ub_exss(au,ex,h)!=len || h->xbr || h->xxch) return -1;
 *key=(struct ub_aud_struct){.coding=0x86,.u.xll={base.u.dts[1],base.u.dts[3],h->sets,h->depth},
                            .speakers=h->speakers};
 const uint8_t *p=ex+hs;
 uint32_t n=len-split-hs;
 if (h->fragment==1) return 0;
 if (h->fragment==2) return n>=4 && h->offset<=n-4 && be32(p+h->offset)==0x41a29547 ? 0 : -1;
 struct br b={p,0,n*8};
 if (take(&b,32)!=0x41a29547 || take(&b,4)) return -1;
 uint32_t at=take(&b,8)+1;
 /* ETSI TS 102 114 table 8-1: 74 fixed bits, the declared frame
  * size width, optional reserved bits, byte alignment and CRC16. */
 if (at<12 || at>n) return -1;
 if (ub_xg_crc(p+4,at-4)) return 1;
 b.end=(at-2)*8;
 unsigned width=take(&b,5)+1;
 if (at<((74+width+7)>>3)+2) return -1;
 unsigned minus=take(&b,width);
 if (minus!=n-1) {
  if (minus>=n || minus<at) return -1;
  n=minus+1; /* head of the following frame shares this asset */
 }
 h->sets=take(&b,4)+1;
 if (h->sets>UB_AUD_XLL_SETS || (h->sets==2 && h->channels<7)) return -1;
 key->u.xll[2]=h->sets;
 unsigned log=take(&b,4);
 if (log>10 || log+take(&b,4)!=(h->rate==13 ? 10u : 9u)) return -1;
 unsigned bits=take(&b,5)+1;
 skip(&b,2);
 unsigned scalable=take(&b,1);
 h->mask_bits=take(&b,5)+1;
 if (b.pos+4*scalable>b.end) return -1;
 for (unsigned i=0; i<h->sets; i++) {
  int rc=xg_set(p,n,i,scalable ? bits : 0,&at,h);
  if (rc) return rc;
 }
 /* NAVI accounts for every byte except dword padding. Only the object profiles may have a trailer. */
 unsigned entries=(unsigned)h->sets<<log, nav=((entries*bits+7)>>3)+2;
 if (nav>n-at) return -1;
 if (ub_xg_crc(p+at,nav)) return 1;
 b=(struct br){p,at*8,(at+nav-2)*8};
 at+=nav;
 for (unsigned i=0; i<entries; i++) {
  uint32_t minus_one=take(&b,bits);
  if (minus_one>=n-at) return -1;
  at+=minus_one+1;
 }
 at=(at+3)&~3u;
 if (at==n) return 0;
 if (at+4>n) return -1;
 uint32_t sync=be32(p+at);
 return sync==0x02000850 || (sync>>1)==(0xf14000d0u>>1) ? 0 : -1;
}

/* ---------------------------------------------------------------- TrueHD (no AC-3 core) */

/* Divide the header starting after the two flags by x^8+x^4+x^3+x^2+1, without appending zero bits. */
uint8_t ub_aud_thd_crc(const uint8_t *sd, uint32_t bits) {
 uint32_t i, c = 0;
 for (i = 2; i < bits; i++) {
  c = (c << 1) ^ (c & 128u ? 0x11du : 0u);
  c ^= sd[i >> 3] >> (7u - (i & 7u)) & 1u;
 }
 return (uint8_t)c;
}

uint32_t ub_thd_size(const uint8_t *p) { return (be16(p)&4095u)*2u; }

/* The mono presentation maps the stereo base to one output without
 * coding additional channels. A fourth substream is
 * carried intact but never synthesized or interpreted as a restart. */
static int restart(const uint8_t *sd, uint32_t n, unsigned k, struct ub_thd_frame *s) {
 struct br b={sd,0,n*8};
 unsigned sync=take(&b,16), ot=take(&b,16);
 unsigned min=take(&b,4), max=take(&b,4), channels=take(&b,4)+1, seen=0;
 if (!k) s->time.output=(uint16_t)ot;
 if (ot!=s->time.output || channels!=(k==0 ? 2u : s->mono ? 1u : k==1 ? 6u : 8u) ||
     max>=8 || min>max+1 || (max>=min && max>=channels) ||
     (sync!=(k ? 0xf1eb : 0xf1ea) && !(sync==0xf1ea && k==1 && channels<=6))) return -1;
 b.pos=115;
 for (unsigned i=0;i<channels;i++) {
  unsigned ch=take(&b,6);
  if (ch>=channels || (seen & (1u<<ch))) return -1;
  seen|=1u<<ch;
 }
 unsigned bits=b.pos, sum=take(&b,8);
 return b.pos>b.end || sum!=ub_aud_thd_crc(sd,bits) ? -1 : 0;
}

/* Probe requires a major. Only the directory and major headers are
 * needed for the index. Recheck all protected payloads at use. */
int ub_thd_read(const uint8_t *au, uint32_t len, unsigned sub, int headers, struct ub_thd_frame *s) {
 if (len<8 || ub_thd_size(au)!=len) return -1;
 const uint8_t *ms=au+4;
 unsigned hdr=4, end[4], chk[4], start=0;
 *s=(struct ub_thd_frame){.major=be16(ms)==0xf872 && be16(ms+2)==0x6fba};
 s->time.input=(uint16_t)be16(au+2);
 if (s->major) {
  if (len<32) return -1;
  unsigned size=28+((ms[25]&1) ? 2+2*(ms[26]>>4) : 0);
  if (size>len-4) return -1;
  if ((ub_aud_crc(ms,size-4,0x2d,16,0)^be16(ms+size-4))!=be16(ms+size-2)) return 1;
  unsigned count=ms[16]>>4;
  unsigned fmt=be32(ms+4), high=fmt>>28, six=(fmt>>15)&31, eight=fmt&8191;
  s->mono=six==2 && eight==2;
  s->fs=high ? 4 : 1;
  s->pdr=be16(ms+14)&32767;
  if (be16(ms+8)!=0xb752 || high>1 || (fmt&0x0f000000) || !s->pdr ||
      s->pdr*(high ? 6000u : 3000u)>18000000u || (sub && sub!=count) ||
      (count==1 ? six!=1 || eight!=1 : count==2 ? !s->mono && (six!=15 || eight!=15) :
       six!=15 || eight!=0x4f) || (ms[16]&3)!=(count==4 ? 3 : 0)) return -1;
  sub=count;
  hdr+=size;
 }
 if (!sub || sub>4) return -1;
 s->sub=(uint8_t)sub;
 unsigned base=hdr;
 for (unsigned k=0;k<sub;k++) {
  if (base+2>len) return -1;
  unsigned word=be16(au+base);
  base+=word&0x8000 ? 4 : 2;
  if (base>len || ((word>>14)&1)==s->major) return -1;
  chk[k]=(word>>13)&1;
  end[k]=(word&4095)*2;
 }
 unsigned x=parity(au,4)^parity(au+hdr,base-hdr);
 if (((x^(x>>4))&15)!=15) return 1;
 for (unsigned k=0;k<sub;k++) {
  if (end[k]<=start || end[k]>len-base) return -1;
  unsigned n=end[k]-start;
  const uint8_t *sd=au+base+start;
  if (chk[k]) {
   if (n<3) return -1;
   if (!headers && ((parity(sd,n-2)^sd[n-2])!=0xa9 ||
       (ub_aud_crc(sd,n-3,0x63,8,0x3c)^sd[n-3])!=sd[n-1])) return 1;
  }
  if (s->major && k<3) {
   s->off[k]=(uint16_t)(base+start);
   if (restart(sd,n-2*chk[k],k,s)) return 1;
  }
  start=end[k];
 }
 return 0;
}

/* O advances by spa. Relative to the new arrival, the oldest queued
 * output is delay-count*spa. Charge simultaneous arrivals first. */
int ub_thd_push(struct ub_thd_fifo *q,unsigned bytes,unsigned delay,unsigned spa,unsigned pdr) {
 unsigned step=q->delay+spa-delay;
 if (q->count && (step>65535 || step<q->cost)) return -1;
 if (!bytes || !pdr || 128*bytes>pdr*delay) return -1;
 while (q->count*spa>delay) {
  q->bytes-=q->len[q->head];
  q->head=(q->head+1)&2047;
  q->count--;
 }
 if (q->bytes+bytes>120000) return -1;
 q->len[(q->head+q->count++)&2047]=bytes;
 q->bytes+=bytes; q->delay=delay;
 q->cost=ub_clip_div(128*bytes+pdr-1,pdr,NULL);
 return 0;
}
