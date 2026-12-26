/* Continuation of an already committed TS segment. */
#ifndef UB_CLIP_FRONTIER_H
#define UB_CLIP_FRONTIER_H
#include "features/audio/clip/ts.h"

/* Compact hints for untouched AUs. Times are relative to the EP start.
 * A 32 KiB AU and up to 15 padding packets fit in 8 bits per part. */
struct ub_clip_hint { uint32_t time; uint16_t ord; uint8_t m[2]; };
uint32_t ub_clip_ord(const struct ub_clip_geom *g, const struct ub_clip_seg *sg, uint32_t u);
/* The first free eligible slot and its audio continuity counter already
 * include any carried tail. Reuse an entire compatible suffix or place
 * only the untouched AUs after that floor. */
int ub_clip_seg_suffix(const struct ub_clip_geom *g, struct ub_clip_seg *sg, const struct ub_clip_au *au, uint32_t n,
                       const struct ub_clip_stream *st, int64_t d90, struct ub_clip_place *pl, uint32_t floor,
                       uint32_t cc, const struct ub_clip_hint *hint);
#endif
