/* The transport stream of a virtual clip (with Helper): which access units (AUs) of the bound file a
 * unit of clip k carries, and the unit's 32 source packets.
 *
 * Ownership: an AU of file time t (90 kHz) with delay d plays at PTS IN_k + (t + d - F_k) and belongs to
 * clip k and EP segment s when F_k + s seconds <= t + d < min(F_k + s + 1 seconds, F_k + D_k). Every AU
 * is emitted exactly once, in the segment its start falls in: continuous playback across EP units and
 * clips carries the file's AUs in order, none repeated or skipped; a fresh entry at an EP unit begins
 * with the first AU owned there, never an earlier one, and the decoder resumes at the first independent
 * AU (up to one restart interval of the file, as when stock seeks a disc stream).
 *
 * A segment is packed alone (a pure function of its owned AUs, the delay snapshot and the geometry):
 * every EP unit begins with PAT, PMT and PCR, then each AU's one or two PES (core, then extension; same
 * PTS) from its window start, 300 ms before its PTS, or right after the previous one; the rest is null
 * packets. The AU stays the unit of placement and ownership: its PES take consecutive audio slots (a
 * scheduled PSI/PCR slot may fall between them) and are never cut across EP segments. PSI and PCR recur
 * every 33 units on an axis shared by the reserve's clips; the arrival timestamps run on one 27 MHz
 * axis across every clip; the audio PID's continuity counter restarts at 0 at every EP unit and is kept
 * continuous across it by padding each segment's audio packets to a multiple of 16 (cc_padded: not
 * possible only when the segment has no room or its PESs no bytes to spread; the counter then jumps once).
 *
 * PES layout (BD authoring practice as tsMuxer 2.7.0 --blu-ray writes it): one frame or AU per PES, PTS
 * only, data_alignment_indicator 1 (byte 6 0x84: each PES begins with a sync word), original 0. stream_id
 * 0xbd has no extension (LPCM with its 4-byte private header, adding an unused slot after each mono sample);
 * 0xfd carries stream_id_extension ext (0x71
 * an AC-3 or DTS core, 0x72 an extension, standalone E-AC-3, TrueHD without a core). A stream with ext2
 * cuts every AU at the stream's split into two PES: the core on 0xfd/ext, then the extension (DTS-HD's
 * ExSS, an E-AC-3 dependent frame) on 0xfd/ext2, both with the AU's PTS. */
#ifndef UB_AUDIO_CLIP_TS_H
#define UB_AUDIO_CLIP_TS_H
#include <stdint.h>
#include "features/audio/clip/geometry.h"

struct ub_clip_au {
 int64_t t;               /* start in file time, 90 kHz, >= 0 */
 uint32_t dur;            /* its duration, 90 kHz (ownership is by the start alone) */
 const uint8_t *data;     /* its bytes; the packer copies them */
 uint32_t len;
 uint8_t independent;     /* a decoder can start here (AC-3 frame, TrueHD major sync, DTS core sync) */
 uint16_t lead;          /* TrueHD input lead in samples, zero for other formats */
};

/* How the bound format's AUs ride in PES and PMT (the format layer's choice). */
struct ub_clip_stream {
 uint8_t stream_type;     /* PMT stream_type: the BD coding type (0x80..0x86) */
 uint8_t sid;             /* PES stream_id: 0xbd, 0xc0 (MPEG audio), or 0xfd with ext */
 uint8_t ext;             /* stream_id_extension when sid == 0xfd */
 uint8_t priv_len;        /* bytes before each AU in its first PES's payload (at most 4) */
 /* One member for the positional initializers that end with { 0 } (it zeroes all three; a non-zero priv is
  * written by name). ext2 0: one PES per AU. Else every AU is two PES: its first split bytes (the core: an
  * AC-3 frame, a DTS core frame; a structure field, so one size for the whole plan) on 0xfd/ext, the rest on
  * 0xfd/ext2; sid must be 0xfd and every AU longer than split. */
 struct {
  uint8_t ext2;
  uint16_t split;
  uint8_t priv[4];
 };
};

/* EP segment s of clip k under one delay snapshot. */
struct ub_clip_seg {
 uint32_t s, u0, u1;      /* its units [E_s, E_s+1) */
 uint32_t slots;          /* packets of those units left after PSI and PCR */
 int64_t lo, hi;          /* the file times it owns: lo <= t < hi */
 uint32_t total;          /* AUs in the planned list (placed or left out) */
 uint32_t n, dropped;     /* AUs placed, AUs that did not fit (left out) */
 uint8_t cc_padded;       /* the audio packets end on a multiple of 16 */
};

/* Where one owned AU's PES go: its first packet slot (counting only audio-eligible slots of the
 * segment), m packets in all, the continuity counter of its first packet; per part (part[1].m == 0: one
 * PES) the PES size and its m packets, the first q of them full. m == 0: the AU did not fit and is left
 * out (its part records are not read). */
struct ub_clip_part { uint32_t pes, m, q; };
struct ub_clip_place { uint32_t ord, m, cc; struct ub_clip_part part[2]; };

/* Segment s of clip g under delay d90 (90 kHz, d > 0 plays the file later). */
void ub_clip_seg_of(const struct ub_clip_geom *g, uint32_t s, int64_t d90, struct ub_clip_seg *sg);
/* The first AU with t >= lo in a time-ordered list (the locate rule: never an earlier one). */
uint32_t ub_clip_au_first(const struct ub_clip_au *au, uint32_t n, int64_t lo);
/* Place the segment's owned AUs au[0..n) (exactly those with lo <= t < hi, in order). 0: every AU placed;
 * 1: the segment lacks the packets for all of them, or one of an AU's PES would exceed PES_packet_length,
 * and sg->dropped were left out whole (their bytes are not sent: a capacity refusal for CBR plans, a dropped
 * AU for VBR); -1: the list is out of window or order, or the split breaks the stream's rule (split > 0
 * exactly when ext2, then sid 0xfd and split < len of every AU). Every AU is checked before any place record
 * is written, so -1 places nothing (sg->n 0). */
int ub_clip_seg_plan(const struct ub_clip_geom *g, struct ub_clip_seg *sg, const struct ub_clip_au *au, uint32_t n,
                     const struct ub_clip_stream *st, int64_t d90, struct ub_clip_place *pl);
/* Unit u (sg->u0 <= u < sg->u1) of the planned segment: 32 source packets. */
void ub_clip_unit(const struct ub_clip_geom *g, const struct ub_clip_seg *sg, uint32_t u, const struct ub_clip_au *au,
                  const struct ub_clip_place *pl, const struct ub_clip_stream *st, int64_t d90, uint8_t out[UB_CLIP_UNIT_BYTES]);
/* The placed AUs whose packets lie in units [ua, ub) of the planned segment: indices [*first, *end) (empty
 * when none). ub_clip_unit reads the bytes of exactly these AUs for those units, so a reader needs only
 * their bytes. *whole: how many of them have every packet (the PES start included) inside [ua, ub). */
void ub_clip_seg_aus_in(const struct ub_clip_geom *g, const struct ub_clip_seg *sg, const struct ub_clip_place *pl,
                        uint32_t ua, uint32_t ub, uint32_t *first, uint32_t *end, uint32_t *whole);
/* A unit of nulls with the clip's PSI, PCR and arrival times (no AU is owned there, or the reserve
 * has no file). */
void ub_clip_unit_empty(const struct ub_clip_geom *g, uint32_t u, const struct ub_clip_stream *st, uint8_t out[UB_CLIP_UNIT_BYTES]);
/* The bound of a fresh entry's loss (90 kHz): the largest distance from an AU to the next independent AU,
 * or to the end of the file after the last one. -1: no independent AU at all. */
int64_t ub_clip_restart_gap(const struct ub_clip_au *au, uint32_t n);
#endif
