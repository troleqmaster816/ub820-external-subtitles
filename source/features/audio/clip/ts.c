/* Transport stream of a virtual clip (ts.h). No '/' or '%' (ub_clip_div). */
#include "features/audio/clip/frontier.h"
#include "features/audio/clip/mpls.h"
#include <string.h>

#define TS 188u
#define PSI_SLOTS 3u              /* PAT, PMT, PCR at the start of a PSI unit */
#define PTS33 0x1ffffffffll

/* BD mono LPCM carries M1 followed by an unused sample slot.
 * File offsets, committed tails and silence stay in unpadded bytes. */
static unsigned mono_bytes(const struct ub_clip_stream *st) {
 return st->stream_type==0x80 && st->priv_len==4 && st->priv[2]>>4==1 ? (st->priv[3]==0x40 ? 2 : 3) : 0;
}

static int psi_unit(const struct ub_clip_geom *g, const struct ub_clip_seg *sg, uint32_t u) {
 uint32_t r;
 if (u == sg->u0) return 1;
 ub_clip_div(g->base + u, UB_CLIP_PSI_EVERY, &r);
 return r == 0;
}

/* PSI units in [a, b) other than the segment's first (multiples of 33 on the reserve's unit axis) */
static uint32_t psi_between(const struct ub_clip_geom *g, uint32_t a, uint32_t b) {
 if (b <= a) return 0;
 return (uint32_t)(ub_clip_div(g->base + b - 1u, UB_CLIP_PSI_EVERY, 0) - ub_clip_div(g->base + a - 1u, UB_CLIP_PSI_EVERY, 0));
}

/* audio slots of the segment before unit u */
uint32_t ub_clip_ord(const struct ub_clip_geom *g, const struct ub_clip_seg *sg, uint32_t u) {
 uint32_t n = u - sg->u0;
 if (!n) return 0;
 return UB_CLIP_UNIT_PACKETS * n - PSI_SLOTS * (1u + psi_between(g, sg->u0 + 1u, u));
}

void ub_clip_seg_of(const struct ub_clip_geom *g, uint32_t s, int64_t d90, struct ub_clip_seg *sg) {
 int64_t start = 2 * (int64_t)g->f + 90000ll * s, end = start + 90000, clip_end = 2 * (int64_t)(g->f + (g->out - g->in));
 memset(sg, 0, sizeof *sg);
 sg->s = s;
 sg->u0 = ub_clip_ep_unit(g, s);
 sg->u1 = ub_clip_ep_unit(g, s + 1u);
 sg->slots = ub_clip_ord(g, sg, sg->u1);
 sg->lo = start - d90;
 sg->hi = (end < clip_end ? end : clip_end) - d90;
}

uint32_t ub_clip_au_first(const struct ub_clip_au *au, uint32_t n, int64_t lo) {
 uint32_t a = 0, b = n;
 while (a < b) {
  uint32_t mid = a + ((b - a) >> 1);
  if (au[mid].t < lo) a = mid + 1u; else b = mid;
 }
 return a;
}

/* the header bytes of an AU's PES part k, private bytes included: part 1 (the extension) is always 0xfd
 * with ext2 and carries no private bytes */
static uint32_t part_header(const struct ub_clip_stream *st, uint32_t k) {
 return k ? 17u : (st->sid == 0xfd ? 17u : 14u) + st->priv_len;
}

static int64_t pts90(const struct ub_clip_geom *g, int64_t t, int64_t d90) {
 return 2 * (int64_t)g->in + t + d90 - 2 * (int64_t)g->f;
}

/* q: the PES's full packets when it is spread over m packets (q full, one with the rest, then one byte
 * each); the header stays whole in the first packet as long as m <= pes - header + 1 */
static uint32_t full_packets(uint32_t pes, uint32_t m) {
 uint32_t q;
 if (m == 1) return 0;
 q = (uint32_t)ub_clip_div(pes - m, TS - 5u, 0);
 return q < m - 1u ? q : m - 1u;
}

int ub_clip_seg_plan(const struct ub_clip_geom *g, struct ub_clip_seg *sg, const struct ub_clip_au *au, uint32_t n,
                     const struct ub_clip_stream *st, int64_t d90, struct ub_clip_place *pl) {
 return ub_clip_seg_suffix(g,sg,au,n,st,d90,pl,0,0,NULL);
}

int ub_clip_seg_suffix(const struct ub_clip_geom *g, struct ub_clip_seg *sg, const struct ub_clip_au *au, uint32_t n,
                       const struct ub_clip_stream *st, int64_t d90, struct ub_clip_place *pl, uint32_t floor,
                       uint32_t cc, const struct ub_clip_hint *hint) {
 uint32_t i, k, total = 0, left, rest, end = floor;
 sg->total = sg->n = sg->dropped = 0;
 if (floor > sg->slots || cc > 15) return -1;
 /* every AU is checked before any place record is written */
 for (i = 0; i < n; i++) {
  if (au[i].t < sg->lo || au[i].t >= sg->hi || au[i].t < 0 || (i && au[i].t <= au[i - 1u].t)) return -1;
  if (st->ext2 ? st->sid != 0xfd || !st->split || st->split >= au[i].len : st->split != 0) return -1;
 }
 sg->total = n;
 /* each part's PES and its fewest packets; the AU is placed or left out whole: a part over PES_packet_length
  * (checked on the payload, before any addition) or no room left for the sum */
 for (i = 0; i < n; i++) {
  uint32_t m = 0, len[2] = { st->split ? st->split : au[i].len, au[i].len - st->split };
  if (mono_bytes(st)) {
   if (len[0]>32767u) return -1;
   len[0]*=2;
  }
  memset(pl[i].part, 0, sizeof pl[i].part);
  for (k = 0; k < (st->split ? 2u : 1u); k++) {
   uint32_t h = part_header(st, k);
   if (len[k] > 0xffffu - (h - 6u)) { m = 0; break; }
   pl[i].part[k].pes = h + len[k];
   pl[i].part[k].m = (uint32_t)ub_clip_div(pl[i].part[k].pes + (TS - 5u), TS - 4u, 0);
   m += pl[i].part[k].m;
  }
  if (m > sg->slots - floor - total) m = 0;
  pl[i].m = m;
  total += m;
 }
 /* Never adjust a committed part. A shorter replacement may keep the
  * old packet count only when its header and at least one byte per
  * following packet still fit. Validate all hints before applying any. */
 uint32_t after = floor;
 for (i = 0; hint && i < n; i++) {
  uint32_t m = hint[i].m[0]+hint[i].m[1];
  if (!pl[i].m || hint[i].time != au[i].t-sg->lo || hint[i].ord < after ||
      hint[i].ord+m > sg->slots) { hint = NULL; break; }
  for (k = 0; k < 2; k++) {
   const struct ub_clip_part *part = &pl[i].part[k];
   if (part->m ? hint[i].m[k] < part->m || hint[i].m[k] > part->pes-part_header(st,k)+1 : hint[i].m[k]) {
    hint = NULL; break;
   }
  }
  if (hint) after = hint[i].ord+m;
 }
 if (hint) {
  for (i = 0; i < n; i++) {
   pl[i].ord = hint[i].ord;
   pl[i].cc = cc & 15u;
   pl[i].m = 0;
   for (k = 0; k < 2; k++) {
    struct ub_clip_part *part = &pl[i].part[k];
    if ((part->m = hint[i].m[k]) != 0) part->q = full_packets(part->pes,part->m);
    pl[i].m += part->m;
   }
   cc += pl[i].m;
  }
  sg->n = n;
  sg->cc_padded = !(cc & 15u);
  return 0;
 }
 /* continuity padding: spread the last part of the last PESs over more packets until the audio packets end
  * on a multiple of 16 (the next segment starts its counter at 0); a part's header stays whole in its first
  * packet while m <= pes - header + 1 */
 left = (16u - ((cc+total) & 15u)) & 15u;
 if (left > sg->slots - floor - total) left = 0;
 for (i = n; i-- > 0 && left;) {
  struct ub_clip_part *p;
  uint32_t room, x, h;
  if (!pl[i].m) continue;
  k = pl[i].part[1].m ? 1u : 0u;
  p = &pl[i].part[k];
  h = part_header(st, k);
  if (p->pes + 1u < h + p->m) continue;
  room = p->pes + 1u - h - p->m;
  x = room < left ? room : left;
  p->m += x; pl[i].m += x; total += x; left -= x;
 }
 sg->cc_padded = ((cc+total) & 15u) == 0;
 /* positions: from the window 300 ms before the PTS, after the previous PES, and never later than leaves
  * room for this PES and every later one before the next EP unit (rest) */
 rest = total;
 for (i = 0; i < n; i++) {
  int64_t c = pts90(g, au[i].t, d90) - 2 * (int64_t)(g->in - g->lead) - 2 * (int64_t)UB_CLIP_LEAD;
  uint32_t w = c <= 0 ? 0u : ub_clip_unit_at90((uint64_t)c), want;
  if (!pl[i].m) { pl[i].ord = end; pl[i].cc = 0; sg->dropped++; continue; }
  if (w < sg->u0) w = sg->u0;
  want = w >= sg->u1 ? sg->slots : ub_clip_ord(g, sg, w);
  if (want > sg->slots - rest) want = sg->slots - rest;
  if (want < end) want = end;
  pl[i].ord = want;
  for (k = 0; k < 2u; k++)                 /* after the padding: q follows each part's final m */
   if (pl[i].part[k].m) pl[i].part[k].q = full_packets(pl[i].part[k].pes, pl[i].part[k].m);
  pl[i].cc = cc & 15u;
  cc += pl[i].m;
  end = want + pl[i].m;
  rest -= pl[i].m;
  sg->n++;
 }
 return sg->dropped ? 1 : 0;
}

static uint32_t crc32(const uint8_t *b, uint32_t n) {
 uint32_t c = 0xffffffffu, i;
 int k;
 for (i = 0; i < n; i++) {
  c ^= (uint32_t)b[i] << 24;
  for (k = 0; k < 8; k++) c = c & 0x80000000u ? c << 1 ^ 0x04c11db7u : c << 1;
 }
 return c;
}

static void head(uint8_t *p, uint32_t pid, int start, uint8_t afc, uint32_t cc) {
 p[0] = 0x47;
 p[1] = (uint8_t)((start ? 0x40u : 0u) | (pid >> 8 & 0x1fu));
 p[2] = (uint8_t)(pid & 0xffu);
 p[3] = (uint8_t)(afc << 4 | (cc & 15u));
}

/* a section from p[5] (pointer_field 0), CRC appended, the rest 0xff */
static void section(uint8_t *p, uint32_t pid, uint32_t cc, const uint8_t *sec, uint32_t n) {
 uint32_t crc = crc32(sec, n);
 memset(p, 0xff, TS);
 head(p, pid, 1, 1, cc);
 p[4] = 0;
 memcpy(p + 5, sec, n);
 p[5 + n] = (uint8_t)(crc >> 24); p[6 + n] = (uint8_t)(crc >> 16); p[7 + n] = (uint8_t)(crc >> 8); p[8 + n] = (uint8_t)crc;
}

static void pat(uint8_t *p, uint32_t cc) {
 static const uint8_t sec[] = { 0x00, 0xb0, 0x0d, 0x00, 0x00, 0xc1, 0x00, 0x00, 0x00, 0x01,
                                (uint8_t)(0xe0 | UB_CLIP_PMT_PID >> 8), (uint8_t)(UB_CLIP_PMT_PID & 0xff) };
 section(p, 0, cc, sec, sizeof sec);
}

static void pmt(uint8_t *p, uint32_t cc, const struct ub_clip_stream *st) {
 /* program 1, PCR PID 0x1001, registration descriptor "HDMV", one audio stream on PID 0x1100 */
 uint8_t sec[] = { 0x02, 0xb0, 0x18, 0x00, 0x01, 0xc1, 0x00, 0x00,
                   (uint8_t)(0xe0 | UB_CLIP_PCR_PID >> 8), (uint8_t)(UB_CLIP_PCR_PID & 0xff), 0xf0, 0x06,
                   0x05, 0x04, 'H', 'D', 'M', 'V',
                   0, (uint8_t)(0xe0 | UB_CLIP_PID >> 8), (uint8_t)(UB_CLIP_PID & 0xff), 0xf0, 0x00 };
 sec[18] = st->stream_type;
 section(p, UB_CLIP_PMT_PID, cc, sec, sizeof sec);
}

static void pcr(uint8_t *p, uint64_t stc27) {
 uint32_t ext;
 uint64_t base = ub_clip_div(stc27, 300, &ext) & PTS33;
 memset(p, 0xff, TS);
 head(p, UB_CLIP_PCR_PID, 0, 2, 0);     /* adaptation field only: the counter does not advance */
 p[4] = TS - 5u;
 p[5] = 0x10;                           /* PCR_flag */
 p[6] = (uint8_t)(base >> 25); p[7] = (uint8_t)(base >> 17); p[8] = (uint8_t)(base >> 9); p[9] = (uint8_t)(base >> 1);
 p[10] = (uint8_t)((base & 1u) << 7 | 0x7eu | (ext >> 8 & 1u));
 p[11] = (uint8_t)ext;
}

static void null_packet(uint8_t *p) {
 memset(p, 0xff, TS);
 head(p, 0x1fff, 0, 1, 0);
}

/* The PES header (and, in part 0, the format's private bytes) of part k of an AU: part 1 is 0xfd/ext2 */
static uint32_t pes_head(uint8_t *h, const struct ub_clip_part *pt, const struct ub_clip_stream *st, uint32_t k, int64_t pts) {
 uint32_t n = 0, len = pt->pes - 6u, priv = k ? 0u : st->priv_len;
 uint64_t x = (uint64_t)pts & PTS33;
 uint8_t sid = k ? 0xfd : st->sid;
 int ext = sid == 0xfd;
 h[n++] = 0; h[n++] = 0; h[n++] = 1; h[n++] = sid;
 h[n++] = (uint8_t)(len >> 8); h[n++] = (uint8_t)len;
 h[n++] = 0x84;                          /* '10', data_alignment_indicator: the payload starts with a sync word */
 h[n++] = ext ? 0x81 : 0x80;             /* PTS only, PES_extension */
 h[n++] = ext ? 8 : 5;
 h[n++] = (uint8_t)(0x21 | (x >> 29 & 0x0e)); h[n++] = (uint8_t)(x >> 22);
 h[n++] = (uint8_t)((x >> 14 & 0xfe) | 1); h[n++] = (uint8_t)(x >> 7); h[n++] = (uint8_t)((x << 1 & 0xfe) | 1);
 if (ext) { h[n++] = 0x01; h[n++] = 0x81; h[n++] = (uint8_t)((k ? st->ext2 : st->ext) & 0x7f); }   /* PES_extension_flag_2, length 1 */
 memcpy(h + n, st->priv, priv);
 return n + priv;
}

/* Packet j of an AU's packets (j counts across both parts; the continuity counter runs on across them) */
static void audio_packet(uint8_t *p, const struct ub_clip_place *pl, uint32_t j, const struct ub_clip_au *au,
                         uint8_t h[2][32], const uint32_t hl[2], const struct ub_clip_stream *st) {
 unsigned mono = mono_bytes(st);
 uint32_t k = j >= pl->part[0].m, jj = k ? j - pl->part[0].m : j, off, len, i;
 const struct ub_clip_part *pt = &pl->part[k];
 const uint8_t *src = au->data + (k ? pl->part[0].pes - hl[0] : 0u);   /* part 1 follows part 0's payload */
 uint8_t *d;
 /* q full packets, then one with the rest but a byte for each later packet, then one byte each */
 uint32_t r = pt->pes - (TS - 4u) * pt->q - (pt->m - 1u - pt->q);
 if (jj < pt->q) { off = (TS - 4u) * jj; len = TS - 4u; }
 else if (jj == pt->q) { off = (TS - 4u) * pt->q; len = r; }
 else { off = (TS - 4u) * pt->q + r + (jj - pt->q - 1u); len = 1; }
 if (len == TS - 4u) { head(p, UB_CLIP_PID, jj == 0, 1, pl->cc + j); d = p + 4; }
 else {
  uint32_t af = TS - 5u - len;
  head(p, UB_CLIP_PID, jj == 0, 3, pl->cc + j);
  p[4] = (uint8_t)af;
  if (af) { p[5] = 0; memset(p + 6, 0xff, af - 1u); }
  d = p + 5 + af;
 }
 /* DD+ transport priority follows the part even on a mid-PES read.
  * FD/72 is primary when standalone and dependent after an AC-3 core. */
 if (st->stream_type == 0x84 && !k) p[1] |= 0x20u;
 if (mono) {
  /* A TS packet may start inside either slot of a 24-bit sample. */
  for (i=0;i<len && off+i<hl[0];i++) d[i]=h[0][off+i];
  if (i==len) return;
  unsigned phase, sample=ub_clip_div(off+i-hl[0],2*mono,&phase);
  for (;i<len;i++) {
   d[i]=phase<mono ? src[sample*mono+phase] : 0;
   if (++phase==2*mono) { phase=0; sample++; }
  }
  return;
 }
 for (i = 0; i < len; i++) { uint32_t o = off + i; d[i] = o < hl[k] ? h[k][o] : src[o - hl[k]]; }
}

/* both parts' headers of placed AU i (a unit may begin anywhere in either part) */
static void pes_heads(uint8_t h[2][32], uint32_t hl[2], const struct ub_clip_place *pl, const struct ub_clip_stream *st, int64_t pts) {
 uint32_t k;
 for (k = 0; k < 2u; k++) hl[k] = pl->part[k].m ? pes_head(h[k], &pl->part[k], st, k, pts) : 0u;
}

void ub_clip_unit(const struct ub_clip_geom *g, const struct ub_clip_seg *sg, uint32_t u, const struct ub_clip_au *au,
                  const struct ub_clip_place *pl, const struct ub_clip_stream *st, int64_t d90, uint8_t out[UB_CLIP_UNIT_BYTES]) {
 /* a unit outside the planned segment carries nothing of it: null packets on the arrival clock */
 int inside = u >= sg->u0 && u < sg->u1;
 uint32_t i, r, ord = inside ? ub_clip_ord(g, sg, u) : 0, psi = inside && psi_unit(g, sg, u);
 uint32_t nau = inside ? sg->total : 0, a = 0, b = nau, cur, hl[2] = { 0, 0 };
 uint64_t q = ub_clip_div((g->base * UB_CLIP_UNIT_PACKETS + (uint64_t)UB_CLIP_UNIT_PACKETS * u) * UB_CLIP_PKT27_NUM, UB_CLIP_PKT27_DEN, &r);
 uint8_t h[2][32];
 while (a < b) {                          /* the first AU whose packets end after this unit's first slot */
  uint32_t mid = a + ((b - a) >> 1);
  if (pl[mid].ord + pl[mid].m <= ord) a = mid + 1u; else b = mid;
 }
 cur = a;
 if (cur < nau && pl[cur].m) pes_heads(h, hl, &pl[cur], st, pts90(g, au[cur].t, d90));
 for (i = 0; i < UB_CLIP_UNIT_PACKETS; i++) {
  uint8_t *p = out + UB_CLIP_PACKET * i;
  uint32_t ats = (uint32_t)q & 0x3fffffffu;
  p[0] = (uint8_t)(ats >> 24); p[1] = (uint8_t)(ats >> 16); p[2] = (uint8_t)(ats >> 8); p[3] = (uint8_t)ats;
  /* 5076/5 ticks of 27 MHz per packet, exactly: 1015 and a fifth */
  q += UB_CLIP_PKT27_NUM / UB_CLIP_PKT27_DEN;
  if (++r >= UB_CLIP_PKT27_DEN) { r -= UB_CLIP_PKT27_DEN; q++; }
  p += 4;
  if (psi && i < PSI_SLOTS) {
   /* an EP unit off the cadence repeats the last PSI (same counter, same bytes: a legal duplicate) */
   uint32_t cc = (uint32_t)ub_clip_div(g->base + u, UB_CLIP_PSI_EVERY, 0) & 15u;
   if (i == 0) pat(p, cc);
   else if (i == 1) pmt(p, cc, st);
   else pcr(p, ub_clip_stc27(g, UB_CLIP_UNIT_PACKETS * u + i));
   continue;
  }
  while (cur < nau && pl[cur].ord + pl[cur].m <= ord) {
   cur++;
   if (cur < nau && pl[cur].m) pes_heads(h, hl, &pl[cur], st, pts90(g, au[cur].t, d90));
  }
  if (cur < nau && pl[cur].m && pl[cur].ord <= ord) audio_packet(p, &pl[cur], ord - pl[cur].ord, &au[cur], h, hl, st);
  else null_packet(p);
  ord++;
 }
}

void ub_clip_seg_aus_in(const struct ub_clip_geom *g, const struct ub_clip_seg *sg, const struct ub_clip_place *pl,
                        uint32_t ua, uint32_t ub, uint32_t *first, uint32_t *end, uint32_t *whole) {
 uint32_t a = 0, b = sg->total, lo, hi, i;
 if (ua < sg->u0) ua = sg->u0;
 if (ub > sg->u1) ub = sg->u1;
 *first = *end = *whole = 0;
 if (ua >= ub) return;
 lo = ub_clip_ord(g, sg, ua);
 hi = ub_clip_ord(g, sg, ub);
 while (a < b) {                          /* the first AU whose packets end after slot lo */
  uint32_t mid = a + ((b - a) >> 1);
  if (pl[mid].ord + pl[mid].m <= lo) a = mid + 1u; else b = mid;
 }
 for (i = a; i < sg->total && pl[i].ord < hi; i++)
  if (pl[i].m && pl[i].ord >= lo && pl[i].ord + pl[i].m <= hi) ++*whole;
 *first = a;
 *end = i;
}

void ub_clip_unit_empty(const struct ub_clip_geom *g, uint32_t u, const struct ub_clip_stream *st, uint8_t out[UB_CLIP_UNIT_BYTES]) {
 struct ub_clip_seg sg;
 ub_clip_seg_of(g, ub_clip_seg_of_unit(g, u), 0, &sg);
 ub_clip_unit(g, &sg, u, 0, 0, st, 0, out);
}

int64_t ub_clip_restart_gap(const struct ub_clip_au *au, uint32_t n) {
 int64_t gap = -1, last = n ? au[0].t : 0, tail;
 uint32_t i, seen = 0;
 for (i = 0; i < n; i++)
  if (au[i].independent) {
   if (au[i].t - last > gap) gap = au[i].t - last;
   last = au[i].t;
   seen = 1;
  }
 if (!seen) return -1;
 /* after the last independent AU a fresh entry loses the rest of the file */
 tail = au[n - 1u].t + au[n - 1u].dur - last;
 return tail > gap ? tail : gap;
}
