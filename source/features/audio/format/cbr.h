/* Fixed-duration AUs (DTS core, MA, TrueHD, AC-3, E-AC-3, WAV and Wave64) on the virtual clip timeline. */
#ifndef UB_AUDIO_FORMAT_CBR_H
#define UB_AUDIO_FORMAT_CBR_H
#include <stdint.h>
#include "features/audio/clip/ts.h"
#include "features/audio/format/frame.h"
#include "features/audio/format/qual.h"

enum { UB_AUD_F_AC3 = 1, UB_AUD_F_DTS = 2, UB_AUD_F_EAC3 = 3, UB_AUD_F_LPCM = 4, UB_AUD_F_XG = 5, UB_AUD_F_THD = 6 };
enum { UB_AUD_CBR_OK, UB_AUD_CBR_UNKNOWN, UB_AUD_CBR_UNSUPPORTED, UB_AUD_CBR_SHORT=4 };
struct ub_wav_pcm;
struct ub_aud_cbr;
int ub_aud_lpcm_fmt(const struct ub_wav_pcm *,struct ub_aud_cbr *);
/* lpcm.c: 1 when apl_bdv plays this WAV/W64 variant as native LPCM (ub_aud_lpcm_fmt and its qualified tuple) */
int ub_aud_lpcm_native(const struct ub_wav_pcm *);
/* lpcm.c: 1 when head (the file's first n bytes of size) is a WAV/W64 the walk reads and the decoder plays: the native
 * rule refuses it, or it has more than two channels, which a stereo TV needs folded */
int ub_aud_wav_decoded(const uint8_t *head, uint32_t n, uint64_t size);
#define UB_AUD_PROBE_BYTES 65536u      /* the probe reads at most the file's first 64 KiB */

struct ub_aud_cbr {
 uint8_t kind;                  /* UB_AUD_F_* */
 uint8_t coding, presentation, fs;   /* BD stream_coding_type, audio_presentation_type, sampling_frequency */
 struct ub_clip_stream st;
 uint8_t channels, sample_bytes;     /* LPCM; channels also DTS-HD's */
 uint8_t order[8];              /* LPCM: BD channel p is the file's channel order[p] */
 uint32_t au_bytes, au_ticks; /* first AU size for a variable-length file */
 uint64_t data_off, count;      /* the first AU's offset; whole AUs in the file */
 struct ub_aud_struct structure;     /* the first AU's (LPCM: its header), which every AU must state */
};

/* head: the file's first n bytes (n = min(size, UB_AUD_PROBE_BYTES)); size: the file's length. 0 and *c,
 * or a UB_AUD_CBR_* reason. Coded streams bind AU zero, then use the index. */
int ub_aud_cbr_probe(const uint8_t *head, uint32_t n, uint64_t size, struct ub_aud_cbr *c);
/* The file offset of AU i (i < count). */
uint64_t ub_aud_cbr_off(const struct ub_aud_cbr *c, uint64_t i);
/* The AUs whose start t (file time, 90 kHz) lies in [lo, hi), in order, with their offsets; data left 0.
 * The count, or -1 when more than cap. */
int ub_aud_cbr_aus(const struct ub_aud_cbr *c, int64_t lo, int64_t hi, struct ub_clip_au *au, uint64_t *off, uint32_t cap);
/* Whether a track may continue with a frame of this layout. */
int ub_aud_goes_on(const struct ub_aud_cbr *c,const struct ub_aud_struct *key);
/* LPCM is reordered in place. Coded frames are validated without changing their bytes. */
int ub_aud_coded(const struct ub_aud_cbr *c,const uint8_t *au,unsigned len);
int ub_aud_cbr_prepare(const struct ub_aud_cbr *c, uint8_t *au);
void ub_aud_cbr_tuple(const struct ub_aud_cbr *c, struct ub_aud_tuple *t);
/* How many channels the first AU states, LFE included. */
unsigned ub_aud_channels(const struct ub_aud_cbr *c);
#endif
