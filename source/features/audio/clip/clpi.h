/* The clip information file (.clpi) of one virtual clip (with Helper; stock 1.82/1.85 reads it at
 * playlist start for every SubPlayItem, 0x0b8044 -> 0x0ea9a8).
 *
 * Its content is a function of clip k's geometry only (IN_k, OUT_k and the one TS rate) and of the
 * declared reserve format: one ATC and one STC sequence from SPN 0 (PCR PID 0x1001,
 * presentation IN_k..OUT_k), one program (PMT 0x0100) with the stream 0x1100, and an EP map for
 * that PID alone: entry s has PTS IN_k + s seconds and SPN 32 * E_s. The delay never enters, so a
 * delay change moves content between EP units but never the EP units. There is no entry for PID
 * 0x1b00, so stock's type-5 element reads the whole clip [0, N) (0x144ad0). */
#ifndef UB_AUDIO_CLIP_CLPI_H
#define UB_AUDIO_CLIP_CLPI_H
#include <stdint.h>
#include "features/audio/clip/geometry.h"

#define UB_CLIP_APP_TYPE 7u      /* Sub TS of a sub-path of elementary streams (out-of-mux) */
#define UB_CLIP_EP_TYPE 3u       /* EP_stream_type of an audio stream */
#define UB_CLIP_CLPI_MAX 0x100000u  /* stock 0xd7010 reads at most 1 MiB of clip information */

struct ub_clip_ep { uint64_t pts; uint32_t spn; };   /* PTS 90 kHz (33 bits) as stored: low 9 bits zero */

struct ub_clip_clpi {
 uint8_t version[4];
 uint8_t app_type, ep_type;
 uint32_t rate, n_packets;
 uint32_t pres_start, pres_end;
 uint16_t pcr_pid, pmt_pid, pid;
 uint8_t coding, presentation, fs, lang[3];
 uint32_t n_ep, n_coarse;
 /* writing: the EP entries come from the geometry; reading: the first ep_cap entries go to ep[] */
 const struct ub_clip_geom *g;
 struct ub_clip_ep *ep;
 uint32_t ep_cap;
};

/* EP entry s of clip g (s < g->segs) exactly: PTS 2 * (IN_k + 45000 s), SPN 32 * E_s. */
struct ub_clip_ep ub_clip_ep_entry(const struct ub_clip_geom *g, uint32_t s);
/* The record Helper writes for clip g (version: the playlist's). */
void ub_clip_clpi_of(const struct ub_clip_geom *g, const uint8_t version[4], struct ub_clip_clpi *c);
uint32_t ub_clip_clpi_size(const struct ub_clip_geom *g);
/* Compose: 0 and *out_n, or -1 (cap too small, or the file would exceed stock's 1 MiB). */
int ub_clip_clpi_compose(const struct ub_clip_geom *g, const uint8_t version[4], uint8_t *dst, uint32_t cap, uint32_t *out_n);
/* The same grammar reading a clip information file of this shape into c: 0 or -1. */
int ub_clip_clpi_parse(const uint8_t *b, uint32_t n, struct ub_clip_clpi *c);
#endif
