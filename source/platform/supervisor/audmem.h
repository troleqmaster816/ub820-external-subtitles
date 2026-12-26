/* Engage's per-disc audio memory: the store overlay sub/ub820_audio.cfg (domain 6). Edits stay in
 * admission order until a durable flush; recall and restore read the same projection. Pure. */
#ifndef UB_AUDMEM_H
#define UB_AUDMEM_H
#include "platform/bus/audio.h"
#include "platform/store/store.h"
#include "platform/supervisor/ledger.h"

#define UB_AM_ROW 128u                       /* a row's fixed bytes before its path */
#define UB_AM_MAX (UB_AM_ROW+UB_AI_PATH_MAX+56u)
#define UB_AM_DESC 4u                        /* version 2: a 56-byte track description after the path */
static inline unsigned ub_am_bytes(const uint8_t *r) {
 return UB_AM_ROW+ub_bus_get16(r+126)+((r[125]&UB_AM_DESC)?56:0);
}
enum { UB_AM_PICK = 1, UB_AM_OFF, UB_AM_FORGET, UB_AM_AUTO = 1, UB_AM_MULTI = 2 };   /* kinds; row flags */
struct ub_am {
 struct ub_store_domain domain;
 struct ub_ledger ledger;
 struct ub_ledger_unit unit;
 struct { struct ub_ai_scope h; uint8_t kind, row[UB_AM_MAX]; } edit[32];
 unsigned count, frozen;
 uint32_t mark, media, length;               /* media: the view's generation */
 struct ub_ai_scope credit;                  /* the newest frozen edit's scope */
 uint8_t valid, lost, base[65536], work[16 * UB_AM_MAX];   /* lost: an Off this boot not recorded */
};
void ub_am_init(struct ub_am *m);
/* t's choice as a row; sync is its companion's digest, zero for a verified absence. The track's
 * description comes from t's list, else known (a 56-byte row with the same token, or NULL). */
unsigned ub_am_row(uint8_t *row, const struct ub_ai_topic *t, const uint8_t sync[32], uint64_t token, uint8_t flags,
                   const uint8_t *known);
int ub_am_stage(struct ub_am *m, uint8_t kind, const struct ub_ai_scope *h, const uint8_t *row);   /* 0: no room */
int ub_am_event(struct ub_am *m, const struct ub_store_event *ev, const struct ub_ai_scope *current);   /* 1: credited */
/* From a verified view of h's medium with every pending edit: the automatic row of h's disc and
 * edition (like NULL; any_track: its newest row), else like's file and track (any_track: a single
 * track of that file). */
const uint8_t *ub_am_find(struct ub_am *m, const struct ub_ai_scope *h, const uint8_t *like, int any_track);
/* ub_am_find of like that also states, when nothing matches, whether rows of like's path exist only for
 * another version of the file or its companion: the remembered settings were reset. */
const uint8_t *ub_am_restore(struct ub_am *m, const struct ub_ai_scope *h, const uint8_t *like, int any_track, uint8_t *reset);
/* The viewer's remembered Ignore of like's companion: a row of like's file (path, size, head digest) and the same
 * companion digest, any of its tracks, holding the ignore bit (4 of byte 120). */
int ub_am_ignored(struct ub_am *m, const struct ub_ai_scope *h, const uint8_t *like);
#endif
