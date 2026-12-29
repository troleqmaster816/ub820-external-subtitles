/* Silence generators (silence.h). No '/' or '%' (payload code). */
#include "features/audio/format/silence.h"
#include "features/audio/clip/geometry.h"
#include <string.h>

const uint8_t ub_aud_lpcm_default[4] = { 0x03, 0xc0, 0x31, 0x40 };   /* 960 bytes, 2.0 (3), 48 kHz (1), 16 bit (1) */

/* ---------------------------------------------------------------- bits */

/* A bit writer over a zeroed p[0..bits/8); p 0 only counts (the shape's dry run of the same code). */
struct bw { uint8_t *p; uint32_t cap, pos; uint8_t over; };
static void put(struct bw *w, uint32_t k, uint32_t v) {
 uint32_t i;
 for (i = 0; i < k; i++, w->pos++) {
  if (w->pos >= w->cap) { w->over = 1; return; }
  if (w->p && (v >> (k - 1u - i) & 1u)) w->p[w->pos >> 3] |= (uint8_t)(0x80u >> (w->pos & 7u));
 }
}
/* k bits of src from bit from */
static void put_from(struct bw *w, const uint8_t *src, uint32_t from, uint32_t k) {
 uint32_t i;
 for (i = 0; i < k; i++) put(w, 1, src[(from + i) >> 3] >> (7u - ((from + i) & 7u)) & 1u);
}
static uint32_t be16(const uint8_t *p) { return (uint32_t)p[0] << 8 | p[1]; }
/* ---------------------------------------------------------------- LPCM */

/* The AU length a BD LPCM header describes (1.0, 2.0, 5.1, 7.1 at a qualified rate,
 * 16 or 24 bit, 5 ms per AU), checked against the header's own size field; 0 when it describes none of them. */
static uint32_t lpcm_len(const uint8_t *h) {
 uint32_t ch, spa, sb, len;
 switch (h[2] >> 4) { case 1: case 3: ch = 2; break; case 9: ch = 6; break; case 11: ch = 8; break; default: return 0; }
 switch (h[2] & 15u) { case 1: spa = 240; break; case 4: spa = 480; break; case 5: spa = 960; break; default: return 0; }
 switch (h[3]) { case 1u << 6: sb = 2; break; case 3u << 6: sb = 3; break; default: return 0; }
 len = spa * ch * sb;
 if (len!=((uint32_t)h[0]<<8 | h[1])) return 0;
 return h[2]>>4==1 ? len>>1 : len; /* packer adds the unused mono slot */
}

void ub_aud_lpcm_desc(const uint8_t hdr[4], struct ub_aud_desc *d) {
 memset(d, 0, sizeof *d);
 d->coding = UB_AUD_LPCM_CODING;
 d->gen = UB_AUD_GEN_LPCM;
 d->len = 4;
 memcpy(d->d, hdr, 4);
}

/* ---------------------------------------------------------------- AC-3 and E-AC-3 (ATSC A/52 and its Annex E) */

/* Frame count, then one record and the byte-rounded BSI per frame. */
#define DD_REC 9u
struct dd_rec { uint32_t bytes, hdr_bits, bsid, strmtyp, acmod, lfeon, nblk; const uint8_t *hdr; };

static int dd_rec(const struct ub_aud_desc *d, uint32_t *at, struct dd_rec *r) {
 if (*at + DD_REC > d->len) return -1;
 const uint8_t *q=d->d+*at;
 r->bytes=be16(q); r->hdr_bits=be16(q+2);
 r->bsid=q[4]; r->strmtyp=q[5]; r->acmod=q[6]; r->lfeon=q[7]; r->nblk=q[8];
 r->hdr=q+DD_REC;
 *at+=DD_REC+((r->hdr_bits+7)>>3);
 if (*at>d->len) return -1;
 if (r->bytes < 8u || r->bytes > 4096u || (r->bytes & 1u) || r->hdr_bits < 40u || r->lfeon > 1u) return -1;
 if (r->bsid==8 || r->bsid==6)
  return r->nblk==6 && !r->strmtyp && r->acmod && r->acmod<=7 ? 0 : -1;
 if (r->bsid<11 || r->bsid>16 || r->strmtyp>1 || (r->strmtyp ? r->acmod!=5 : r->acmod!=7 && r->acmod!=1 && r->acmod!=2)) return -1;
 return r->nblk==1 || r->nblk==2 || r->nblk==3 || r->nblk==6 ? 0 : -1;
}

/* every full-bandwidth channel's exponents, once (A/52 7.1): chbwcod 0 (73 bins), D45 (6 groups), the absolute
 * exponent 15 then +2 +2 +2, +2 +1 0 and no change: 24 (the quietest) from bin 21 on; gainrng 0. The LFE's 7 bins in
 * D15 (2 groups) the same way. */
static void dd_exps(struct bw *w, uint32_t nf, uint32_t lfe) {
 uint32_t ch, g;
 for (ch = 0; ch < nf; ch++) put(w, 6, 0);                     /* chbwcod */
 for (ch = 0; ch < nf; ch++) {
  put(w, 4, 15);
  put(w, 7, 124);                                              /* (4,4,4) - 2: +2 +2 +2 */
  put(w, 7, 117);                                              /* (4,3,2) - 2: +2 +1 0 */
  for (g = 2; g < 6u; g++) put(w, 7, 62);                      /* 0 0 0 */
  put(w, 2, 0);                                                /* gainrng */
 }
 if (lfe) { put(w, 4, 15); put(w, 7, 124); put(w, 7, 117); }
}

/* An AC-3 frame's six audio blocks (A/52 5.4.3): *b1 the bit after block 1 (it must lie in the first 5/8). */
static void ac3_blocks(struct bw *w, const struct dd_rec *r, uint32_t *b1) {
 static const uint8_t nfchans[8] = { 2, 1, 2, 3, 3, 4, 4, 5 };        /* A/52 table 5.8 */
 uint32_t nf = nfchans[r->acmod & 7u], blk, ch;
 for (blk = 0; blk < 6u; blk++) {
  put(w, nf, 0);                                               /* blksw */
  put(w, nf, 0);                                               /* dithflag: no dither (bap 0 would play noise) */
  put(w, 1, 0);                                               /* dynrnge */
  put(w, blk ? 1u : 2u, blk ? 0u : 2u);                        /* cplstre (block 0: 1, cplinu 0) */
  if (r->acmod == 2u) put(w, blk ? 1u : 5u, blk ? 0u : 16u);   /* rematstr (block 0: 1, four rematflg 0) */
  for (ch = 0; ch < nf; ch++) put(w, 2, blk ? 0u : 3u);        /* chexpstr: D45, then reuse */
  if (r->lfeon) put(w, 1, !blk);                               /* lfeexpstr */
  if (!blk) {
   dd_exps(w, nf, r->lfeon);
   /* baie: sdcycod 2, fdcycod 1, sgaincod 1, dbpbcod 2, floorcod 7 */
   put(w, 1, 1); put(w, 2, 2); put(w, 2, 1); put(w, 2, 1); put(w, 2, 2); put(w, 3, 7);
   /* snroffste: csnroffst 0; per channel fsnroffst 0, fgaincod 0 (snroffset -960) */
   put(w, 1, 1); put(w, 6, 0);
   for (ch = 0; ch < nf + r->lfeon; ch++) put(w, 7, 0);
  } else {
   put(w, 1, 0);                                               /* baie */
   put(w, 1, 0);                                               /* snroffste */
  }
  put(w, 1, 0);                                                /* deltbaie */
  put(w, 1, 0);                                                /* skiple */
  if (blk == 1u) *b1 = w->pos;
 }
}

/* An E-AC-3 frame's audfrm and blocks (A/52 E.1.2.3-4): AC-3 style exponent strategies, no AHT, frame SNR offsets 0,
 * dither flags sent (0), default bit allocation, no coupling, spectral extension, transient or block start data. */
static void eac3_blocks(struct bw *w, const struct dd_rec *r) {
 uint32_t nf = r->acmod<=2 ? r->acmod : r->strmtyp ? 4 : 5, blk, ch;
 if (r->nblk == 6u) { put(w, 1, 1); put(w, 1, 0); }            /* expstre, ahte */
 put(w, 2, 0);                                                 /* snroffststrat */
 put(w, 1, 0);                                                 /* transproce */
 put(w, 1, 0);                                                 /* blkswe */
 put(w, 1, 1);                                                 /* dithflage (0 would dither every channel) */
 put(w, 1, 0);                                                 /* bamode */
 put(w, 1, 0);                                                 /* frmfgaincode */
 put(w, 1, 0);                                                 /* dbaflde */
 put(w, 1, 0);                                   /* skipflde */
 put(w, 1, 0);                                                 /* spxattene */
 if (nf>1) put(w, r->nblk, 0);                        /* block 0's cplinu, then each block's cplstre */
 for (blk = 0; blk < r->nblk; blk++)
  for (ch = 0; ch < nf; ch++) put(w, 2, blk ? 0u : 3u);       /* chexpstr */
 if (r->lfeon) for (blk = 0; blk < r->nblk; blk++) put(w, 1, !blk);
 if (!r->strmtyp) {                                            /* the converter's exponent strategies */
  if (r->nblk == 6u) for (ch = 0; ch < nf; ch++) put(w, 5, 0);
  else put(w, 1, 0);
 }
 put(w, 6, 0);                                                 /* frmcsnroffst */
 put(w, 4, 0);                                                 /* frmfsnroffst */
 if (r->nblk > 1u) put(w, 1, 0);                               /* blkstrtinfoe */
 for (blk = 0; blk < r->nblk; blk++) {
  put(w, nf, 0);                                               /* dithflag */
  put(w, 1, 0);                                               /* dynrnge */
  put(w, 1, 0);                                                /* block 0: spxinu; then spxstre */
  if (nf==2) put(w,blk ? 1 : 4,0); /* first rematflg, then rematstr */
  if (!blk) dd_exps(w, nf, r->lfeon);
  if (!r->strmtyp) put(w, 1, 0);                               /* convsnroffste */
 }
}

/* x^e modulo the CRC polynomial x^16 + x^15 + x^2 + 1 */
static uint32_t crc_mul(uint32_t a, uint32_t b) {
 uint32_t r = 0, i;
 for (i = 16; i-- > 0;) {
  r <<= 1;
  if (r & 0x10000u) r ^= 0x18005u;
  if (b >> i & 1u) r ^= a;
 }
 return r;
}
static uint32_t crc_xpow(uint32_t e) {
 uint32_t r = 1, x = 2;
 for (; e; e >>= 1) {
  if (e & 1u) r = crc_mul(r, x);
  x = crc_mul(x, x);
 }
 return r;
}

/* One silence frame of record r at out (r->bytes, zeroed; out 0: the dry run): 0, or -1 when it does not fit. */
static int dd_frame(const struct dd_rec *r, uint8_t *out) {
 struct bw w = { out, r->bytes << 3, 0, 0 };
 uint32_t b1 = 0, words = r->bytes >> 1, n58 = 2u * ((words >> 1) + (words >> 3));
 put_from(&w, r->hdr, 0, r->hdr_bits);
 if (r->bsid <= 8u) ac3_blocks(&w, r, &b1);
 else eac3_blocks(&w, r);
 /* the rest are auxiliary bits (0), auxdatae 0, crcrsv 0 and crc2: 18 bits */
 if (w.over || w.pos > (r->bytes << 3) - 18u || (r->bsid <= 8u && b1 > n58 << 3)) return -1;
 if (!out) return 0;
 if (r->bsid <= 8u) {
  /* crc1 (bytes 2-3) makes the CRC of [2, n58) zero: with them 0 the CRC is c0 = R(x) x^16 mod P, and crc1 adds
   * crc1(x) x^(8 (n58 - 2)) mod P, so crc1 = c0 x^-(8 (n58 - 2)); x has order 32767 modulo P ((x + 1) times a
   * primitive degree-15 factor), and 8 (n58 - 2) < 32767 for every frame (n58 <= 2400) */
  uint32_t c;
  out[2] = out[3] = 0;
  c = crc_mul(ub_aud_crc(out + 2, n58 - 2u, 0x8005u, 16, 0), crc_xpow(32767u - ((n58 - 2u) << 3)));
  out[2] = (uint8_t)(c >> 8);
  out[3] = (uint8_t)c;
 }
 {
  uint32_t c = ub_aud_crc(out + 2, r->bytes - 4u, 0x8005u, 16, 0);
  out[r->bytes - 2u] = (uint8_t)(c >> 8);
  out[r->bytes - 1u] = (uint8_t)c;
 }
 return 0;
}

/* the group described by ref: 0, *len (its bytes) and *blocks (the first frame's), every frame fits */
static int dd_shape(const struct ub_aud_desc *ref, uint32_t *len, uint32_t *blocks) {
 uint32_t at = 1, i, n;
 struct dd_rec r;
 if (ref->len < 1u || (n = ref->d[0]) < 1u || n > UB_AUD_DD_FRAMES) return -1;
 *len = 0;
 for (i = 0; i < n; i++) {
  if (dd_rec(ref, &at, &r) || dd_frame(&r, 0)) return -1;
  /* the group: 0x81 one AC-3 frame; 0x84 an AC-3 or independent frame first, every later one E-AC-3 */
  if (ref->gen == UB_AUD_GEN_AC3 ? (n != 1u || r.bsid > 8u) : (i ? r.bsid <= 8u : r.bsid > 8u && r.strmtyp)) return -1;
  if (!i) *blocks = r.nblk;
  *len += r.bytes;
 }
 return at == ref->len ? 0 : -1;
}

/* Pin each component separately. If a later BSI needs more room,
 * use the already checked initial BSI for the whole silent group. */
void ub_dd_pin(struct ub_aud_desc *d,const struct ub_aud_desc *initial) {
 uint32_t a=1,b=1;
 for (unsigned i=0;i<d->d[0];i++) {
  struct dd_rec cur,first;
  uint8_t *q=d->d+a;
  if (dd_rec(d,&a,&cur) || dd_rec(initial,&b,&first)) goto fallback;
  cur.bytes=first.bytes;
  if (dd_frame(&cur,NULL)) goto fallback;
  q[0]=cur.bytes>>8; q[1]=cur.bytes;
  uint8_t *h=q+DD_REC;
  if (cur.bsid<=8) h[4]=first.hdr[4];
  else { unsigned size=(cur.bytes>>1)-1; h[2]=(h[2]&0xf8)|(size>>8); h[3]=size; }
 }
 return;
fallback:
 *d=*initial;
}

static int dd_au(const struct ub_aud_desc *ref, uint8_t *out) {
 uint32_t at = 1, i, o = 0;
 struct dd_rec r;
 for (i = 0; i < ref->d[0]; i++) {
  if (dd_rec(ref, &at, &r) || dd_frame(&r, out + o)) return -1;
  o += r.bytes;
 }
 return 0;
}

/* Keep file bytes intact. The generated bed carries no objects,
 * so clear ec3_extension_type_a only in its copied BSI. */
static int dd_ref(const struct ub_dd *s, const uint8_t *au, uint32_t len, struct ub_aud_desc *d) {
 uint32_t o=0, at=1;
 d->d[0]=s->n;
 for (unsigned i=0;i<s->n;i++) {
  const struct ub_aud_dd_frame *f=s->f+i;
  unsigned hb=(f->hdr_bits+7u)>>3;
  if (f->bytes>len-o || hb>f->bytes || DD_REC+hb>UB_AUD_DESC_MAX-at) return -1;
  uint8_t *q=d->d+at, *header=q+DD_REC;
  q[0]=f->bytes>>8; q[1]=(uint8_t)f->bytes;
  q[2]=f->hdr_bits>>8; q[3]=(uint8_t)f->hdr_bits;
  q[4]=f->bsid; q[5]=f->strmtyp; q[6]=f->acmod; q[7]=f->lfeon;
  q[8]=f->numblkscod==3 ? 6 : f->numblkscod+1;
  memcpy(header,au+o,hb);
  /* Let the decoder group short silent frames into six blocks. */
  if (f->group_bit) header[f->group_bit>>3]&=~(0x80u>>(f->group_bit&7));
  if (f->joc_bit) header[f->joc_bit>>3]&=~(0x80u>>(f->joc_bit&7));
  if (f->hdr_bits&7) header[hb-1]&=(uint8_t)(0xff00u>>(f->hdr_bits&7));
  at+=DD_REC+hb;
  o+=f->bytes;
 }
 d->len=(uint16_t)at;
 return o==len ? 0 : -1;
}

#define DTS_HDR_BITS 104u                  /* the frame header up to DIALNORM, with no header CRC */
/* One subframe, two subbands per channel, all allocations zero. */
static void dts_channels_zero(struct bw *w, unsigned nch) {
 static const uint8_t sel_bits[10] = { 1, 2, 2, 2, 2, 3, 3, 3, 3, 3 };
 uint32_t ch,n;
 for (ch = 0; ch < nch; ch++) put(w, 5, 0);                    /* SUBS: 2 subbands */
 for (ch = 0; ch < nch; ch++) put(w, 5, 1);                    /* VQSUB: no VQ subband */
 for (ch = 0; ch < nch; ch++) put(w, 3, 0);                    /* JOINX */
 for (ch = 0; ch < nch; ch++) put(w, 2, 0);                    /* THUFF */
 for (ch = 0; ch < nch; ch++) put(w, 3, 0);                    /* SHUFF */
 for (ch = 0; ch < nch; ch++) put(w, 3, 5);                    /* BHUFF: 4-bit linear */
 for (n = 0; n < 10u; n++) for (ch = 0; ch < nch; ch++) put(w, sel_bits[n], 0);   /* SEL */
 for (n = 0; n < 10u; n++) for (ch = 0; ch < nch; ch++) put(w, 2, 0);             /* ADJ (SEL 0 has one) */
}
/* Stock 1.82/1.85 MA (AVCORE 0x81694c) reads transitions even on empty bands when two
 * subsubframes share a subframe. Give each its own subframe so the HD format survives silence. */
static void dts_body(struct bw *w,const struct ub_aud_struct *key,unsigned parts) {
 unsigned ch=ub_dts_speakers(ub_dts_bed(key->u.dts[1])), lfe=key->u.dts[3];
 put(w,4,parts-1); put(w,3,ch-1);
 dts_channels_zero(w,ch);
 for (unsigned i=0;i<parts;i++) {
  put(w,2,2-parts);
  w->pos+=3+10*ch; /* partial samples, prediction and allocations */
  if (lfe) w->pos+=8+(32u>>(parts-1))*lfe;
  if (parts==1 && (w->p[10]&8)) put(w,16,0xffff);
  put(w,16,0xffff);
 }
}

/* ---------------------------------------------------------------- DTS-HD MA */

/* Core header, ExSS header length and XLL size position (big-endian pairs), set
 * count, mask width, rate, the ExSS header, then per set: static bit count (two bytes), channels, static bits.
 * The reference is self-contained even after the reader reuses the AU buffer. The fields every AU of one stream
 * may vary and the writer replaces (the three sizes, the header CRC, each set's residual mask) are stored as
 * zero sizes and CRC and an all-ones mask. Other ExSS metadata stays specific to the reference AU. */
#define XLL_MAP 9u
static void store16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)(v >> 8); p[1] = (uint8_t)v; }
static void clear_bits(uint8_t *p, uint32_t from, uint32_t k) {
 for (; k; k--, from++) p[from >> 3] &= (uint8_t)~(0x80u >> (from & 7u));
}
static void core_ref(uint8_t *out,const uint8_t *p) {
 memcpy(out,p,11);
 memcpy(out+11,p+11+((p[4]&2) ? 2 : 0),2);
 out[4]=0xfc|(out[4]&1); /* normal frame, no HCRC */
 out[9]&=0xf1; /* DYNF, TIMEF and AUXF off */
}
static int xll_ref(const struct ub_aud_xll *h,const uint8_t *au,struct ub_aud_desc *d) {
 uint8_t *map=d->d+UB_DTS_HEADER, *ex=map+XLL_MAP;
 uint32_t i,at=UB_DTS_HEADER+XLL_MAP+h->hs;
 if (h->fragment || at>UB_AUD_DESC_MAX) return -1;
 core_ref(d->d,au);
 store16(map,h->hs); store16(map+2,h->pos_xll);
 map[4]=h->sets; map[5]=h->mask_bits; map[6]=h->rate;
 store16(map+7,h->asset_pos);
 memcpy(ex,au+h->core,h->hs);
 clear_bits(ex,51,16);
 clear_bits(ex,h->asset_pos,16);
 clear_bits(ex,(h->hs-2)*8,16);
 if (h->xbr || h->xxch) {
  if (!h->xbr) map[4]=4;
  clear_bits(ex,h->pos_xll,h->xbr && h->xxch ? 28 : 14);
  d->len=at;
  return 0;
 }
 clear_bits(ex,h->pos_xll,16);
 /* A distinct stream ID prevents either join from continuing a partial XLL frame. */
 ex[(h->id_pos+2)>>3]^=0x80u>>((h->id_pos+2)&7);
 for (i = 0; i < h->sets; i++) {
  const struct ub_aud_xll_set *c = &h->set[i];
  uint32_t from = ((uint32_t)c->start << 3) + 10u, bits = c->static_end - from, bytes = (bits + 7u) >> 3;
  struct bw w;
  if (3u + bytes > UB_AUD_DESC_MAX - at) return -1;
  store16(d->d + at, bits);
  d->d[at + 2u] = c->channels;
  w = (struct bw){ d->d + at + 3u, bytes << 3, 0, 0 };
  put_from(&w, au + h->core + h->hs, from, bits);
  w.pos = 4;
  put(&w, c->channels, (1u << c->channels) - 1u);              /* residual mask after the channel count */
  at += 3u + bytes;
 }
 d->len = (uint16_t)at;
 return 0;
}

/* Pad to the next byte and append a big-endian CRC-16 over the bytes starting at from. */
static void xll_crc(struct bw *w, uint32_t from) {
 put(w, (-w->pos) & 7u, 0);
 put(w, 16, w->p && !w->over ? ub_aud_crc(w->p + from, (w->pos >> 3) - from, 0x1021u, 16, 0xffffu) : 0);
}

/* Two DSYNC words distributed as in the core. Use the same
 * zero-allocation coding header for the extra centre or rear pair. */
static void dts_extra(struct bw *w, unsigned ch,unsigned parts) {
 dts_channels_zero(w,ch);
 if (ch==2) xll_crc(w,11);
 for (unsigned i=0;i<parts;i++) { w->pos+=10*ch; put(w,32u>>(parts-1),0xffffffff); }
}
/* map[4]: 1 5.1 (one XBR set), 2 7.1 (one set and XXCH), 3 6.1 (sets
 * for the five core channels and the XCh back centre), 4 XXCH alone. */
static int hra_silence(const struct ub_aud_desc *d,uint8_t *e,unsigned *len) {
 const uint8_t *map=d->d+UB_DTS_HEADER;
 unsigned header=be16(map), pos=be16(map+2), asset=be16(map+7), kind=map[4], six=kind&1;
 if (d->len!=UB_DTS_HEADER+XLL_MAP+header || header<10 || asset+16>pos || !kind || kind>4 ||
     pos+(kind==2 ? 28 : 14)>(header-2)*8) return -1;
 unsigned bytes=kind==4 ? 0 : kind==3 ? 32 : 24, hs=kind==3 ? 16 : six ? 14 : 13;
 *len=header+bytes+(six ? 0 : 40);
 if (!e) return 0;
 memcpy(e,map+XLL_MAP,header);
 struct bw w={e,header*8,51,0};
 put(&w,16,*len-1); w.pos=asset; put(&w,16,*len-header-1);
 w.pos=pos;
 if (bytes) put(&w,14,bytes-1);
 if (!six) put(&w,14,39);
 w.pos=(header-2)*8;
 xll_crc(&w,5);
 if (bytes) {
  w=(struct bw){e+header,bytes*8,0,0};
  put(&w,32,0x655e315e); put(&w,6,hs-1); put(&w,2,kind==3);
  put(&w,14,bytes-hs-1-6*(kind==3));   /* the core channels' set: ten bytes, eleven for 7.1 */
  if (kind==3) put(&w,14,5);           /* six bytes: the back centre */
  put(&w,1,0); put(&w,3,4);
  if (kind==3) { w.pos+=27; put(&w,3,0); }
  w.pos=(hs-2)*8; /* one band each */
  xll_crc(&w,4);
  for (unsigned set=0;set<(kind==3 ? 2u : 1u);set++) {
   unsigned ch=set ? 1 : 5;
   w.pos=(hs+10*set)*8+4*ch;           /* two-bit widths, then zero allocations */
   for (unsigned i=0;i<ch;i++) put(&w,3,1);
   put(&w,32,0xffffffff);
  }
 }
 if (six) return w.over ? -1 : 0;
 w=(struct bw){e+header+bytes,40*8,0,0};
 put(&w,32,0x47004a03); put(&w,6,10); put(&w,1,1);
 put(&w,5,10); put(&w,2,0); put(&w,14,40-11-1); put(&w,11,0x627);
 xll_crc(&w,4);
 put(&w,7,20); put(&w,3,1); put(&w,5,6); put(&w,1,0);
 dts_extra(&w,2,1);
 return w.over ? -1 : 0;
}

/* The extension only. Count and write follow the same path. Each first segment takes two bytes (common
 * parameters, linear coding and two zero allocations), each second segment one (reuse). */
static int xll_extension(const struct ub_aud_desc *d, uint8_t *out, uint32_t *len) {
 const uint8_t *map = d->d + (DTS_HDR_BITS >> 3), *ex = map + XLL_MAP, *set[UB_AUD_XLL_SETS];
 uint32_t size[UB_AUD_XLL_SETS], at = (DTS_HDR_BITS >> 3) + XLL_MAP, hs, pos, sets, body, i, width, common, bytes, from;
 struct bw w;
 if (d->len < at) return -1;
 hs = be16(map); pos = be16(map+2); sets = map[4];
 if (hs<10 || hs>d->len-at || be16(map+7)+16>pos || pos+16>(hs-2)*8 || !sets || sets>UB_AUD_XLL_SETS ||
     !map[5] || map[5]>32 || (map[6]!=12 && map[6]!=13)) return -1;
 at += hs;
 body = 5u * sets + 2u;                                       /* NAVI, its CRC and both segments */
 for (i = 0; i < sets; i++) {
  uint32_t bits, ch;
  if (d->len - at < 3u) return -1;
  set[i] = d->d + at;
  bits = be16(set[i]); ch = set[i][2];
  at += 3u + ((bits + 7u) >> 3);
  if (at > d->len || !ch || ch > 16u || bits < 23u + ch || (set[i][3] >> 4) + 1u != ch) return -1;
  size[i] = ((10u + bits + 1u + 6u * ch + 7u) >> 3) + 2u;
  if (size[i] > 1024u) return -1;
  body += size[i];
 }
 if (at != d->len) return -1;
 /* The size field counts its own bytes. Pick the smallest width that fits after dword alignment. */
 for (width = 1;; width++) {
  common = ((74u + width + 7u) >> 3) + 2u;
  bytes = (common + body + 3u) & ~3u;
  if (bytes <= (1u << width)) break;
 }
 *len = hs + bytes;
 w = (struct bw){ out, *len << 3, 0, 0 };
 /* The three narrow size fields and header CRC are zero in the reference. */
 if (out) memcpy(out,ex,hs);
 w.pos=51; put(&w,16,*len-1);
 w.pos=be16(map+7); put(&w,16,bytes-1);
 w.pos=pos; put(&w,16,bytes-1);
 w.pos=(hs-2)*8;
 xll_crc(&w, 5);
 put(&w, 32, 0x41a29547u); put(&w, 4, 0); put(&w, 8, common - 1u);
 put(&w, 5, width - 1u); put(&w, width, bytes - 1u);
 put(&w, 4, sets - 1u); put(&w, 4, 1); put(&w, 4, map[6]-4); /* 2 x 256 or 512 */
 put(&w, 5, 7); put(&w, 3, 0); put(&w, 5, map[5] - 1u);     /* eight size bits, no band CRC or LSB split */
 xll_crc(&w, hs + 4u);
 for (i = 0; i < sets; i++) {
  uint32_t ch = set[i][2], start = w.pos >> 3, j;
  put(&w, 10, size[i] - 1u);
  put(&w, 4, ch - 1u);
  put(&w, ch, (1u << ch) - 1u);                             /* full channels exclude the core's filter tail */
  put_from(&w, set[i] + 3, 4u + ch, be16(set[i]) - 4u - ch);
  put(&w, 1, 0);                                              /* no decorrelation */
  for (j = 0; j < ch; j++) put(&w, 6, 0);                     /* adaptive and fixed orders all zero */
  xll_crc(&w, start);
 }
 from = w.pos >> 3;
 for (i = 0; i < 2u * sets; i++) put(&w, 8, i < sets ? 1u : 0u);
 xll_crc(&w, from);
 for (i = 0; i < sets; i++) put(&w, 16, 0x8000u);
 for (i = 0; i < sets; i++) put(&w, 8, 0x80u);
 return w.over || (((w.pos >> 3) - hs + 3u) & ~3u) != bytes ? -1 : 0;
}
static uint8_t thd_xor(const uint8_t *p, uint32_t n) {
 uint8_t x = 0;
 while (n--) x ^= *p++;
 return x;
}

/* A silent substream is one block. The restart defaults read 24 bits per sample, so every channel
 * needs explicit zero-width parameters. Later minor AUs inherit them. */
static uint32_t thd_sub(uint8_t *sd, const uint8_t *src, uint16_t ot, unsigned spa) {
 struct bw w = { sd, 320, 0, 0 };
 uint32_t i, n;
 if (src) {
  unsigned min=src[4]>>4, max=src[4]&15, channels=(src[5]>>4)+1;
  put_from(&w, src, 0, 16);
  put(&w, 16, ot);
  put_from(&w, src, 32, 58);
  put(&w, 9, 0);                                        /* no data check, zero lossless_check */
  put_from(&w, src, 99, 16u + 6u * channels);
  put(&w, 8, sd ? ub_aud_thd_crc(sd, w.pos) : 0);
  put(&w, 2, 1);                                        /* default presence flags, explicit blocksize */
  put(&w, 9, spa);
  put(&w, 3, 0);                                        /* no matrix, output shift or quant step */
  for (i = min; i <= max; i++) put(&w, 11, 0x400u);
 } else put(&w, 1, 0);
 put(&w, 1, 1);                                         /* last block */
 n = ((w.pos + 15u) >> 4) << 1;
 if (!sd) return n+2;
 sd[n] = thd_xor(sd, n) ^ 0xa9u;
 sd[n + 1u] = (uint8_t)(ub_aud_crc(sd, n - 1u, 0x63u, 8, 0x3cu) ^ sd[n - 1u]);
 return n + 2u;
}

static unsigned thd_major(const uint8_t *au,const struct ub_thd_frame *s,unsigned bed) {
 unsigned n=32+2*bed;
 for (unsigned i=0;i<bed;i++) n+=thd_sub(NULL,au+s->off[i],0,0);
 return n;
}
static void thd_write(const uint8_t *au,const struct ub_thd_frame *s,struct ub_thd_grid t,unsigned sub,uint8_t *out) {
 unsigned ms=s ? 28 : 0, n=0;
 uint8_t *h=out+4, *dir=h+ms, *body=dir+2*sub;
 memset(out,0,s ? thd_major(au,s,sub) : ub_thd_minor(sub));
 if (s) {
  memcpy(h,au+4,ms);
  if (s->sub==4 || (h[25]&1)) {
   h[16]=(h[16]&12)|(sub<<4);
   h[17]&=0x7f;
   h[25]&=0xfe;
   unsigned crc=ub_aud_crc(h,24,0x2d,16,0) ^ ((unsigned)h[24]<<8 | h[25]);
   h[26]=crc>>8; h[27]=crc;
  }
 }
 for (unsigned k=0;k<sub;k++) {
  n+=thd_sub(body+n,s ? au+s->off[k] : NULL,t.output,s && s->fs==4 ? 80 : 40);
  dir[2*k]=s ? 0x20 : 0x60;
  dir[2*k+1]=n>>1;
 }
 out[1]=(4+2*sub+ms+n)>>1;
 out[2]=t.input>>8; out[3]=(uint8_t)t.input;
 unsigned x=thd_xor(out,4)^thd_xor(dir,2*sub);
 out[0]=(uint8_t)((15^x^(x>>4))<<4);
}
static int thd_desc(const struct ub_aud_desc *d, struct ub_thd_frame *s) {
 return !d || d->gen!=UB_AUD_GEN_THD || d->coding!=0x83 || d->len>UB_AUD_DESC_MAX ||
        ub_thd_read(d->d,d->len,0,0,s) || !s->major || s->sub>3 || d->len!=thd_major(d->d,s,s->sub) ? -1 : 0;
}
int ub_thd_silence(const struct ub_aud_desc *ref, struct ub_thd_grid time, uint8_t *out, uint32_t len) {
 struct ub_thd_frame s;
 if (thd_desc(ref,&s)) return -1;
 if (len==ref->len) thd_write(ref->d,&s,time,s.sub,out);
 else if (len==ub_thd_minor(s.sub)) thd_write(NULL,NULL,time,s.sub,out);
 else return -1;
 return 0;
}

int ub_aud_silence_shape(const struct ub_aud_desc *ref, struct ub_aud_sil *s) {
 uint32_t len = 0, n = 0;
 struct ub_aud_struct key;
 /* the bound generator decides, never the coding alone */
 if (!ref || ref->len > UB_AUD_DESC_MAX) return -1;
 switch (ref->gen) {
 case UB_AUD_GEN_THD: {
  struct ub_thd_frame r;
  if (thd_desc(ref, &r)) return -1;
  s->len = ref->len;
  s->dur = 75;
  s->repeat = 0;
  s->span = UB_THD_SPAN * s->dur;
  return 0;
 }
 case UB_AUD_GEN_LPCM:
  if (ref->coding != UB_AUD_LPCM_CODING || ref->len != 4u || !(len = lpcm_len(ref->d))) return -1;
  s->dur = 450;                                                /* 5 ms at 90 kHz */
  break;
 case UB_AUD_GEN_AC3: case UB_AUD_GEN_EAC3:
  if (ref->coding != (ref->gen == UB_AUD_GEN_AC3 ? 0x81u : 0x84u) || dd_shape(ref, &len, &n)) return -1;
  s->dur = n * 480u;                                           /* 256 samples a block at 48 kHz */
  break;
 case UB_AUD_GEN_DTS:
  if (ref->len<UB_DTS_HEADER || !(len=ub_dts_key(ref->d,&key))) return -1;
  if (ref->coding==0x85) {
   if (key.u.dts[4]>1 || hra_silence(ref,NULL,&n)) return -1;
   len+=n;
  } else if (ref->coding!=0x82 || ref->len!=UB_DTS_HEADER) return -1;
  s->dur = UB_DTS_TICKS;                                      /* 32 samples a block at 48 kHz */
  break;
 case UB_AUD_GEN_XLL:
  if (ref->coding != 0x86u || ref->len < DTS_HDR_BITS >> 3 || !(len=ub_dts_key(ref->d,&key)) ||
      xll_extension(ref, 0, &n)) return -1;
  len += n;
  s->dur = 960;
  break;
 default: return -1;
 }
 s->len = len;
 s->repeat = 1;
 s->span = s->dur;                                             /* every AU carries the whole description */
 return 0;
}

int ub_aud_silence_au(const struct ub_aud_desc *ref, uint32_t i, uint8_t *out, uint32_t cap, uint32_t *len) {
 struct ub_aud_sil s;
 (void)i;
 if (ub_aud_silence_shape(ref, &s) || !s.repeat || s.len > cap) return -1;
 memset(out, 0, s.len);
 switch (ref->gen) {
 case UB_AUD_GEN_LPCM: break;                 /* digital silence under the reference's own header (the PES carries it) */
 case UB_AUD_GEN_AC3: case UB_AUD_GEN_EAC3:
  if (dd_au(ref, out)) return -1;
  break;
 case UB_AUD_GEN_DTS: case UB_AUD_GEN_XLL: {
  struct ub_aud_struct key;
  struct bw w;
  uint32_t ext;
  memcpy(out, ref->d, DTS_HDR_BITS >> 3);
  /* No timestamp or auxiliary data in the silent core. */
  clear_bits(out, 77, 2);                                      /* TIMEF, AUXF */
  unsigned core=ub_dts_key(ref->d,&key);
  if (ref->gen == UB_AUD_GEN_XLL && (xll_extension(ref, out + core, &ext) || ext != s.len - core)) return -1;
  w = (struct bw){ out, core << 3, DTS_HDR_BITS, 0 };
  unsigned parts=ref->gen==UB_AUD_GEN_XLL ? 2 : 1;
  dts_body(&w,&key,parts);
  if (key.u.dts[4]==2) {
   /* X96 revision 1. Five channels, bands 27..31 with zero
    * linear allocation and scale. The two DSYNCs match the core. */
   if (core<245+((w.pos+7)>>3)) return -1;
   w.pos=((core-242)&~3u)*8;
   put(&w,32,0x1d95f262); put(&w,12,core-(w.pos>>3)+3); put(&w,4,1);
   put(&w,1,0); put(&w,5,27);
   for (unsigned j=0;j<5;j++) put(&w,6,31);
   w.pos+=15;
   for (unsigned j=0;j<5;j++) put(&w,3,5);
   put(&w,15,0x7fff);
   w.pos+=5*12;
   for (unsigned i=0;i<parts;i++) { w.pos+=25*(1+3+6); put(&w,32u>>(parts-1),0xffffffff); }
  } else if (key.u.dts[4]) {
   if (core<204+((w.pos+7)>>3)) return -1;
   w.pos=((core-201)&~3u)*8;
   put(&w,32,0x5a5a5a5a); put(&w,10,core-(w.pos>>3)+3); put(&w,4,1); put(&w,3,0);
   dts_extra(&w,1,parts);
  }
  /* A 6.1 HRA core carries XCh above and XBR for both sets below. */
  if (ref->coding==0x85 && (hra_silence(ref,out+core,&ext) || ext!=s.len-core)) return -1;
  if (w.over) return -1;
  break;
 }
 default: return -1;
 }
 *len = s.len;
 return 0;
}

int ub_aud_silence_ref(uint8_t gen, const struct ub_aud_struct *s, const uint8_t *au, uint32_t len, struct ub_aud_desc *d) {
 if (!s || !d || (!au && gen!=UB_AUD_GEN_LPCM)) return -1;
 *d=(struct ub_aud_desc){.coding=s->coding,.gen=gen};
 struct ub_aud_struct key;
 if (gen==UB_AUD_GEN_THD) {
  struct ub_thd_frame frame;
  if (s->coding!=0x83 || ub_thd_read(au,len,0,0,&frame) || !frame.major || frame.sub!=s->u.thd[0] ||
      ((frame.fs==4) | frame.mono*2)!=s->u.thd[3]) return -1;
  unsigned bed=frame.sub==4 ? 3 : frame.sub;
  d->len=thd_major(au,&frame,bed);
  thd_write(au,&frame,frame.time,bed,d->d);
  return 0;
 }
 if (gen==UB_AUD_GEN_XLL) {
  struct ub_aud_xll h;
  if (ub_xg_read(au,len,&key,&h) || !ub_aud_key_same(s,&key)) return -1;
  return xll_ref(&h,au,d);
 }
 if (gen==UB_AUD_GEN_DTS) {
  if (ub_dts_check(au,len,&key) || !ub_aud_key_same(s,&key)) return -1;
  d->len=UB_DTS_HEADER;
  if (key.coding==0x85) {
   struct ub_aud_xll h;
   unsigned core=ub_dts_key(au,&key);
   return ub_exss(au,au+core,&h)==len ? xll_ref(&h,au,d) : -1;
  }
  core_ref(d->d,au);
  return 0;
 }
 if (gen==UB_AUD_GEN_AC3 || gen==UB_AUD_GEN_EAC3) {
  struct ub_dd dd;
  if (ub_dd_read(au,len,&key,&dd) || (gen==UB_AUD_GEN_AC3)!=(s->coding==0x81)) return -1;
  return dd_ref(&dd,au,len,d);
 }
 if (gen!=UB_AUD_GEN_LPCM || s->coding!=UB_AUD_LPCM_CODING) return -1;
 ub_aud_lpcm_desc(s->u.lpcm,d);
 return 0;
}
