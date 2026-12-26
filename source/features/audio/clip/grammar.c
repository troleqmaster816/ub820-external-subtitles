/* The navigation-file grammar's cursor (grammar.h). */
#include "features/audio/clip/grammar.h"
#include <string.h>

void ub_gr_read(struct ub_gr *g, const uint8_t *b, uint32_t n) {
 g->b = (uint8_t *)(uintptr_t)b;   /* never written: wr == 0 */
 g->lim = n; g->at = 0; g->wr = 0; g->bad = 0;
}

void ub_gr_write(struct ub_gr *g, uint8_t *b, uint32_t cap) {
 g->b = b; g->lim = cap; g->at = 0; g->wr = 1; g->bad = 0;
}

/* the next n bytes, or 0 (and bad) when they are not all inside the limit */
static uint8_t *take(struct ub_gr *g, uint32_t n) {
 uint8_t *p;
 if (g->bad || n > g->lim - g->at) { g->bad = 1; return 0; }
 p = g->b + g->at;
 g->at += n;
 return p;
}

static void field(struct ub_gr *g, uint32_t *v, uint32_t n) {
 uint8_t *p = take(g, n);
 uint32_t i, x = 0;
 if (!p) { if (!g->wr) *v = 0; return; }
 if (g->wr) { for (i = 0; i < n; i++) p[i] = (uint8_t)(*v >> (8u * (n - 1u - i))); return; }
 for (i = 0; i < n; i++) x = x << 8 | p[i];
 *v = x;
}

void ub_gr_u8(struct ub_gr *g, uint8_t *v) { uint32_t x = *v; field(g, &x, 1); *v = (uint8_t)x; }
void ub_gr_u16(struct ub_gr *g, uint16_t *v) { uint32_t x = *v; field(g, &x, 2); *v = (uint16_t)x; }
void ub_gr_u32(struct ub_gr *g, uint32_t *v) { field(g, v, 4); }

void ub_gr_raw(struct ub_gr *g, uint8_t *v, uint32_t len) {
 uint8_t *p = take(g, len);
 if (!p) { if (!g->wr) memset(v, 0, len); return; }
 if (g->wr) memcpy(p, v, len); else memcpy(v, p, len);
}

void ub_gr_zero(struct ub_gr *g, uint32_t len) {
 uint8_t *p = take(g, len);
 if (p && g->wr) memset(p, 0, len);
}

void ub_gr_open(struct ub_gr *g, uint8_t width, struct ub_gr_len *s) {
 uint32_t len = 0;
 s->width = width;
 s->outer = g->lim;
 field(g, &len, width);   /* writing: a zero placeholder */
 s->body = g->at;
 s->len = len;
 if (!g->wr && !g->bad) {
  if (len > g->lim - g->at) g->bad = 1;
  else g->lim = g->at + len;
 }
}

void ub_gr_close(struct ub_gr *g, struct ub_gr_len *s) {
 if (g->bad) return;
 if (g->wr) {
  uint32_t len = g->at - s->body, save = g->at;
  if (s->width < 4 && len >> (8u * s->width)) { g->bad = 1; return; }
  g->at = s->body - s->width;
  field(g, &len, s->width);
  g->at = save;
  return;
 }
 if (g->at > s->body + s->len) { g->bad = 1; return; }
 g->at = s->body + s->len;
 g->lim = s->outer;
}

void ub_gr_seek(struct ub_gr *g, uint32_t at) {
 if (g->bad) return;
 if (at > g->lim) { g->bad = 1; return; }
 g->at = at;
}
