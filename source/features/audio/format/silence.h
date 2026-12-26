/* A reserve carries silence on the same grid as its admitted file. */
#ifndef UB_AUDIO_FORMAT_SILENCE_H
#define UB_AUDIO_FORMAT_SILENCE_H
#include "features/audio/format/frame.h"
#define UB_AUD_DESC_MAX 1024u
#define UB_AUD_LPCM_CODING 0x80u
enum { UB_AUD_GEN_NONE, UB_AUD_GEN_LPCM, UB_AUD_GEN_AC3, UB_AUD_GEN_EAC3, UB_AUD_GEN_DTS = 5, UB_AUD_GEN_XLL, UB_AUD_GEN_THD };
static inline unsigned ub_thd_minor(unsigned sub) { return 4+6*sub; }
struct ub_aud_desc {
 uint8_t coding;
 uint8_t gen;
 uint16_t len;
 uint8_t d[UB_AUD_DESC_MAX];
};

static inline unsigned ub_thd_rate(const struct ub_aud_desc *d) { return ((d->d[18]&127)<<8)|d->d[19]; }

struct ub_aud_sil {
 uint32_t dur, len;
 uint8_t repeat;
 uint32_t span;
};

void ub_dd_pin(struct ub_aud_desc *d,const struct ub_aud_desc *initial);
/* 0 and *s when ref's generator exists and ref is a well-formed description for it, else -1. */
int ub_aud_silence_shape(const struct ub_aud_desc *ref, struct ub_aud_sil *s);
/* Timed silence on the plan's sample grid, starting with a major. */
int ub_thd_silence(const struct ub_aud_desc *ref, struct ub_thd_grid time, uint8_t *out, uint32_t len);
/* Repeat generators only. AU i into out (cap bytes): 0 and *len, or -1 (missing timing or too small). */
int ub_aud_silence_au(const struct ub_aud_desc *ref, uint32_t i, uint8_t *out, uint32_t cap, uint32_t *len);
int ub_aud_silence_ref(uint8_t gen, const struct ub_aud_struct *s, const uint8_t *au, uint32_t len, struct ub_aud_desc *d);
/* The description of a BD LPCM header (generator LPCM). */
void ub_aud_lpcm_desc(const uint8_t hdr[4], struct ub_aud_desc *d);
/* What an unbound reserve answers and carries: LPCM 2.0, 48 kHz, 16 bit (5 ms AUs of 960 bytes). */
extern const uint8_t ub_aud_lpcm_default[4];
#endif
