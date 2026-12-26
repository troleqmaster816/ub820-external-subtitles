/* Geometry of the virtual clips that carry an external audio file on stock Loader 1 (with Helper).
 *
 * One virtual clip per (reserve, PlayItem k). Clip k lives on PlayItem k's own PTS axis: stock 1.82/1.85
 * asks Loader 1 for the main path's PTS unchanged and looks it up in the sub clip's EP map
 * (0x12ff98, 0x0fec90, 0x144ad0; confirmed both builds), so clip time c (45 kHz) = PTS - (IN_k - L_k)
 * with the lead L_k = min(L, IN_k). The file's timeline is the concatenated PlayItem timeline: clip k
 * serves file time [F_k, F_k + D_k), F_k = sum of D_j for j < k, D_k = OUT_k - IN_k.
 *
 * Everything here is a function of (IN_k, OUT_k, F_k) and the one TS rate, never of the delay or the
 * file: N_k, the EP units and the CLPI do not move when the delay changes.
 *
 * Payload rule: no integer '/' or '%' (the Cortex-A9 has no divide instruction and payloads link no
 * __aeabi_*div): every division is ub_clip_div, checked against the host's division in the tests. */
#ifndef UB_AUDIO_CLIP_GEOMETRY_H
#define UB_AUDIO_CLIP_GEOMETRY_H
#include <stdint.h>

/* One TS rate for every format: 40 Mb/s of 188-byte packets. Loader 1 then buffers about 2.4 s ahead
 * whatever the format, and N_k < 2^32 for every PlayItem a u32 IN/OUT can describe (26.5 h). */
#define UB_CLIP_TS_RATE 40000000u
#define UB_CLIP_TS_RATE_BYTES (UB_CLIP_TS_RATE / 8u)      /* CLPI TS_recording_rate */
#define UB_CLIP_UNIT_PACKETS 32u                           /* one CacheRead granule of source packets */
#define UB_CLIP_PACKET 192u                                /* 4-byte TP_extra_header + 188-byte TS packet */
#define UB_CLIP_UNIT_BYTES (UB_CLIP_UNIT_PACKETS * UB_CLIP_PACKET)
/* The rate as exact fractions (40 Mb/s): one packet lasts 1504 * 27e6 / R = 5076/5 ticks of 27 MHz,
 * one unit 162432/5; at 45 kHz a unit is 6768/125 ticks. */
#define UB_CLIP_PKT27_NUM 5076u
#define UB_CLIP_PKT27_DEN 5u
#define UB_CLIP_UNIT45_NUM 125u
#define UB_CLIP_UNIT45_DEN 6768u
#define UB_CLIP_LEAD 13500u          /* L: 300 ms at 45 kHz, how long a PES arrives before its PTS */
#define UB_CLIP_EP_STEP 45000u       /* one EP entry per second of the PlayItem */
#define UB_CLIP_PSI_EVERY 33u        /* PAT, PMT and PCR every 33 units (39.7 ms) and at every EP unit */

/* Clip k of one load. in, out: the PlayItem's IN/OUT (45 kHz); f: F_k (45 kHz, absolute file time of
 * IN_k); base: the units of clips 0..k-1 of the same reserve, so the arrival clock and the PSI cadence
 * run on one axis across every clip boundary. */
struct ub_clip_geom {
 uint32_t in, out, lead;     /* lead: L_k */
 uint32_t units;             /* U_k; N_k = 32 * U_k source packets */
 uint32_t segs;              /* EP entries: one per started second of [IN_k, OUT_k) */
 uint64_t f, base;
};

/* n / d and n % d without a divide instruction (bit-serial; d > 0). */
uint64_t ub_clip_div(uint64_t n, uint32_t d, uint32_t *rem);

/* Clip k's geometry from its PlayItem and the totals of the clips before it. -1 when IN_k >= OUT_k
 * (stock's PTS window would be empty or wrap). */
int ub_clip_geom_make(uint32_t in, uint32_t out, uint64_t f, uint64_t base, struct ub_clip_geom *g);

/* The unit that holds clip time c (45 kHz): floor(c * 125 / 6768). */
uint32_t ub_clip_unit_at45(uint64_t c);
/* The same for a clip time in 90 kHz (access units are timed in 90 kHz). */
uint32_t ub_clip_unit_at90(uint64_t c90);
/* E_s: the first unit of EP segment s (s == segs gives units, the end of the clip). */
uint32_t ub_clip_ep_unit(const struct ub_clip_geom *g, uint32_t s);
/* The EP segment that holds unit u (u < units). */
uint32_t ub_clip_seg_of_unit(const struct ub_clip_geom *g, uint32_t u);
/* ATS (30 bits, 27 MHz) of source packet p of the clip, on the axis shared with the clips before it. */
uint32_t ub_clip_ats(const struct ub_clip_geom *g, uint32_t p);
/* The clip's system time (27 MHz) when source packet p arrives: (IN_k - L_k) * 600 + p * 5076/5. */
uint64_t ub_clip_stc27(const struct ub_clip_geom *g, uint32_t p);
#endif
