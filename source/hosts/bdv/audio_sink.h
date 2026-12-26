/* External audio in apl_bdv: can the player's outputs take a Dolby track as it is? Asked on the io worker only, from
 * what the player itself states (stock 1.82 and 1.85, the same addresses in both unless two are given). */
#ifndef UB_HOSTS_BDV_AUDIO_SINK_H
#define UB_HOSTS_BDV_AUDIO_SINK_H
#include "hosts/bdv/audio.h"

enum { UB_SINK_UNKNOWN, UB_SINK_NONE, UB_SINK_VALID };
/* The last answer about the HDMI sink. A valid table stays until the next valid one: a TV leaves for about a second when
 * the player changes to 24p, and an error or a disconnect says nothing about what it takes. */
struct ub_aud_sink {
 uint32_t word, ddp, truehd;   /* the table's capability word and the sample rates it lists for DD+ and TrueHD */
 uint8_t state;
 uint8_t ports;                /* 1: a sink on one port, 2: on both, 0: not known; from the same answer as the table */
};
void ub_aud_sink_ask(struct ub_aud_sink *s);
/* How PCM should leave for them. The player itself plays every PCM and every track it decodes at Dolby's own level, and
 * folds 5.1 for a TV; a TV that decodes the original itself is louder.
 * UB_FORM_STEREO: HDMI takes AC-3 but only two PCM channels. UB_FORM_TV: and no TrueHD, which only passes through a TV. */
enum { UB_FORM_STEREO = 1, UB_FORM_TV = 2 };
unsigned ub_aud_sink_form(const struct ub_aud_sink *s);
/* 1: the outputs take coding (0x83 TrueHD, 0x84 DD+ without an AC-3 core) at BD rate code fs in its original form, or
 * the player decodes it for them itself. *why: the fact that decided. */
int ub_aud_sink_takes(const struct ub_aud_sink *s, const struct ub_aud_stock *stock, unsigned coding, unsigned fs, const char **why);
#endif
