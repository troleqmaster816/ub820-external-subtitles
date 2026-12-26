/* The files External Audio still reads raw, stated by apl_bdv (the only part that knows) and handed to the SFTP
 * server through engage (with Helper's modules). One codec for all three: bdv's report, engage's mirror and topic,
 * ub-sftp-ufs's check. Pure; the bus's little-endian byte order (wire.h).
 *
 * UB_AUD_PROTECTED (0x0504, MUTATE family 0, role BDV), one plan slot per record, 32 + path_len bytes:
 *   +0 u64 boot (engage's, from the AUDIO topic)  +8 u32 pid  +12 u64 birth (bdv's incarnation)
 *   +20 u32 media_gen (the plan's attachment)  +24 u16 unacked: the other slots whose state engage has not
 *   acknowledged yet (never this record's own bit)  +26 u8 slot (0..15)  +27 u8 held (0|1)
 *   +28 u16 path_len (0 when not held; 1..UB_AUD_PROT_PATH_MAX when held)  +30 u16 reserved (0)
 *   +32 path: the exact UTF-8 bytes relative to the stick's root, no leading '/' (as bdv looked the file up).
 * UB_SFTP_PROTECTED_TOPIC (0x0505, EVENT, roles SFTP | CTL): +0 u32 media_gen  +4 u8 count  +5 u8 flags
 *   (UB_PROT_F_OVERFLOW: the set does not fit; UB_PROT_F_INCOMPLETE: engage does not have bdv's whole set yet;
 *   either one: count 0)  +6 u16 reserved (0)  +8 count x (u16 len, len bytes). */
#ifndef UB_PLATFORM_BUS_AUD_PROTECT_H
#define UB_PLATFORM_BUS_AUD_PROTECT_H
#include <stdint.h>
#include "platform/bus/wire.h"

#define UB_AUD_PROTECTED          0x0504u
#define UB_SFTP_PROTECTED_TOPIC   0x0505u
#define UB_AUD_PROT_SLOTS         16u
#define UB_AUD_PROT_PATH_MAX      960u     /* = UB_AUD_PATH_MAX (hosts/bdv/audio_io.h) */
#define UB_AUD_PROT_HDR           32u
#define UB_AUD_PROT_MAX           (UB_AUD_PROT_HDR + UB_AUD_PROT_PATH_MAX)
#define UB_PROT_TOPIC_HDR         8u
enum { UB_PROT_F_OVERFLOW = 1u, UB_PROT_F_INCOMPLETE = 2u };
_Static_assert(UB_AUD_PROT_MAX <= UB_BUS_MUTATE_BODY_MAX, "a slot's record fits one mutation");

struct ub_aud_prot {
 uint64_t boot, birth;
 uint32_t pid, media_gen;
 uint16_t unacked, path_len;
 uint8_t slot, held;
 uint8_t path[UB_AUD_PROT_PATH_MAX];
};

static inline void ub_prot_put64(uint8_t *p, uint64_t v) { ub_bus_put32(p, (uint32_t)v); ub_bus_put32(p + 4, (uint32_t)(v >> 32)); }
static inline uint64_t ub_prot_get64(const uint8_t *p) { return (uint64_t)ub_bus_get32(p) | (uint64_t)ub_bus_get32(p + 4) << 32; }

/* The record's bytes into out (UB_AUD_PROT_MAX); its length, or 0 when r is not a valid record. */
static inline uint16_t ub_aud_prot_put(uint8_t *out, const struct ub_aud_prot *r) {
 if (r->slot >= UB_AUD_PROT_SLOTS || r->held > 1u || (r->unacked >> r->slot & 1u) ||
     (r->held ? !r->path_len || r->path_len > UB_AUD_PROT_PATH_MAX : r->path_len != 0)) return 0;
 ub_prot_put64(out, r->boot); ub_bus_put32(out + 8, r->pid); ub_prot_put64(out + 12, r->birth);
 ub_bus_put32(out + 20, r->media_gen); ub_bus_put16(out + 24, r->unacked);
 out[26] = r->slot; out[27] = r->held; ub_bus_put16(out + 28, r->path_len); ub_bus_put16(out + 30, 0);
 for (uint16_t i = 0; i < r->path_len; i++) out[UB_AUD_PROT_HDR + i] = r->path[i];
 return (uint16_t)(UB_AUD_PROT_HDR + r->path_len);
}
/* 0 and *r filled; -1 malformed (length, slot, held, path length, the own unacked bit, reserved). */
static inline int ub_aud_prot_get(const uint8_t *b, uint16_t n, struct ub_aud_prot *r) {
 if (n < UB_AUD_PROT_HDR || n > UB_AUD_PROT_MAX) return -1;
 r->boot = ub_prot_get64(b); r->pid = ub_bus_get32(b + 8); r->birth = ub_prot_get64(b + 12);
 r->media_gen = ub_bus_get32(b + 20); r->unacked = ub_bus_get16(b + 24);
 r->slot = b[26]; r->held = b[27]; r->path_len = ub_bus_get16(b + 28);
 if (ub_bus_get16(b + 30) || n != UB_AUD_PROT_HDR + r->path_len || r->slot >= UB_AUD_PROT_SLOTS || r->held > 1u ||
     (r->unacked >> r->slot & 1u) || (r->held ? !r->path_len : r->path_len != 0)) return -1;
 for (uint16_t i = 0; i < r->path_len; i++) r->path[i] = b[UB_AUD_PROT_HDR + i];
 return 0;
}

/* The topic's header; the paths follow, each u16 len + bytes. */
static inline void ub_prot_topic_hdr(uint8_t *out, uint32_t media_gen, uint8_t count, uint8_t flags) {
 ub_bus_put32(out, media_gen); out[4] = count; out[5] = flags; ub_bus_put16(out + 6, 0);
}
/* Checks a topic body whole: 0 and its header fields; -1 malformed (flags outside the two bits, a flag with
 * entries, an entry past the body, an empty or over-long path, bytes after the last entry). */
static inline int ub_prot_topic_get(const uint8_t *b, uint16_t n, uint32_t *media_gen, uint8_t *count, uint8_t *flags) {
 uint32_t at = UB_PROT_TOPIC_HDR;
 if (n < UB_PROT_TOPIC_HDR || ub_bus_get16(b + 6) || (b[5] & ~3u) || (b[5] && b[4])) return -1;
 for (unsigned i = 0; i < b[4]; i++) {
  uint16_t l;
  if (at + 2u > n) return -1;
  l = ub_bus_get16(b + at);
  if (!l || l > UB_AUD_PROT_PATH_MAX || at + 2u + l > n) return -1;
  at += 2u + l;
 }
 if (at != n) return -1;
 *media_gen = ub_bus_get32(b); *count = b[4]; *flags = b[5];
 return 0;
}
#endif
