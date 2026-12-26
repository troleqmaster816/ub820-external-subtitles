/* Clip information of a virtual clip: one grammar for compose and parse (clpi.h). */
#include "features/audio/clip/clpi.h"
#include "features/audio/clip/grammar.h"
#include "features/audio/clip/mpls.h"
#include <string.h>

#define PTS33 0x1ffffffffull

struct ub_clip_ep ub_clip_ep_entry(const struct ub_clip_geom *g, uint32_t s) {
 struct ub_clip_ep e;
 e.pts = 2u * ((uint64_t)g->in + (uint64_t)UB_CLIP_EP_STEP * s) & PTS33;
 e.spn = UB_CLIP_UNIT_PACKETS * ub_clip_ep_unit(g, s);
 return e;
}

void ub_clip_clpi_of(const struct ub_clip_geom *g, const uint8_t version[4], struct ub_clip_clpi *c) {
 memset(c, 0, sizeof *c);
 memcpy(c->version, version, 4);
 c->app_type = UB_CLIP_APP_TYPE;
 c->ep_type = UB_CLIP_EP_TYPE;
 c->rate = UB_CLIP_TS_RATE_BYTES;
 c->n_packets = UB_CLIP_UNIT_PACKETS * g->units;
 c->pres_start = g->in;
 c->pres_end = g->out;
 c->pcr_pid = UB_CLIP_PCR_PID;
 c->pmt_pid = UB_CLIP_PMT_PID;
 c->pid = UB_CLIP_PID;
 c->coding = UB_CLIP_DECL_CODING;
 c->presentation = UB_CLIP_DECL_PRESENTATION;
 c->fs = UB_CLIP_DECL_FS;
 memcpy(c->lang, "und", 3);
 c->n_ep = g->segs;
 c->g = g;
}

/* a field whose value this shape fixes: written, or read and required */
static void fixed(struct ub_gr *g, uint32_t v, uint8_t width) {
 uint32_t x = v;
 uint8_t b8 = (uint8_t)v;
 uint16_t b16 = (uint16_t)v;
 if (width == 1) { ub_gr_u8(g, &b8); x = b8; }
 else if (width == 2) { ub_gr_u16(g, &b16); x = b16; }
 else ub_gr_u32(g, &x);
 if (!g->wr && x != v) g->bad = 1;
}

/* a start address in the header (at field): writing patches it with here, reading moves there */
static void section(struct ub_gr *g, uint32_t *addr, uint32_t field) {
 if (g->wr) {
  uint32_t here = g->at;
  *addr = here;
  ub_gr_seek(g, field);
  ub_gr_u32(g, addr);
  ub_gr_seek(g, here);
 } else ub_gr_seek(g, *addr);
}

/* a coarse and a fine EP entry, field by field */
static void coarse(struct ub_gr *g, uint32_t *ref, uint32_t *ptsc, uint32_t *spn) {
 uint32_t w = *ref << 14 | (*ptsc & 0x3fffu);
 ub_gr_u32(g, &w);
 *ref = w >> 14;
 *ptsc = w & 0x3fffu;
 ub_gr_u32(g, spn);
}
static void fine(struct ub_gr *g, uint32_t *ptsf, uint32_t *spnf) {
 /* is_angle_change_point 0, I_end_position_offset 1, PTS_EP_fine 11 bits, SPN_EP_fine 17 bits */
 uint32_t w = 1u << 28 | (*ptsf & 0x7ffu) << 17 | (*spnf & 0x1ffffu);
 ub_gr_u32(g, &w);
 *ptsf = w >> 17 & 0x7ffu;
 *spnf = w & 0x1ffffu;
}

static uint32_t count_coarse(const struct ub_clip_geom *g) {
 uint32_t s, n = 0, ptsc = 0, spnh = 0;
 for (s = 0; s < g->segs; s++) {
  struct ub_clip_ep e = ub_clip_ep_entry(g, s);
  uint32_t pc = (uint32_t)(e.pts >> 19) & 0x3fffu, sh = e.spn >> 17;
  if (!s || pc != ptsc || sh != spnh) { n++; ptsc = pc; spnh = sh; }
 }
 return n;
}

static void ep_tables(struct ub_gr *g, struct ub_clip_clpi *c) {
 uint32_t start = g->at, fine_at = 4u + 8u * c->n_coarse, s;
 ub_gr_u32(g, &fine_at);                 /* EP_fine_table_start_address, relative to start */
 if (g->wr) {
  uint32_t ptsc = 0, spnh = 0;
  for (s = 0; s < c->n_ep; s++) {
   struct ub_clip_ep e = ub_clip_ep_entry(c->g, s);
   uint32_t pc = (uint32_t)(e.pts >> 19) & 0x3fffu, sh = e.spn >> 17, ref = s, spn = e.spn;
   if (!s || pc != ptsc || sh != spnh) { coarse(g, &ref, &pc, &spn); ptsc = pc; spnh = sh; }
  }
  for (s = 0; s < c->n_ep; s++) {
   struct ub_clip_ep e = ub_clip_ep_entry(c->g, s);
   uint32_t pf = (uint32_t)(e.pts >> 9) & 0x7ffu, sf = e.spn & 0x1ffffu;
   fine(g, &pf, &sf);
  }
  return;
 }
 /* reading: fine entry i belongs to the last coarse entry whose ref is <= i */
 {
  uint32_t ci = 0, ref = 0, ptsc = 0, spn = 0, nref = 0, nptsc = 0, nspn = 0;
  if (fine_at != 4u + 8u * c->n_coarse || !c->n_coarse) { g->bad = 1; return; }
  coarse(g, &ref, &ptsc, &spn);
  if (ref) { g->bad = 1; return; }
  for (s = 0; s < c->n_ep && !g->bad; s++) {
   uint32_t pf = 0, sf = 0;
   while (ci + 1u < c->n_coarse) {
    ub_gr_seek(g, start + 4u + 8u * (ci + 1u));
    coarse(g, &nref, &nptsc, &nspn);
    if (nref > s) break;
    if (nref <= ref) { g->bad = 1; break; }   /* coarse entries name strictly later fine entries */
    ci++; ref = nref; ptsc = nptsc; spn = nspn;
   }
   ub_gr_seek(g, start + fine_at + 4u * s);
   fine(g, &pf, &sf);
   if (s < c->ep_cap) {
    c->ep[s].pts = (uint64_t)ptsc << 19 | (uint64_t)pf << 9;
    c->ep[s].spn = (spn & ~0x1ffffu) | sf;
   }
  }
  ub_gr_seek(g, start + fine_at + 4u * c->n_ep);
 }
}

static void clpi(struct ub_gr *g, struct ub_clip_clpi *c) {
 struct ub_gr_len l, t;
 uint8_t magic[4] = { 'H', 'D', 'M', 'V' }, hdmv[4] = { 'H', 'D', 'M', 'V' };
 uint32_t seq = 0, prog = 0, cpi = 0, mark = 0, ep_map, w32;
 uint16_t w16;
 uint8_t pf = (uint8_t)((c->presentation & 0xfu) << 4 | (c->fs & 0xfu));
 ub_gr_raw(g, magic, 4);
 ub_gr_raw(g, c->version, 4);
 ub_gr_u32(g, &seq);
 ub_gr_u32(g, &prog);
 ub_gr_u32(g, &cpi);
 ub_gr_u32(g, &mark);
 fixed(g, 0, 4);                          /* ExtensionData_start_address: none */
 ub_gr_zero(g, 12);
 if (!g->wr && (magic[0] != 'H' || magic[1] != 'D' || magic[2] != 'M' || magic[3] != 'V')) g->bad = 1;
 /* ClipInfo */
 ub_gr_open(g, 4, &l);
 ub_gr_zero(g, 2);
 fixed(g, 1, 1);                          /* Clip_stream_type */
 ub_gr_u8(g, &c->app_type);
 fixed(g, 0, 4);                          /* reserved 31, is_ATC_delta 0 */
 ub_gr_u32(g, &c->rate);
 ub_gr_u32(g, &c->n_packets);
 ub_gr_zero(g, 128);
 ub_gr_open(g, 2, &t);                    /* TS_type_info_block */
 fixed(g, 0x80, 1);
 ub_gr_raw(g, hdmv, 4);
 ub_gr_zero(g, 25);
 ub_gr_close(g, &t);
 ub_gr_close(g, &l);
 /* SequenceInfo: one ATC sequence and one STC sequence, both from SPN 0 */
 section(g, &seq, 8);
 ub_gr_open(g, 4, &l);
 ub_gr_zero(g, 1);
 fixed(g, 1, 1);
 fixed(g, 0, 4);
 fixed(g, 1, 1);
 fixed(g, 0, 1);
 ub_gr_u16(g, &c->pcr_pid);
 fixed(g, 0, 4);
 ub_gr_u32(g, &c->pres_start);
 ub_gr_u32(g, &c->pres_end);
 ub_gr_close(g, &l);
 /* ProgramInfo: one program sequence, one stream */
 section(g, &prog, 12);
 ub_gr_open(g, 4, &l);
 ub_gr_zero(g, 1);
 fixed(g, 1, 1);
 fixed(g, 0, 4);
 ub_gr_u16(g, &c->pmt_pid);
 fixed(g, 1, 1);
 ub_gr_zero(g, 1);
 ub_gr_u16(g, &c->pid);
 ub_gr_open(g, 1, &t);                    /* StreamCodingInfo of an audio stream */
 ub_gr_u8(g, &c->coding);
 ub_gr_u8(g, &pf);
 c->presentation = pf >> 4;
 c->fs = pf & 0xfu;
 ub_gr_raw(g, c->lang, 3);
 ub_gr_zero(g, 16);
 ub_gr_close(g, &t);
 ub_gr_close(g, &l);
 /* CPI: an EP map of one stream PID */
 section(g, &cpi, 16);
 ub_gr_open(g, 4, &l);
 fixed(g, 1, 2);                          /* reserved 12, CPI_type 1 (EP map) */
 ep_map = g->at;
 ub_gr_zero(g, 1);
 fixed(g, 1, 1);                          /* number_of_stream_PID_entries */
 ub_gr_u16(g, &c->pid);
 /* reserved 10, EP_stream_type 4, number_of_EP_coarse_entries 16, number_of_EP_fine_entries 18 */
 w16 = (uint16_t)((c->ep_type & 0xfu) << 2 | (c->n_coarse >> 14 & 3u));
 w32 = (c->n_coarse & 0x3fffu) << 18 | (c->n_ep & 0x3ffffu);
 ub_gr_u16(g, &w16);
 ub_gr_u32(g, &w32);
 c->ep_type = (uint8_t)(w16 >> 2 & 0xfu);
 c->n_coarse = (uint32_t)(w16 & 3u) << 14 | w32 >> 18;
 c->n_ep = w32 & 0x3ffffu;
 fixed(g, 14, 4);                         /* EP_map_for_one_stream_PID_start_address: right after */
 if (g->at != ep_map + 14u) g->bad = 1;
 ep_tables(g, c);
 ub_gr_close(g, &l);
 /* ClipMark: empty */
 section(g, &mark, 20);
 fixed(g, 0, 4);
}

uint32_t ub_clip_clpi_size(const struct ub_clip_geom *g) {
 /* header 40, ClipInfo 4 + 176, SequenceInfo 4 + 22, ProgramInfo 4 + 34, CPI 4 + 2 + 14 + 4 + tables, ClipMark 4 */
 return 40u + 180u + 26u + 38u + 24u + 8u * count_coarse(g) + 4u * g->segs + 4u;
}

int ub_clip_clpi_compose(const struct ub_clip_geom *g, const uint8_t version[4], uint8_t *dst, uint32_t cap, uint32_t *out_n) {
 struct ub_gr w;
 struct ub_clip_clpi c;
 uint32_t n = ub_clip_clpi_size(g);
 if (n > cap || n > UB_CLIP_CLPI_MAX) return -1;
 ub_clip_clpi_of(g, version, &c);
 c.n_coarse = count_coarse(g);
 ub_gr_write(&w, dst, n);
 clpi(&w, &c);
 if (w.bad || w.at != n) return -1;
 *out_n = n;
 return 0;
}

int ub_clip_clpi_parse(const uint8_t *b, uint32_t n, struct ub_clip_clpi *c) {
 struct ub_gr r;
 struct ub_clip_ep *ep = c->ep;
 uint32_t cap = c->ep_cap;
 memset(c, 0, sizeof *c);
 c->ep = ep;
 c->ep_cap = cap;
 ub_gr_read(&r, b, n);
 clpi(&r, c);
 return r.bad ? -1 : 0;
}
