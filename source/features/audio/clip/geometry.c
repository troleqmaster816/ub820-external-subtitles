/* Clip geometry (geometry.h). No '/' or '%': ub_clip_div is the one division. */
#include "features/audio/clip/geometry.h"

uint64_t ub_clip_div(uint64_t n, uint32_t d, uint32_t *rem) {
 uint64_t q = 0, r = 0;
 int i;
 /* constant shifts only: a variable 64-bit shift would be a libgcc call on ARM */
 for (i = 0; i < 64; i++) {
  r = (r << 1) | (n >> 63);
  n <<= 1;
  q <<= 1;
  if (r >= d) { r -= d; q |= 1; }
 }
 if (rem) *rem = (uint32_t)r;
 return q;
}

int ub_clip_geom_make(uint32_t in, uint32_t out, uint64_t f, uint64_t base, struct ub_clip_geom *g) {
 uint32_t d;
 if (in >= out) return -1;
 d = out - in;
 g->in = in;
 g->out = out;
 g->lead = in < UB_CLIP_LEAD ? in : UB_CLIP_LEAD;
 /* (lead + d) < 2^32 + 13500, times 125: below 2^40 */
 g->units = (uint32_t)ub_clip_div(((uint64_t)g->lead + d) * UB_CLIP_UNIT45_NUM + (UB_CLIP_UNIT45_DEN - 1u), UB_CLIP_UNIT45_DEN, 0);
 g->segs = (uint32_t)ub_clip_div((uint64_t)d + (UB_CLIP_EP_STEP - 1u), UB_CLIP_EP_STEP, 0);
 g->f = f;
 g->base = base;
 return 0;
}

uint32_t ub_clip_unit_at45(uint64_t c) { return (uint32_t)ub_clip_div(c * UB_CLIP_UNIT45_NUM, UB_CLIP_UNIT45_DEN, 0); }
uint32_t ub_clip_unit_at90(uint64_t c90) { return (uint32_t)ub_clip_div(c90 * UB_CLIP_UNIT45_NUM, 2u * UB_CLIP_UNIT45_DEN, 0); }

uint32_t ub_clip_ep_unit(const struct ub_clip_geom *g, uint32_t s) {
 uint64_t c;
 if (s >= g->segs) return g->units;
 c = (uint64_t)g->lead + (uint64_t)UB_CLIP_EP_STEP * s;
 return c <= UB_CLIP_LEAD ? 0u : ub_clip_unit_at45(c - UB_CLIP_LEAD);
}

uint32_t ub_clip_seg_of_unit(const struct ub_clip_geom *g, uint32_t u) {
 uint32_t lo = 0, hi = g->segs;          /* E_lo <= u < E_hi */
 while (hi - lo > 1) {
  uint32_t mid = lo + ((hi - lo) >> 1);
  if (ub_clip_ep_unit(g, mid) <= u) lo = mid; else hi = mid;
 }
 return lo;
}

uint32_t ub_clip_ats(const struct ub_clip_geom *g, uint32_t p) {
 uint64_t n = (g->base * UB_CLIP_UNIT_PACKETS + p) * UB_CLIP_PKT27_NUM;
 return (uint32_t)ub_clip_div(n, UB_CLIP_PKT27_DEN, 0) & 0x3fffffffu;
}

uint64_t ub_clip_stc27(const struct ub_clip_geom *g, uint32_t p) {
 return (uint64_t)(g->in - g->lead) * 600u + ub_clip_div((uint64_t)p * UB_CLIP_PKT27_NUM, UB_CLIP_PKT27_DEN, 0);
}
