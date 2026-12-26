/* Shared audio values. Byte spans borrow their backing storage. No value is a wire overlay. */
#ifndef UB_AUDIO_MODEL_IFACE_H
#define UB_AUDIO_MODEL_IFACE_H
#include <stddef.h>
#include <stdint.h>

#include "platform/bus/audio.h"
struct ub_ai_bytes { const uint8_t *p; size_t n; };
struct ub_ai_clip { uint8_t name[5]; uint32_t in, out; uint8_t cc; };
int ub_ai_disc(struct ub_ai_bytes hex, uint8_t out[16]);
int ub_ai_edition(const struct ub_ai_clip *order, size_t count, uint8_t out[16]);
/* Keep up to UB_AI_DAMAGE_KEEP distinct damaged AU times per plan in file order. More than
 * UB_AI_DAMAGE_MAX entries in less than a minute of file time fail the plan. Check consecutive
 * groups of UB_AI_DAMAGE_MAX + 1 entries after each insertion, regardless of seek direction. */
enum { UB_AI_DAMAGE_KEEP = 16, UB_AI_DAMAGE_MAX = 8 };
#define UB_AI_DAMAGE_SPAN90 5400000ll   /* 60 s at 90 kHz */
struct ub_ai_damage { unsigned count; int64_t time[UB_AI_DAMAGE_KEEP]; };
/* Add one damaged AU at file time t (a time already kept changes nothing); the farthest kept time goes when full.
 * 0 when the history now breaks the limit. The reader charges its own plan under its lock. */
int ub_ai_damage_charge(struct ub_ai_damage *d, int64_t time);
#endif
