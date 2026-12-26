/* Qualified layouts and matching silence generators. */
#ifndef UB_AUDIO_FORMAT_QUAL_H
#define UB_AUDIO_FORMAT_QUAL_H
#include <stdint.h>
#include "features/audio/clip/ts.h"
#include "features/audio/format/frame.h"
#include "features/audio/format/silence.h"

struct ub_aud_tuple {
 uint8_t coding;                      /* BD stream_coding_type */
 uint8_t sid, ext, ext2;              /* the PES layout */
 uint8_t fs;                          /* BD sampling_frequency (1 48 kHz, 4 96 kHz, 5 192 kHz) */
 uint8_t presentation;                /* BD audio_presentation_type (1 mono, 3 stereo, 6 multi-channel) */
 uint8_t bits;                        /* LPCM bits per sample; 0 for the coded formats */
 struct ub_aud_struct structure;
};

struct ub_aud_qual {
 struct ub_aud_tuple t;
 uint8_t gen;                         /* UB_AUD_GEN_*: the silence generator of exactly this tuple (silence.h) */
};

/* The tuple of a stream: its layout from st, the rest from the arguments. */
void ub_aud_tuple_make(struct ub_aud_tuple *t, uint8_t coding, const struct ub_clip_stream *st, uint8_t fs,
                       uint8_t presentation, uint8_t bits, const struct ub_aud_struct *structure);
/* 1 when a and b are the same tuple (every field and the structure). */
int ub_aud_tuple_same(const struct ub_aud_tuple *a, const struct ub_aud_tuple *b);
/* Only gen is returned for a parsed coding. PCM and extra rows carry exact tuples. */
const struct ub_aud_qual *ub_aud_qual_find(const struct ub_aud_tuple *t, const struct ub_aud_qual *extra);
/* The fixed PCM table (for its tests): *n entries before the end entry (coding 0). */
const struct ub_aud_qual *ub_aud_qual_table(uint32_t *n);
#endif
