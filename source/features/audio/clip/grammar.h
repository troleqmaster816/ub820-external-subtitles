/* One grammar for the BD-ROM navigation files Helper reads and writes (MPLS, CLPI): every field is
 * one call that reads it into, or writes it from, the same variable, so the parser and the composer
 * of a structure are the same function (big-endian, as the files are).
 *
 * Errors are sticky: the first out-of-bounds access, length overflow or bad nesting sets bad, every
 * later call does nothing and reads give zero. A caller checks bad once at the end; a structure is
 * never used from a cursor that went bad (fail closed). */
#ifndef UB_AUDIO_CLIP_GRAMMAR_H
#define UB_AUDIO_CLIP_GRAMMAR_H
#include <stdint.h>

struct ub_gr {
 uint8_t *b;
 uint32_t lim;      /* end of the innermost open structure (read) or of the buffer (write) */
 uint32_t at;
 uint8_t wr, bad;
};

/* A length-prefixed structure: its length field's width (1, 2 or 4 bytes), where its body starts,
 * its length (read) and the enclosing limit to restore at close. */
struct ub_gr_len { uint32_t body, len, outer; uint8_t width; };

void ub_gr_read(struct ub_gr *g, const uint8_t *b, uint32_t n);
void ub_gr_write(struct ub_gr *g, uint8_t *b, uint32_t cap);
void ub_gr_u8(struct ub_gr *g, uint8_t *v);
void ub_gr_u16(struct ub_gr *g, uint16_t *v);
void ub_gr_u32(struct ub_gr *g, uint32_t *v);
/* len bytes into or from v */
void ub_gr_raw(struct ub_gr *g, uint8_t *v, uint32_t len);
/* reserved bytes: skipped when reading, zeros when writing */
void ub_gr_zero(struct ub_gr *g, uint32_t len);
/* Reading: the length field, then the body is the new limit (a body past the outer limit is bad).
 * Writing: a placeholder, patched by ub_gr_close. */
void ub_gr_open(struct ub_gr *g, uint8_t width, struct ub_gr_len *s);
/* Reading: the body must not have been overrun; the cursor moves to the body's end (fields a newer
 * version appends are skipped, as stock's accessors skip them). Writing: the length is patched; a
 * body too long for the width is bad. */
void ub_gr_close(struct ub_gr *g, struct ub_gr_len *s);
/* Move the cursor to an absolute offset inside the current limit (reading) or the buffer (writing). */
void ub_gr_seek(struct ub_gr *g, uint32_t at);
#endif
