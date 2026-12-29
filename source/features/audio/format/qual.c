/* The qualified tuples (qual.h). Payload code: no '/' or '%'. */
#include "features/audio/format/qual.h"
#include <string.h>

#define LPCM(fs_, pres, bits_, h0, h1, h2, h3) \
 { { .coding = 0x80, .sid = 0xbd, .fs = fs_, .presentation = pres, .bits = bits_, \
     .structure = { .coding = 0x80, .u.lpcm = { h0, h1, h2, h3 } } }, UB_AUD_GEN_LPCM }

#define PCM(fs,p,b,n,h) LPCM(fs,p,b,(n)>>8,(n)&255,h|fs,b==16 ? 0x40 : 0xc0)
#define WAV(p,ch,h) PCM(1,p,16,480*ch,h), PCM(1,p,24,720*ch,h), PCM(4,p,16,960*ch,h), PCM(4,p,24,1440*ch,h)
static const struct ub_aud_qual table[] = {
 /* First is the unbound reserve's stereo 48 kHz, 16-bit layout. */
 WAV(3,2,0x30), WAV(6,6,0x90), WAV(6,8,0xb0),
 WAV(1,2,0x10), /* mono has one unused slot per sample */
 PCM(5,3,16,3840,0x30), PCM(5,3,24,5760,0x30),
 { { .coding = 0 }, UB_AUD_GEN_NONE }     /* the end */
};

void ub_aud_tuple_make(struct ub_aud_tuple *t, uint8_t coding, const struct ub_clip_stream *st, uint8_t fs,
                       uint8_t presentation, uint8_t bits, const struct ub_aud_struct *structure) {
 memset(t, 0, sizeof *t);
 t->coding = coding;
 t->sid = st->sid;
 t->ext = st->sid == 0xfd ? st->ext : 0u;
 t->ext2 = st->ext2;
 t->fs = fs;
 t->presentation = presentation;
 t->bits = coding == 0x80 ? bits : 0u;
 if (coding == 0x80) {                    /* LPCM: its structure is the header every PES carries */
  t->structure.coding = 0x80;
  memcpy(t->structure.u.lpcm, st->priv, 4);
 } else t->structure = *structure;
}

int ub_aud_tuple_same(const struct ub_aud_tuple *a, const struct ub_aud_tuple *b) {
 return ub_aud_key_same(&a->structure,&b->structure) && a->coding == b->coding && a->sid == b->sid && a->ext == b->ext && a->ext2 == b->ext2 && a->fs == b->fs &&
        a->presentation == b->presentation && a->bits == b->bits;
}

/* Variable frame geometry is checked by the parser, not by comparing
 * a tuple with the byte count and metadata of a particular frame. */
static unsigned generator(const struct ub_aud_tuple *t) {
 const uint8_t *k=t->structure.u.dts;
 unsigned c=t->coding, p=t->presentation, rate=t->fs;
 int split=c==0x85 || c==0x86 || (c==0x84 && k[4]==UB_DD_PAIR);
 if (c!=t->structure.coding || t->sid!=0xfd || t->bits || (rate!=1 && rate!=4) ||
     t->ext!=(c==0x83 || (c==0x84 && !split) ? 0x72 : 0x71) || t->ext2!=(split ? 0x72 : 0)) return 0;
 if (c==0x81 || c==0x84) {
  /* acmod*2+lfeon. AC-3 except dual mono. DD+ mono, stereo, 5.0 and 5.1. */
  unsigned seen=c==0x81 ? 0xfffcu : 0xc014u;
  if (rate!=1 || k[2]>7 || k[3]>1 || !(seen>>(k[2]*2+k[3])&1) ||
      p!=(k[3] || k[2]>2 ? 6 : k[2]==1 ? 1 : 3)) return 0;
  if (c==0x81) return k[0]<38 && (k[1]==6 || k[1]==8) ? UB_AUD_GEN_AC3 : 0;
  return k[0]<=3 && k[1]==16 && (!k[4] || (p==6 && (k[4]<=2 || (split && k[0]==3)))) ? UB_AUD_GEN_EAC3 : 0;
 }
 if (c==0x83) return k[0] && k[0]<=4 && (k[3]&1)==(rate==4) &&
   p==(k[3]&2 ? 1 : k[0]==1 ? 3 : 6) ? UB_AUD_GEN_THD : 0;
 unsigned mode=c==0x86 ? k[0] : k[1];
 unsigned lfe=c==0x86 ? k[1] : k[3];
 if (!ub_dts_bed(mode) || lfe>2 || p!=ub_dts_presentation(mode,lfe)) return 0;
 /* Bare DTS uses a subset of the beds available inside HD. */
 if (c==0x82 && !(0xdcc31u>>(2*mode+!!lfe)&1)) return 0;
 if (c==0x86) return k[2]>=1 && k[2]<=2 && (k[3]==16 || k[3]==24) ? UB_AUD_GEN_XLL : 0;
 return k[0]==16 && k[2]==13 && rate==(k[4]==2 ? 4 : 1) &&
   (c==0x82 ? k[4]<=2 : c==0x85 && k[4]>=6 && k[4]<=8) ? UB_AUD_GEN_DTS : 0;
}
const struct ub_aud_qual *ub_aud_qual_find(const struct ub_aud_tuple *t, const struct ub_aud_qual *extra) {
 static const struct ub_aud_qual coded[]={
  [UB_AUD_GEN_AC3]={.gen=UB_AUD_GEN_AC3}, [UB_AUD_GEN_EAC3]={.gen=UB_AUD_GEN_EAC3},
  [UB_AUD_GEN_DTS]={.gen=UB_AUD_GEN_DTS}, [UB_AUD_GEN_XLL]={.gen=UB_AUD_GEN_XLL},
  [UB_AUD_GEN_THD]={.gen=UB_AUD_GEN_THD}};
 unsigned gen=generator(t);
 if (gen) return coded+gen;
 const struct ub_aud_qual *q;
 for (q = table; q->t.coding; q++)
  if (ub_aud_tuple_same(&q->t,t)) return q;
 for (q = extra; q && q->t.coding; q++)
  if (ub_aud_tuple_same(&q->t,t)) return q;
 return 0;
}

const struct ub_aud_qual *ub_aud_qual_table(uint32_t *n) {
 const struct ub_aud_qual *q = table;
 while (q->t.coding) q++;
 *n = (uint32_t)(q - table);
 return table;
}
