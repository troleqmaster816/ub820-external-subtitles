/* Track distinct damaged access units (AUs) by file time, even across seeks.
 * No division and no library call, so the payload links it as it is. */
#include "features/audio/model/iface.h"

int ub_ai_damage_charge(struct ub_ai_damage *d, int64_t time) {
 unsigned i, n = d->count;
 int64_t *a = d->time;
 for (i = 0; i < n; i++) if (a[i] == time) return 1;   /* a repeated read or reopen can find the same AU */
 /* a free slot, else the place of the kept time farthest from this one; then into file-time order */
 i = n < UB_AI_DAMAGE_KEEP ? d->count++ : time - a[0] > a[n-1] - time ? 0 : n-1;
 while (i && a[i-1] > time) { a[i] = a[i-1]; i--; }
 while (i+1 < d->count && a[i+1] < time) { a[i] = a[i+1]; i++; }
 a[i] = time;
 for (i = UB_AI_DAMAGE_MAX; i < d->count; i++) if (a[i] - a[i-UB_AI_DAMAGE_MAX] < UB_AI_DAMAGE_SPAN90) return 0;
 return 1;
}
