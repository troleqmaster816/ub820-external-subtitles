/* Identity preimages are ordered, length counted and independent of native alignment. */
#include "features/audio/model/iface.h"
#include "platform/os/sha256.h"

static int unhex(struct ub_ai_bytes b, uint8_t *out) {
 if (!b.p || !out) return 0;
 for (size_t i = 0; i < b.n; i++) {
  unsigned c = b.p[i], v;
  if (c >= '0' && c <= '9') v = c - '0';
  else if ((c | 32) >= 'a' && (c | 32) <= 'f') v = (c | 32) - 'a' + 10;
  else return 0;
  if (i & 1) out[i/2] |= v;
  else out[i/2] = (uint8_t)(v << 4);
 }
 return 1;
}

int ub_ai_disc(struct ub_ai_bytes b, uint8_t out[16]) {
 return b.n == 32 && unhex(b, out);
}

static int finish(struct ub_sha256 *s, uint8_t *out, unsigned n) {
 char hex[65];
 ub_sha256_end(s, hex);
 return unhex((struct ub_ai_bytes){(uint8_t *)hex, 2*n}, out);
}

int ub_ai_edition(const struct ub_ai_clip *order, size_t count, uint8_t out[16]) {
 struct ub_sha256 s;
 uint8_t buf[9];
 if (!count || count > UINT16_MAX || !order) return 0;
 ub_sha256_init(&s);
 ub_sha256_feed(&s, "AE01", 4);
 ub_bus_put16(buf, (uint16_t)count);
 ub_sha256_feed(&s, buf, 2);
 for (size_t i = 0; i < count; i++) {
  const struct ub_ai_clip *c = order+i;
  if (c->in >= c->out || (c->cc != 1 && c->cc != 5 && c->cc != 6 && (i || c->cc))) return 0;
  for (unsigned j = 0; j < 5; j++) if (c->name[j] < '0' || c->name[j] > '9') return 0;
  ub_sha256_feed(&s, c->name, 5);
  ub_bus_put32(buf, c->in);
  ub_bus_put32(buf+4, c->out);
  buf[8] = c->cc;
  ub_sha256_feed(&s, buf, 9);
 }
 return finish(&s, out, 16);
}
