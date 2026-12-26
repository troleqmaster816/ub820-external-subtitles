/* engage's mirror of the files apl_bdv still reads raw (with Helper's modules): one bdv
 * incarnation's plan slots as its UB_AUD_PROTECTED records state them, and the topic UB_SFTP_PROTECTED_TOPIC rendered
 * from it for the SFTP server. Pure: engage_bus.c owns the one instance, feeds it the records, the end of the bound
 * peer and the store's attachment, and publishes the topic after each admitted record, the clearing end and an
 * attachment change.
 *   admit: role BDV, engage's boot, the peer's own (pid, birth) in the body; another incarnation than the bound one
 *          clears the mirror and binds to it; then the slot and the record's unacked mask (completeness) are kept.
 *   gone:  the end of the bound incarnation clears it.
 *   render: the held entries of the store's current attachment; INCOMPLETE while the newest record says other slots
 *          are not acknowledged yet; OVERFLOW when the entries do not fit (then no entry). */
#ifndef UB_PLATFORM_SUPERVISOR_PROT_MIRROR_H
#define UB_PLATFORM_SUPERVISOR_PROT_MIRROR_H
#include <stdint.h>
#include <string.h>
#include "platform/bus/aud_protect.h"

struct ub_prot_mirror {
 uint64_t boot, birth;            /* the bound incarnation (0: none) */
 uint32_t pid;
 uint16_t unacked;                /* the newest admitted record's */
 struct { uint8_t held; uint32_t media_gen; uint16_t len; uint8_t path[UB_AUD_PROT_PATH_MAX]; } slot[UB_AUD_PROT_SLOTS];
};

static inline void ub_prot_clear(struct ub_prot_mirror *m) { memset(m, 0, sizeof *m); }

/* A record body from a peer: 0 admitted (the mirror changed or not), -1 refused (malformed, another boot, not the
 * peer's own incarnation). is_bdv: the peer's authenticated role is BDV. */
static inline int ub_prot_admit(struct ub_prot_mirror *m, uint64_t engage_boot, int is_bdv, uint32_t peer_pid,
                                uint64_t peer_birth, const uint8_t *body, uint16_t n) {
 struct ub_aud_prot r;
 if (!is_bdv || !engage_boot || ub_aud_prot_get(body, n, &r) || r.boot != engage_boot || r.pid != peer_pid ||
     r.birth != peer_birth) return -1;
 if (m->pid != r.pid || m->birth != r.birth || m->boot != r.boot) {
  ub_prot_clear(m);
  m->pid = r.pid; m->birth = r.birth; m->boot = r.boot;
 }
 m->slot[r.slot].held = r.held; m->slot[r.slot].media_gen = r.media_gen; m->slot[r.slot].len = r.path_len;
 memcpy(m->slot[r.slot].path, r.path, r.path_len);
 m->unacked = r.unacked;
 return 0;
}

/* The end of a session: the bound incarnation's own clears the mirror. 1 when it did. */
static inline int ub_prot_gone(struct ub_prot_mirror *m, uint32_t pid, uint64_t birth) {
 if (!m->pid || m->pid != pid || m->birth != birth) return 0;
 ub_prot_clear(m);
 return 1;
}

/* The topic body for the store's attachment media_gen into out (cap bytes, at least UB_PROT_TOPIC_HDR); its length. */
static inline uint16_t ub_prot_render(const struct ub_prot_mirror *m, uint32_t media_gen, uint8_t *out, uint16_t cap) {
 uint32_t at = UB_PROT_TOPIC_HDR; uint8_t count = 0;
 if (m->unacked) { ub_prot_topic_hdr(out, media_gen, 0, UB_PROT_F_INCOMPLETE); return UB_PROT_TOPIC_HDR; }
 for (unsigned i = 0; i < UB_AUD_PROT_SLOTS; i++) {
  if (!m->slot[i].held || !media_gen || m->slot[i].media_gen != media_gen) continue;
  if (at + 2u + m->slot[i].len > cap) { ub_prot_topic_hdr(out, media_gen, 0, UB_PROT_F_OVERFLOW); return UB_PROT_TOPIC_HDR; }
  ub_bus_put16(out + at, m->slot[i].len); memcpy(out + at + 2u, m->slot[i].path, m->slot[i].len);
  at += 2u + m->slot[i].len; count++;
 }
 ub_prot_topic_hdr(out, media_gen, count, 0);
 return (uint16_t)at;
}
#endif
