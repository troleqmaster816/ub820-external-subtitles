/* The movie playlist: parse, eligibility, composition with the two reserves (mpls.h). */
#include "features/audio/clip/mpls.h"
#include "features/audio/clip/grammar.h"
#include <string.h>

#define STN_COUNTS 16u          /* STN length 2, reserved 2, seven counts, reserved 5 */
#define STN_AUDIO_COUNT 5u      /* offset of number_of_primary_audio_stream_entries */
#define RESERVE_STN 16u         /* stream_entry 1 + 9, stream_attributes 1 + 5 */
#define RESERVE_SP_HEAD 10u     /* length 4, reserved, type, flags 2, reserved, count */
#define RESERVE_SPI 30u         /* length 2 + 28 */

void ub_clip_gr_spi(struct ub_gr *g, struct ub_clip_spi *s) {
 struct ub_gr_len l;
 uint32_t w = (uint32_t)(s->cc & 0xfu) << 1 | (s->multi & 1u);
 ub_gr_open(g, 2, &l);
 ub_gr_raw(g, s->clip, 5);
 ub_gr_raw(g, s->codec, 4);
 ub_gr_u32(g, &w);                       /* reserved 27, SP_connection_condition 4, is_multi_Clip_entries 1 */
 s->cc = (uint8_t)(w >> 1 & 0xfu);
 s->multi = (uint8_t)(w & 1u);
 ub_gr_u8(g, &s->stc);
 ub_gr_u32(g, &s->in);
 ub_gr_u32(g, &s->out);
 ub_gr_u16(g, &s->sync_pi);
 ub_gr_u32(g, &s->sync_start);
 ub_gr_close(g, &l);                     /* reading: further clip entries are skipped (stock reads entry 0) */
}

void ub_clip_gr_sp_head(struct ub_gr *g, struct ub_clip_sp *s) {
 uint16_t w = s->repeat & 1u;
 ub_gr_zero(g, 1);
 ub_gr_u8(g, &s->type);
 ub_gr_u16(g, &w);                       /* reserved 15, is_repeat_SubPath 1 */
 s->repeat = (uint8_t)(w & 1u);
 ub_gr_zero(g, 1);
 ub_gr_u8(g, &s->n_spi);
}

void ub_clip_gr_stn_audio(struct ub_gr *g, struct ub_clip_stn_audio *a) {
 struct ub_gr_len l;
 uint8_t pf = (uint8_t)((a->presentation & 0xfu) << 4 | (a->fs & 0xfu));
 ub_gr_open(g, 1, &l);                   /* stream_entry */
 ub_gr_u8(g, &a->type);
 if (a->type == 1) ub_gr_u16(g, &a->pid);
 else if (a->type == 2) { ub_gr_u8(g, &a->sp); ub_gr_u8(g, &a->sub_clip); ub_gr_u16(g, &a->pid); }
 else if (a->type == 3 || a->type == 4) { ub_gr_u8(g, &a->sp); ub_gr_u16(g, &a->pid); }
 if (g->wr) ub_gr_zero(g, a->type == 2 ? 4u : 6u);
 ub_gr_close(g, &l);
 ub_gr_open(g, 1, &l);                   /* stream_attributes */
 ub_gr_u8(g, &a->coding);
 ub_gr_u8(g, &pf);
 a->presentation = pf >> 4;
 a->fs = pf & 0xfu;
 ub_gr_raw(g, a->lang, 3);
 ub_gr_close(g, &l);
}

/* any STN entry: stream_entry and stream_attributes, skipped by their lengths */
static uint8_t video_rate(struct ub_gr *g) {
 struct ub_gr_len l;
 ub_gr_open(g, 1, &l); ub_gr_close(g, &l);
 uint8_t coding=0,attr=0;
 ub_gr_open(g,1,&l);
 if (l.len>=2) { ub_gr_u8(g,&coding); ub_gr_u8(g,&attr); }
 ub_gr_close(g,&l);
 unsigned rate=attr&15;
 return (coding==1 || coding==2 || coding==0x1b || coding==0x24 || coding==0xea) && rate<=3 ? rate:0;
}

static void playitem(struct ub_gr *g, struct ub_clip_pi *p) {
 struct ub_gr_len l, t;
 uint16_t w = 0;
 uint8_t stc = 0, n_ang = 0, x = 0, counts[7], i;
 p->off = g->at;
 ub_gr_open(g, 2, &l);
 p->len = (uint16_t)l.len;
 ub_gr_zero(g, 9);                       /* Clip_Information_file_name, Clip_codec_identifier */
 ub_gr_u16(g, &w);                       /* reserved 11, is_multi_angle 1, connection_condition 4 */
 p->cc = (uint8_t)(w & 0xfu);
 ub_gr_u8(g, &stc);
 ub_gr_u32(g, &p->in);
 ub_gr_u32(g, &p->out);
 ub_gr_zero(g, 9);                       /* UO_mask_table, PlayItem_random_access_flag */
 ub_gr_u8(g, &p->still);
 ub_gr_zero(g, 2);                       /* still_time */
 if (w >> 4 & 1u) {
  ub_gr_u8(g, &n_ang);
  ub_gr_u8(g, &x);
  for (i = 1; i < n_ang; i++) ub_gr_zero(g, 10);
 }
 p->stn = g->at;
 ub_gr_open(g, 2, &t);
 p->stn_len = (uint16_t)t.len;
 ub_gr_zero(g, 2);
 for (i = 0; i < 7; i++) { counts[i] = 0; ub_gr_u8(g, &counts[i]); }
 ub_gr_zero(g, 5);
 p->n_audio = counts[1];
 for (i=0;i<counts[0];i++) {
  uint8_t rate=video_rate(g);
  if (!i) p->rate=rate;
  else if (rate!=p->rate) p->rate=0;
 }
 for (i = 0; i < counts[1]; i++) { struct ub_clip_stn_audio a; memset(&a, 0, sizeof a); ub_clip_gr_stn_audio(g, &a); }
 p->ins = g->at;
 ub_gr_close(g, &t);
 ub_gr_close(g, &l);
}

int ub_clip_mpls_parse(const uint8_t *b, uint32_t n, struct ub_clip_mpls *m) {
 struct ub_gr g;
 struct ub_gr_len l, s;
 uint8_t magic[4];
 uint16_t k, nm;
 memset(m, 0, sizeof *m);
 if (n > UB_CLIP_MPLS_MAX) return UB_CLIP_R_MALFORMED;
 m->size = n;
 ub_gr_read(&g, b, n);
 ub_gr_raw(&g, magic, 4);
 ub_gr_raw(&g, m->version, 4);
 ub_gr_u32(&g, &m->pl);
 ub_gr_u32(&g, &m->mark);
 ub_gr_u32(&g, &m->ext);
 ub_gr_zero(&g, 20);
 /* versions 0100, 0200, 0300 (stock's validator 0xdac44 refuses others) */
 if (g.bad || magic[0] != 'M' || magic[1] != 'P' || magic[2] != 'L' || magic[3] != 'S' || m->version[0] != '0' ||
     m->version[1] < '1' || m->version[1] > '3' || m->version[2] != '0' || m->version[3] != '0' || m->pl < g.at)
  return UB_CLIP_R_MALFORMED;
 ub_gr_seek(&g, m->pl);
 ub_gr_open(&g, 4, &l);
 ub_gr_zero(&g, 2);
 ub_gr_u16(&g, &m->n_pi);
 ub_gr_u16(&g, &m->n_sp);
 m->counts_known = !g.bad;
 if (g.bad || !m->n_pi) return UB_CLIP_R_MALFORMED;
 if (m->n_pi > UB_CLIP_PI_MAX) { m->too_many_pi = 1; return UB_CLIP_OK; }
 for (k=0;k<m->n_pi;k++) {
  playitem(&g,&m->pi[k]);
  if (g.bad) return UB_CLIP_R_MALFORMED;
  m->parsed++;
  if (m->pi[k].n_audio > m->n_max) m->n_max = m->pi[k].n_audio;
  if (!k) m->rate=m->pi[k].rate;
  else if (m->rate!=m->pi[k].rate) m->rate=0;
 }
 for (k = 0; k < m->n_pi; k++) m->n_fill += m->n_max - m->pi[k].n_audio;
 for (k = 0; k < m->n_sp && !g.bad; k++) {
  struct ub_clip_sp h;
  uint8_t j;
  memset(&h, 0, sizeof h);
  ub_gr_open(&g, 4, &s);
  ub_clip_gr_sp_head(&g, &h);
  if (h.type < 16) m->sp_types |= (uint16_t)(1u << h.type); else m->sp_types |= 1u;   /* bit 0: unknown */
  m->n_spi += h.n_spi;
  for (j = 0; j < h.n_spi; j++) { struct ub_clip_spi x; memset(&x, 0, sizeof x); ub_clip_gr_spi(&g, &x); }
  ub_gr_close(&g, &s);
 }
 m->sp_end = g.at;
 ub_gr_close(&g, &l);
 m->pl_end = g.at;
 if (g.bad || m->sp_end != m->pl_end || m->mark < m->pl_end) return UB_CLIP_R_MALFORMED;
 ub_gr_seek(&g, m->mark);
 ub_gr_open(&g, 4, &l);
 nm = 0;
 ub_gr_u16(&g, &nm);
 for (k = 0; k < nm; k++) ub_gr_zero(&g, 14);
 ub_gr_close(&g, &l);
 if (g.bad) return UB_CLIP_R_MALFORMED;
 if (m->ext) {
  uint32_t dbs = 0, len;
  uint8_t ne = 0, i;
  if (m->ext < g.at) return UB_CLIP_R_MALFORMED;
  ub_gr_seek(&g, m->ext);
  ub_gr_open(&g, 4, &l);
  len = l.len;
  if (len) {
   ub_gr_u32(&g, &dbs);
   ub_gr_zero(&g, 3);
   ub_gr_u8(&g, &ne);
   for (i = 0; i < ne && !g.bad; i++) {
    uint16_t id1 = 0, id2 = 0;
    uint32_t at = 0, n2 = 0;
    ub_gr_u16(&g, &id1); ub_gr_u16(&g, &id2); ub_gr_u32(&g, &at); ub_gr_u32(&g, &n2);
    /* relative to ExtensionData's first byte, inside it */
    if (at < 4 || at > len + 4u || n2 > len + 4u - at) g.bad = 1;
    if (id1 == 2 && (id2 == 1 || id2 == 2)) m->ext_refused = 1;
   }
   /* the data blocks start after the entry directory and inside ExtensionData */
   if (ne && (dbs < 12u + 12u * ne || dbs > len + 4u)) g.bad = 1;
  }
  ub_gr_close(&g, &l);
  if (g.bad) return UB_CLIP_R_MALFORMED;
 }
 return UB_CLIP_OK;
}

int ub_clip_mpls_eligible(const struct ub_clip_mpls *m) {
 /* out-of-mux SubPaths that would share Loader 1 or that Helper does not examine (TextST 4, audio 2/5,
  * async PiP 6) and the stereoscopic ones (8, 9); bit 0 marks a type beyond 15 */
 const uint16_t refused = 1u << 0 | 1u << 2 | 1u << 4 | 1u << 5 | 1u << 6 | 1u << 8 | 1u << 9;
 uint32_t k;
 if (m->too_many_pi) return UB_CLIP_R_PI_COUNT;
 /* Reject playlists without disc audio before adding reserves that could become the only streams. */
 if (!m->n_max) return UB_CLIP_R_NO_AUDIO;
 if (m->sp_types & refused) return UB_CLIP_R_SUBPATH;
 if (m->ext_refused) return UB_CLIP_R_EXT;
 /* Stock 1.82/1.85 0xb9234 can register the last part's table for a whole seamless range. */
 for (k = 1; k < m->n_pi; k++)
  if (m->pi[k].cc != 1 && m->pi[k].n_audio != m->pi[k-1].n_audio) return UB_CLIP_R_PI_AUDIO;
 if (m->n_max + UB_CLIP_RESERVES > UB_CLIP_AUDIO_MAX) return UB_CLIP_R_AUDIO_FULL;
 /* stock's SubPlayItem pool; SubPath ids stay below 0xff */
 if (m->n_spi + UB_CLIP_RESERVES * m->n_pi > UB_CLIP_SPI_POOL || m->n_sp + UB_CLIP_RESERVES > 0xffu)
  return UB_CLIP_R_PI_COUNT;
 for (k = 0; k < m->n_pi; k++) {
  const struct ub_clip_pi *p = &m->pi[k];
  if (p->still) return UB_CLIP_R_PI_STILL;
  if (p->in >= p->out) return UB_CLIP_R_PI_GEOM;
  /* the SubPlayItem takes the PlayItem's connection; stock accepts 1, 5 and 6 there (0x0e3d48) */
  if (k && p->cc != 1 && p->cc != 5 && p->cc != 6) return UB_CLIP_R_MALFORMED;
  uint32_t extra = (m->n_max + UB_CLIP_RESERVES - p->n_audio) * RESERVE_STN;
  if (p->len + extra > 0xffffu || p->stn_len + extra > 0xffffu)
   return UB_CLIP_R_SIZE;
 }
 if (ub_clip_mpls_composed_size(m) > UB_CLIP_MPLS_MAX) return UB_CLIP_R_SIZE;
 return UB_CLIP_OK;
}

uint32_t ub_clip_mpls_composed_size(const struct ub_clip_mpls *m) {
 return m->size + RESERVE_STN * m->n_fill + UB_CLIP_RESERVES * (RESERVE_STN * m->n_pi + RESERVE_SP_HEAD + RESERVE_SPI * m->n_pi);
}

uint32_t ub_clip_name(uint32_t first, uint32_t n_pi, uint32_t r, uint32_t k) { return first + r * n_pi + k; }

static void copy(struct ub_gr *w, const uint8_t *src, uint32_t from, uint32_t to) {
 if (to < from) { w->bad = 1; return; }
 ub_gr_raw(w, (uint8_t *)(uintptr_t)(src + from), to - from);   /* writing: read only */
}

static void name5(uint8_t out[5], uint32_t v) {
 int i;
 for (i = 4; i >= 0; i--) { uint32_t r; v = (uint32_t)ub_clip_div(v, 10, &r); out[i] = (uint8_t)('0' + r); }
}

int ub_clip_mpls_compose(const uint8_t *src, const struct ub_clip_mpls *m, uint32_t first, uint8_t *dst,
                         uint32_t cap, uint32_t *out_n) {
 struct ub_gr w;
 struct ub_gr_len l;
 uint32_t k, r, at, delta;
 uint16_t n_sp = (uint16_t)(m->n_sp + UB_CLIP_RESERVES);
 if (ub_clip_mpls_eligible(m) != UB_CLIP_OK || first < UB_CLIP_NAME_FIRST || first > UB_CLIP_NAME_LAST ||
     UB_CLIP_NAME_LAST - first < UB_CLIP_RESERVES * m->n_pi - 1u)
  return UB_CLIP_R_MALFORMED;
 if (cap < ub_clip_mpls_composed_size(m)) return UB_CLIP_R_SIZE;
 ub_gr_write(&w, dst, cap);
 copy(&w, src, 0, m->pl);
 ub_gr_open(&w, 4, &l);
 copy(&w, src, m->pl + 4u, m->pl + 8u);              /* reserved, number_of_PlayItems */
 ub_gr_u16(&w, &n_sp);
 at = m->pl + 10u;
 for (k = 0; k < m->n_pi; k++) {
  const struct ub_clip_pi *p = &m->pi[k];
  struct ub_gr_len pl, stn;
  uint8_t n_a = (uint8_t)(m->n_max + UB_CLIP_RESERVES);
  if (p->off != at) { w.bad = 1; break; }
  ub_gr_open(&w, 2, &pl);
  copy(&w, src, p->off + 2u, p->stn);
  ub_gr_open(&w, 2, &stn);
  copy(&w, src, p->stn + 2u, p->stn + STN_AUDIO_COUNT);
  ub_gr_u8(&w, &n_a);
  copy(&w, src, p->stn + STN_AUDIO_COUNT + 1u, p->ins);
  /* Unselectable padding shares the first path. Only the last row names the second. */
  for (r = p->n_audio; r < n_a; r++) {
   struct ub_clip_stn_audio a;
   memset(&a, 0, sizeof a);
   a.type = 2;
   a.sp = (uint8_t)(m->n_sp + (r == n_a - 1u));
   a.pid = UB_CLIP_PID;
   a.coding = UB_CLIP_DECL_CODING;
   a.presentation = UB_CLIP_DECL_PRESENTATION;
   a.fs = UB_CLIP_DECL_FS;
   memcpy(a.lang, UB_CLIP_DECL_LANG, 3);
   ub_clip_gr_stn_audio(&w, &a);
  }
  copy(&w, src, p->ins, p->stn + 2u + p->stn_len);
  ub_gr_close(&w, &stn);
  copy(&w, src, p->stn + 2u + p->stn_len, p->off + 2u + p->len);
  ub_gr_close(&w, &pl);
  at = p->off + 2u + p->len;
 }
 copy(&w, src, at, m->sp_end);                       /* the disc's SubPaths */
 for (r = 0; r < UB_CLIP_RESERVES; r++) {
  struct ub_gr_len sp;
  struct ub_clip_sp h;
  h.type = 5; h.repeat = 0; h.n_spi = (uint8_t)m->n_pi;
  ub_gr_open(&w, 4, &sp);
  ub_clip_gr_sp_head(&w, &h);
  for (k = 0; k < m->n_pi; k++) {
   struct ub_clip_spi s;
   memset(&s, 0, sizeof s);
   name5(s.clip, ub_clip_name(first, m->n_pi, r, k));
   memcpy(s.codec, "M2TS", 4);
   s.cc = k ? m->pi[k].cc : 1u;                      /* as the disc connects its PlayItems */
   s.in = m->pi[k].in;                               /* PlayItem k's own time axis (stock 0x12ff98) */
   s.out = m->pi[k].out;
   s.sync_pi = (uint16_t)k;
   s.sync_start = m->pi[k].in;
   ub_clip_gr_spi(&w, &s);
  }
  ub_gr_close(&w, &sp);
 }
 ub_gr_close(&w, &l);
 delta = w.at - m->pl_end;
 copy(&w, src, m->pl_end, m->size);                  /* marks, extension data: unchanged bytes */
 if (w.bad || w.at != ub_clip_mpls_composed_size(m)) return UB_CLIP_R_MALFORMED;
 at = w.at;
 {
  uint32_t mark = m->mark + delta, ext = m->ext ? m->ext + delta : 0;
  ub_gr_seek(&w, 12);
  ub_gr_u32(&w, &mark);
  ub_gr_u32(&w, &ext);
 }
 if (w.bad) return UB_CLIP_R_MALFORMED;
 *out_n = at;
 return UB_CLIP_OK;
}

int ub_clip_mpls_geoms(const struct ub_clip_mpls *m, struct ub_clip_geom *g) {
 uint64_t f = 0, base = 0;
 uint32_t k;
 for (k = 0; k < m->n_pi; k++) {
  if (ub_clip_geom_make(m->pi[k].in, m->pi[k].out, f, base, &g[k])) return -1;
  f += m->pi[k].out - m->pi[k].in;
  base += g[k].units;
 }
 return 0;
}
