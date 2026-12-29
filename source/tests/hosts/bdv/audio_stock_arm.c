/* The state of Helper's audio side for tests/features/audio/clip_stock_test.py (Sound), which links this with the payload's own audio.c and
 * audio_hooks.c for ARM and runs them inside stock apl_bdv under Unicorn. Nothing of the hooks is repeated here. */
#include "hosts/bdv/audio.h"

volatile uint32_t *ub_precision_pce_state;
struct ub_bdv_audio *ub_bdv_audio(void);
static uint64_t now(void) { return 1000; }
static const struct ub_aud_stock clock_only = {.now_ms = now};

/* A playlist of ours is loaded: the disc's n_d tracks, then two of ours, both TrueHD as Original. No start call has come yet.
 * ready: the feature is on. */
void stock_sound(uint32_t n_d, int ready) {
 static struct ub_aud_plan thd[UB_CLIP_RESERVES];
 struct ub_bdv_audio *a = ub_bdv_audio();
 for (unsigned r = 0; r < UB_CLIP_RESERVES; r++) {
  thd[r].coding = 0x83; thd[r].presentation = 6; thd[r].fs = 1;
  a->bind[r].plan = &thd[r];
 }
 a->stock = &clock_only;
 a->cur = 0;
 a->load[0].state = UB_AUD_LOAD_LIVE;
 a->load[0].n_d = n_d;
 a->starting_slot = a->last_start_index = a->pending_target = a->wedge.idx = UB_AUD_NONE;
 a->ready = ready;
}

/* The test hands in the playlist's bytes, as the IFO hook does on the player.
 * From there on, clearing the last playlist's output included, the payload's own code runs. */
uint32_t stock_playlist(uint32_t pl, const uint8_t *bytes, uint32_t size) {
 static struct ub_aud_seg seg[4*UB_CLIP_PI_MAX];
 struct ub_bdv_audio *a = ub_bdv_audio();
 struct ub_clip_mpls m;
 struct ub_clip_geom g[UB_CLIP_PI_MAX];
 if (a->n_loads >= 4 || ub_clip_mpls_parse(bytes,size,&m) || ub_clip_mpls_geoms(&m,g)) return UB_AUD_NONE;
 a->segs = seg;
 a->disc_known = 1;
 return ub_aud_load_commit(a,&m,g,ub_aud_names_find(a,2*m.n_pi),7,pl);
}
void stock_permit(uint32_t from, uint32_t to) {
 struct ub_bdv_audio *a = ub_bdv_audio();
 a->host.call = to ? (uint64_t)a->cur_epoch<<32 | from<<8 | to : 0;
}

void stock_coding(uint32_t coding) {
 ub_bdv_audio()->bind[0].plan->coding = coding;
}
