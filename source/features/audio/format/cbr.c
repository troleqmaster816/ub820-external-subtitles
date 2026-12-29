/* Constant-rate audio files (cbr.h). Payload code: no '/' or '%'. */
#include "features/audio/format/cbr.h"
#include "features/audio/clip/geometry.h"
#include "features/audio/format/wav.h"
#include <string.h>

static uint64_t ceil_div(uint64_t n, uint32_t d) {
 uint32_t r;
 uint64_t q = ub_clip_div(n, d, &r);
 return q + (r != 0);
}

static int probe_lpcm(const uint8_t *h, uint32_t n, uint64_t size, struct ub_aud_cbr *c) {
 struct ub_wav_walk w = {.size=size};
 enum ub_wav_result status = ub_wav_step(&w,h,n);
 if (status == UB_WAV_UNKNOWN) return UB_AUD_CBR_UNKNOWN;
 if (status == UB_WAV_UNSUPPORTED) return UB_AUD_CBR_UNSUPPORTED;
 if (status != UB_WAV_OK) return UB_AUD_CBR_SHORT;
 int why = ub_aud_lpcm_fmt(&w.pcm,c);
 if (why) return why;
 c->data_off = w.pcm.data_off;
 c->count = ub_clip_div(w.pcm.data_bytes, c->au_bytes, 0);
 return UB_AUD_CBR_OK;
}

static unsigned presentation(const struct ub_aud_struct *key) {
 const uint8_t *k=key->u.dts;
 if (key->coding==0x86) return ub_dts_presentation(k[0],k[1]);
 if (key->coding==0x82 || key->coding==0x85) return ub_dts_presentation(k[1],k[3]);
 return k[3] || k[2]>2 ? 6 : k[2]==1 ? 1 : 3;
}
/* Stock 1.82 and 1.85 correct the presentation from the decoded frame (apl_bdv 0x126388).
 * Keep the packet split and clock of the plan. A new layout must qualify just as at entry. */
int ub_aud_goes_on(const struct ub_aud_cbr *c,const struct ub_aud_struct *key) {
 if (ub_aud_key_same(key,&c->structure)) return 1;
 if (key->coding!=c->coding) return 0;
 if (key->coding==0x84) {
  const uint8_t *a=c->structure.u.eac3,*b=key->u.eac3;
  if (a[0]!=b[0] || (a[4]>=UB_DD_DEPENDENT)!=(b[4]>=UB_DD_DEPENDENT)) return 0;
 }
 struct ub_aud_tuple t;
 ub_aud_tuple_make(&t,c->coding,&c->st,c->fs,presentation(key),0,key);
 return ub_aud_qual_find(&t,NULL)!=NULL;
}
int ub_aud_coded(const struct ub_aud_cbr *c,const uint8_t *au,unsigned len) {
 struct ub_aud_struct key;
 struct ub_dd dd;
 int dts=c->kind==UB_AUD_F_DTS;
 struct ub_aud_struct core;
 int rc=dts ? ub_dts_check(au,len,&key) : ub_dd_read(au,len,&key,&dd);
 if (rc) return rc;
 if (c->st.split && c->st.split!=(dts ? (unsigned)ub_dts_key(au,&core) : dd.f[0].bytes)) return -1;
 return ub_aud_goes_on(c,&key) ? 0 : -1;
}

/* Probe AU zero only. The worker walks every subsequent declared size. */
int ub_aud_cbr_probe(const uint8_t *head, uint32_t n, uint64_t size, struct ub_aud_cbr *c) {
 int why;
 memset(c,0,sizeof *c);
 if (n<2 || n>size || size>INT64_MAX/UB_AC3_TICKS) return UB_AUD_CBR_SHORT;
 if (n>=2 && ((head[0]==0x0b && head[1]==0x77) || (head[0]==0x7f && head[1]==0xfe))) {
  int dts=head[0]==0x7f;
  if (n<(dts ? UB_DTS_HEADER : 6u)) return UB_AUD_CBR_SHORT;
  unsigned first=dts ? (unsigned)ub_dts_key(head,&c->structure) : ub_dd_bytes(head,n), bytes=first;
  if (!first) return UB_AUD_CBR_UNSUPPORTED;
  if (n<first || (n<size && n-first<(dts ? 9u : 6u))) return UB_AUD_CBR_SHORT;
  const uint8_t *q=head+first;
  if (dts && (first&3) && n-first>=4+(-first&3) && ub_dts_hd(q+(-first&3)))
   return UB_AUD_CBR_UNSUPPORTED;
  if (dts && n-first>=9 && ub_dts_hd(q))
   bytes+=1+((q[6]&31u)<<11)+(q[7]<<3)+(q[8]>>5);
  if (!dts && n-first>=6 && (q[5]>>3)>8 && q[2]>>6==1) bytes+=ub_dd_bytes(q,n-first);
  if (n<bytes || (size>bytes && size-bytes<(dts ? 96u : 8u))) return UB_AUD_CBR_SHORT;
  struct ub_dd dd;
  if (dts ? ub_dts_check(head,bytes,&c->structure) : ub_dd_read(head,bytes,&c->structure,&dd))
   return UB_AUD_CBR_UNSUPPORTED;
  c->coding=c->structure.coding;
  int ec3=c->coding==0x84;
  c->kind=dts ? UB_AUD_F_DTS : ec3 ? UB_AUD_F_EAC3 : UB_AUD_F_AC3;
  c->fs=dts && c->structure.u.dts[4]==2 ? 4 : 1;
  c->presentation=presentation(&c->structure);
  c->au_bytes=bytes;
  c->au_ticks=dts ? UB_DTS_TICKS : UB_AC3_TICKS;
  if (ec3 && c->structure.u.eac3[0]!=3) c->au_ticks=480u*(1u+c->structure.u.eac3[0]);
  c->st=(struct ub_clip_stream){.stream_type=c->coding,.sid=0xfd,.ext=ec3 ? 0x72 : 0x71};
  if (c->coding==0x85 || (ec3 && dd.f[0].bsid<=8)) {
   c->st.ext=0x71; c->st.ext2=0x72; c->st.split=first;
  }
  struct ub_aud_tuple t;
  ub_aud_cbr_tuple(c,&t);
  return ub_aud_qual_find(&t,NULL) ? 0 : UB_AUD_CBR_UNSUPPORTED;
 }
 why = probe_lpcm(head, n, size, c);
 if (why) return why;
 if (!c->count) return UB_AUD_CBR_SHORT;
 c->structure.coding = UB_AUD_LPCM_CODING;
 memcpy(c->structure.u.lpcm,c->st.priv,4);
 return UB_AUD_CBR_OK;
}

uint64_t ub_aud_cbr_off(const struct ub_aud_cbr *c, uint64_t i) { return c->data_off + i * c->au_bytes; }

int ub_aud_cbr_aus(const struct ub_aud_cbr *c, int64_t lo, int64_t hi, struct ub_clip_au *au, uint64_t *off, uint32_t cap) {
 uint64_t i, end;
 uint32_t n = 0;
 if (hi <= 0 || hi <= lo) return 0;
 i = lo <= 0 ? 0 : ceil_div((uint64_t)lo, c->au_ticks);
 end = ceil_div((uint64_t)hi, c->au_ticks);
 if (end > c->count) end = c->count;
 for (; i < end; i++) {
  if (n == cap) return -1;
  au[n] = (struct ub_clip_au){ .t = (int64_t)(i * c->au_ticks), .dur = c->au_ticks, .len = c->au_bytes, .independent = 1 };
  off[n++] = ub_aud_cbr_off(c, i);
 }
 return (int)n;
}

void ub_aud_cbr_tuple(const struct ub_aud_cbr *c, struct ub_aud_tuple *t) {
 ub_aud_tuple_make(t, c->coding, &c->st, c->fs, c->presentation, (uint8_t)(c->sample_bytes << 3), &c->structure);
}

int ub_aud_cbr_prepare(const struct ub_aud_cbr *c, uint8_t *au) {
 if (c->kind!=UB_AUD_F_LPCM) return ub_aud_coded(c,au,c->au_bytes);
 uint32_t at, p, sb = c->sample_bytes, fb = (uint32_t)c->channels * sb;
 uint8_t t[24];
 if (c->kind != UB_AUD_F_LPCM || !fb || fb > sizeof t) return -1;
 for (at = 0; at + fb <= c->au_bytes; at += fb) {
  for (p = 0; p < c->channels; p++) {
   const uint8_t *s = au + at + (uint32_t)c->order[p] * sb;
   if (sb == 2u) { t[2u * p] = s[1]; t[2u * p + 1u] = s[0]; }
   else { t[3u * p] = s[2]; t[3u * p + 1u] = s[1]; t[3u * p + 2u] = s[0]; }
  }
  memcpy(au + at, t, fb);
 }
 return 0;
}

unsigned ub_aud_channels(const struct ub_aud_cbr *c) {
 static const uint8_t dolby[8] = { 2, 1, 2, 3, 3, 4, 4, 5 };          /* acmod */
 const uint8_t *u = c->structure.u.eac3;                             /* AC-3 has acmod and lfeon at the same places */
 const uint8_t *t = c->structure.u.thd, *d = c->structure.u.dts;
 switch (c->kind) {
 case UB_AUD_F_AC3: return dolby[u[2] & 7] + u[3];
 case UB_AUD_F_EAC3: return u[4] >= UB_DD_DEPENDENT ? 8 : dolby[u[2] & 7] + u[3];
 case UB_AUD_F_THD: return t[3] & 2 ? 1 : t[0] == 1 ? 2 : t[0] == 2 ? 6 : 8;
 case UB_AUD_F_DTS: return c->coding == 0x85 ? d[4] : ub_dts_speakers(ub_dts_bed(d[1])) + !!d[3] + (d[4] == 1);   /* 1: a back centre (XCh) */
 default: return c->channels;
 }
}
