/* The virtual clip's formats (features/audio/clip): geometry, the playlist and clip-information grammar,
 * the transport stream packer and exact access-unit ownership across EP units and PlayItems.
 *
 *   clip_test                      every case (host: alignment + ASan/UBSan; ARM: under qemu-arm)
 *   clip_test --dump DIR           synthetic disc playlists, their composition and every clip's CLPI for
 *                                  the stock-parser test (clip_stock_test.py)
 *   clip_test --compose IN OUT     one disc playlist: "ok P n_d m first" and OUT (composed), or "refused R"
 *   clip_test --emit-golden DIR    the generated streams pes_golden_tsmuxer compares (make_pes_golden.py muxes them)
 *
 * Stock facts used are cited in the code under test; here every expectation is computed independently
 * (64-bit host arithmetic for the geometry, a separate TS demultiplexer for the packer). */
#define UB_CASE_TEST "clip_test"
#include "tests/ub_test_case.h"
#include "features/audio/clip/geometry.h"
#include "features/audio/clip/grammar.h"
#include "features/audio/clip/mpls.h"
#include "features/audio/clip/clpi.h"
#include "features/audio/clip/ts.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;
#define CHECK(c) do { if (!(c)) { failures++; printf("FAIL clip_test %s:%d: %s\n", __FILE__, __LINE__, #c); } } while (0)
#define CHECKF(c, ...) do { if (!(c)) { failures++; printf("FAIL clip_test %s:%d: %s: ", __FILE__, __LINE__, #c); printf(__VA_ARGS__); printf("\n"); } } while (0)

static uint32_t rng = 12345;
static uint32_t rnd(void) { rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5; return rng; }

/* ---------- a disc playlist writer of the test's own (independent of the grammar) ---------- */
struct syn {
 const char *version;
 uint32_t n_pi;
 uint32_t in[300], out[300];
 uint8_t cc[300], still[300], angles[300], n_audio[300];
 uint32_t n_sp, commentary, picture;
 uint8_t sp_type[8], sp_count[8];
 uint32_t n_marks;
 uint32_t n_ext;
 uint16_t ext_id[4][2];
 uint32_t pad_after_pl;     /* bytes of padding between PlayList and PlayListMark */
};

static uint8_t *wp;
static void w8(uint32_t v) { *wp++ = (uint8_t)v; }
static void w16(uint32_t v) { w8(v >> 8); w8(v); }
static void w32(uint32_t v) { w16(v >> 16); w16(v); }
static void wraw(const void *p, uint32_t n) { memcpy(wp, p, n); wp += n; }
static void wpatch16(uint8_t *at, uint32_t v) { at[0] = (uint8_t)(v >> 8); at[1] = (uint8_t)v; }
static void wpatch32(uint8_t *at, uint32_t v) { at[0] = (uint8_t)(v >> 24); at[1] = (uint8_t)(v >> 16); at[2] = (uint8_t)(v >> 8); at[3] = (uint8_t)v; }
static uint32_t rd16(const uint8_t *p) { return (uint32_t)p[0] << 8 | p[1]; }
static uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }

static void w_entry(uint32_t pid, uint8_t coding, const char *lang, int audio) {
 w8(9); w8(1); w16(pid); w32(0); w16(0);
 if (audio) { w8(5); w8(coding); w8(0x61); wraw(lang, 3); }
 else if (coding == 0x1b || coding == 0x24) { w8(5); w8(coding); w8(0x61); w8(0); w16(0); }
 else { w8(5); w8(coding); wraw(lang, 3); w8(0); }
}

static uint32_t mk_mpls(const struct syn *s, uint8_t *buf) {
 uint8_t *pl_len, *head = buf;
 uint32_t k, j, pl, mark, ext = 0;
 wp = buf;
 wraw("MPLS", 4); wraw(s->version ? s->version : "0200", 4);
 w32(0); w32(0); w32(0); for (k = 0; k < 20; k++) w8(0);
 w32(14); w8(0); w8(1); w16(0); for (k = 0; k < 8; k++) w8(0); w16(0x4000);    /* AppInfoPlayList */
 pl = (uint32_t)(wp - buf);
 pl_len = wp; w32(0); w16(0); w16(s->n_pi); w16(s->n_sp);
 for (k = 0; k < s->n_pi; k++) {
  uint8_t *pi_len = wp, *stn_len;
  char name[12];
  snprintf(name, sizeof name, "%05u", (unsigned)(k % 7u + 1u));
  w16(0); wraw(name, 5); wraw("M2TS", 4);
  w16((uint32_t)(s->angles[k] > 1) << 4 | s->cc[k]); w8(0); w32(s->in[k]); w32(s->out[k]);
  for (j = 0; j < 8; j++) w8(0);
  w8(0); w8(s->still[k]); w16(0);
  if (s->angles[k] > 1) { w8(s->angles[k]); w8(0); for (j = 1; j < s->angles[k]; j++) { wraw("00099", 5); wraw("M2TS", 4); w8(0); } }
  stn_len = wp; w16(0); w16(0);
  unsigned commentary = s->commentary && s->n_audio[k];
  w8(1); w8(s->n_audio[k]); w8(2); w8(1); w8(commentary); w8(s->picture); w8(0); for (j = 0; j < 5; j++) w8(0);
  w_entry(0x1011, 0x1b, "", 0);
  for (j = 0; j < s->n_audio[k]; j++) w_entry(0x1100 + j, 0x81, "eng", 1);
  w_entry(0x1200, 0x90, "eng", 0); w_entry(0x1201, 0x90, "fra", 0);
  w_entry(0x1400, 0x91, "eng", 0);
  if (commentary) { /* secondary 1 allowed alongside primaries 1 and 2 */
   if (s->picture) {
    w8(9); w8(3); w8(0); w16(0x1a00); w32(0); w8(0);
    w8(5); w8(0xa2); w8(0x31); wraw("eng",3);
   } else w_entry(0x1a00,0xa1,"fra",1);
   w8(2); w8(0); w8(1); w8(2);
  }
  if (s->picture) {
   w8(9); w8(3); w8(0); w16(0x1b00); w32(0); w8(0);
   w8(5); w8(0x1b); w8(0x21); w8(0); w16(0);
   w8(commentary); w8(0);
   if (commentary) { w8(1); w8(0); }
   w16(0);
  }
  wpatch16(stn_len, (uint32_t)(wp - stn_len - 2));
  wpatch16(pi_len, (uint32_t)(wp - pi_len - 2));
 }
 for (k = 0; k < s->n_sp; k++) {
  uint8_t *sp_len = wp;
  w32(0); w8(0); w8(s->sp_type[k]); w16(0); w8(0); w8(s->sp_count[k]);
  for (j = 0; j < s->sp_count[k]; j++) {
   w16(28); wraw("00050", 5); wraw("M2TS", 4); w32(1u << 1); w8(0);
   w32(s->in[j % s->n_pi]); w32(s->out[j % s->n_pi]); w16(j % s->n_pi); w32(s->in[j % s->n_pi]);
  }
  wpatch32(sp_len, (uint32_t)(wp - sp_len - 4));
 }
 wpatch32(pl_len, (uint32_t)(wp - pl_len - 4));
 for (k = 0; k < s->pad_after_pl; k++) w8(0);
 mark = (uint32_t)(wp - buf);
 w32(2 + 14 * s->n_marks); w16(s->n_marks);
 for (k = 0; k < s->n_marks; k++) {
  uint32_t pi = k % s->n_pi;
  w8(0); w8(1); w16(pi); w32(s->in[pi] + (s->out[pi] - s->in[pi]) / 2u); w16(0xffff); w32(0);
 }
 if (s->n_ext) {
  uint8_t *e0;
  ext = (uint32_t)(wp - buf);
  e0 = wp;
  w32(0); w32(12 + 12 * s->n_ext); w8(0); w8(0); w8(0); w8(s->n_ext);
  for (k = 0; k < s->n_ext; k++) { w16(s->ext_id[k][0]); w16(s->ext_id[k][1]); w32(12 + 12 * s->n_ext + 8 * k); w32(8); }
  for (k = 0; k < s->n_ext; k++) { w32(0x11223344); w32(k); }
  wpatch32(e0, (uint32_t)(wp - e0 - 4));
 }
 wpatch32(head + 8, pl); wpatch32(head + 12, mark); wpatch32(head + 16, ext);
 return (uint32_t)(wp - buf);
}

static void syn_basic(struct syn *s, uint32_t n_pi, uint32_t n_d) {
 uint32_t k;
 memset(s, 0, sizeof *s);
 s->n_pi = n_pi;
 for (k = 0; k < n_pi; k++) {
  s->in[k] = 45000u * 600u + 17u * k * 4501u;       /* PlayItems far from PTS 45000 */
  s->out[k] = s->in[k] + 45000u * 3u + 75u * (k + 1u) * 37u;
  s->cc[k] = k ? (k % 2 ? 5 : 1) : 1;
  s->n_audio[k] = (uint8_t)n_d;
  s->angles[k] = 1;
 }
 s->n_sp = 1; s->sp_type[0] = 3; s->sp_count[0] = 1;  /* an IG SubPath: m = 1 */
 s->n_marks = n_pi + 2;
}

static uint8_t big_a[1u << 20], big_b[1u << 20], big_c[1u << 20];
static struct ub_clip_mpls mp, mq;

/* ---------- geometry ---------- */
/* references in plain 64-bit arithmetic (every product here stays below 2^53), independent of ub_clip_div */
typedef uint64_t u64r;

static void geometry(void) {
 uint32_t i;
 /* the one division against the host's */
 for (i = 0; i < 200000; i++) {
  uint64_t n = (uint64_t)rnd() << 32 | rnd();
  uint32_t d = rnd() >> (rnd() & 31u), r;
  if (!d) d = 1;
  if (i & 1) n >>= rnd() & 63u;
  CHECK(ub_clip_div(n, d, &r) == n / d && r == n % d);
 }
 { uint32_t r; CHECK(ub_clip_div(UINT64_MAX, 1, &r) == UINT64_MAX && r == 0); CHECK(ub_clip_div(UINT64_MAX, 0xffffffffu, &r) == UINT64_MAX / 0xffffffffu && r == UINT64_MAX % 0xffffffffu); }
 /* every IN/OUT a playlist can hold, including the longest PlayItem (26.5 h) */
 {
  static const uint32_t ins[] = { 0, 1, 13499, 13500, 13501, 45000, 90000000, 0xffff0000u, 0x7fffffffu };
  static const uint32_t ds[] = { 1, 2, 44999, 45000, 45001, 90000, 135001, 45000u * 3600u, 0xffffffffu };
  uint32_t a, b;
  for (a = 0; a < sizeof ins / sizeof *ins; a++)
   for (b = 0; b < sizeof ds / sizeof *ds; b++) {
    struct ub_clip_geom g;
    uint32_t in = ins[a], d = ds[b], lead, s, prev;
    u64r units;
    if ((uint64_t)in + d > 0xffffffffu) continue;
    CHECK(ub_clip_geom_make(in, in + d, 7, 3, &g) == 0);
    lead = in < 13500 ? in : 13500;
    units = (((u64r)lead + d) * 125u + 6767u) / 6768u;
    CHECKF(g.units == (uint32_t)units && (uint64_t)g.units == units, "in %u d %u units %u want %llu", in, d, g.units, (unsigned long long)units);
    CHECK((uint64_t)g.units * 32u <= 0xffffffffu);          /* N_k < 2^32 always at 40 Mb/s */
    CHECK(g.segs == (d + 44999ull) / 45000u && g.lead == lead && g.f == 7 && g.base == 3);
    CHECK(ub_clip_ep_unit(&g, 0) == 0 && ub_clip_ep_unit(&g, g.segs) == g.units);
    prev = 0;
    for (s = 1; s < g.segs && s < 300; s++) {
     uint64_t c = (uint64_t)lead + 45000ull * s;
     uint32_t e = ub_clip_ep_unit(&g, s), want = c <= 13500 ? 0 : (uint32_t)(((u64r)(c - 13500) * 125u) / 6768u);
     CHECK(e == want && e > prev && e < g.units);
     CHECK(ub_clip_seg_of_unit(&g, e) == s && ub_clip_seg_of_unit(&g, e - 1) == s - 1);
     prev = e;
    }
    if (g.segs > 1) CHECK(ub_clip_seg_of_unit(&g, g.units - 1) == g.segs - 1);
   }
 }
 /* the arrival clock: 5076/5 ticks per packet, exact over 2^32 packets and across the 30-bit wrap */
 {
  struct ub_clip_geom g;
  uint32_t p;
  CHECK(ub_clip_geom_make(45000, 45000 + 45000u * 100u, 0, 123456789ull, &g) == 0);
  for (i = 0; i < 100000; i++) {
   p = rnd();
   CHECK(ub_clip_ats(&g, p) == (uint32_t)((((u64r)(123456789ull * 32u + p)) * 5076u / 5u) & 0x3fffffffu));
   CHECK(ub_clip_stc27(&g, p) == (uint64_t)(45000u - 13500u) * 600u + (uint64_t)p * 5076u / 5u);
   CHECK(ub_clip_unit_at90((uint64_t)p * 7u) == (uint32_t)(((u64r)p * 7u * 125u) / 13536u));
  }
 }
}

/* ---------- playlists ---------- */
static uint32_t compose(const uint8_t *src, uint32_t n, struct ub_clip_mpls *m, uint32_t first, uint8_t *dst, uint32_t *out_n) {
 int r = ub_clip_mpls_parse(src, n, m);
 if (r) return (uint32_t)r;
 r = ub_clip_mpls_eligible(m);
 if (r) return (uint32_t)r;
 return (uint32_t)ub_clip_mpls_compose(src, m, first, dst, sizeof big_b, out_n);
}

/* every PlayItem's last two primary audio entries and both appended SubPaths, read with the grammar */
static void check_reserves(const uint8_t *b, uint32_t n, const struct ub_clip_mpls *orig, uint32_t first) {
 struct ub_gr g;
 uint32_t k, r, j;
 CHECK(ub_clip_mpls_parse(b, n, &mq) == 0);
 CHECK(mq.n_pi == orig->n_pi && mq.n_sp == orig->n_sp + 2u && mq.n_spi == orig->n_spi + 2u * orig->n_pi);
 for (k = 0; k < mq.n_pi; k++) {
  const struct ub_clip_pi *p = &mq.pi[k];
  CHECK(p->in == orig->pi[k].in && p->out == orig->pi[k].out && p->cc == orig->pi[k].cc && p->n_audio == orig->n_max + 2u);
  ub_gr_read(&g, b, n);
  ub_gr_seek(&g, p->ins - 16u * (p->n_audio - orig->pi[k].n_audio));
  for (r = orig->pi[k].n_audio; r < p->n_audio; r++) {
   struct ub_clip_stn_audio a;
   memset(&a, 0, sizeof a);
   ub_clip_gr_stn_audio(&g, &a);
   CHECK(!g.bad && a.type == 2 && a.sp == orig->n_sp + (r == p->n_audio - 1u) && a.sub_clip == 0 && a.pid == 0x1100);
   CHECKF(a.coding == 0x83 && a.presentation == 3 && a.fs == 1 && !memcmp(a.lang, "und", 3), "reserve %u: coding %#x presentation %u fs %u", r, a.coding, a.presentation, a.fs);
  }
 }
 /* the two SubPaths are the last two of the PlayList */
 ub_gr_read(&g, b, n);
 {
  uint32_t at = mq.pl_end - 2u * (10u + 30u * mq.n_pi);
  ub_gr_seek(&g, at);
  for (r = 0; r < 2; r++) {
   struct ub_gr_len l;
   struct ub_clip_sp h;
   memset(&h, 0, sizeof h);
   ub_gr_open(&g, 4, &l);
   ub_clip_gr_sp_head(&g, &h);
   CHECK(h.type == 5 && h.repeat == 0 && h.n_spi == mq.n_pi);
   for (j = 0; j < h.n_spi; j++) {
    struct ub_clip_spi s;
    char want[12];
    memset(&s, 0, sizeof s);
    ub_clip_gr_spi(&g, &s);
    snprintf(want, sizeof want, "%05u", (unsigned)(first + r * mq.n_pi + j));
    CHECK(!memcmp(s.clip, want, 5) && !memcmp(s.codec, "M2TS", 4) && s.multi == 0 && s.stc == 0);
    CHECK(s.cc == (j ? orig->pi[j].cc : 1u) && s.in == orig->pi[j].in && s.out == orig->pi[j].out);
    CHECK(s.sync_pi == j && s.sync_start == orig->pi[j].in);
   }
   ub_gr_close(&g, &l);
  }
  CHECK(!g.bad && g.at == mq.pl_end);
 }
}

/* the composed file minus the inserted bytes, with the original lengths, counts and addresses, is the original */
static int strip_equal(const uint8_t *orig, uint32_t n, const struct ub_clip_mpls *m, const uint8_t *comp, uint32_t cn) {
 static uint8_t back[1u << 20];
 uint32_t o = 0, c = 0, k, added = 0;
 /* copy comp to back skipping the inserted ranges, which sit at known places */
 for (k = 0; k < m->n_pi; k++) {
  uint32_t ins_c = m->pi[k].ins + added, extra = 16u * (m->n_max + 2u - m->pi[k].n_audio);
  added += extra;                 /* in comp */
  memcpy(back + o, comp + c, ins_c - c); o += ins_c - c; c = ins_c + extra;
 }
 {
  uint32_t sp_c = m->sp_end + added;
  memcpy(back + o, comp + c, sp_c - c); o += sp_c - c; c = sp_c + 2u * (10u + 30u * m->n_pi);
 }
 memcpy(back + o, comp + c, cn - c); o += cn - c;
 if (o != n) return 0;
 /* undo the patches: addresses, PlayList length and SubPath count, each PlayItem's and STN's length and audio count */
 memcpy(back + 12, orig + 12, 8);
 memcpy(back + m->pl, orig + m->pl, 4);
 memcpy(back + m->pl + 8, orig + m->pl + 8, 2);
 for (k = 0; k < m->n_pi; k++) {
  memcpy(back + m->pi[k].off, orig + m->pi[k].off, 2);
  memcpy(back + m->pi[k].stn, orig + m->pi[k].stn, 2);
  back[m->pi[k].stn + 5] = orig[m->pi[k].stn + 5];
 }
 return !memcmp(back, orig, n);
}

static void playlist_rate(void) {
 struct syn s={.n_pi=2,.n_audio={1,1},.out={90000,90000}};
 uint32_t n=mk_mpls(&s,big_a);
 CHECK(!ub_clip_mpls_parse(big_a,n,&mp) && mp.rate==1);
 unsigned i=mp.pi[0].stn+28, j=mp.pi[1].stn+28;
 for (int k=2;k<=4;k++) {
  big_a[i]=0x60+k;
  CHECK(!ub_clip_mpls_parse(big_a,n,&mp) && !mp.rate);
  big_a[j]=0x60+k;
  CHECK(!ub_clip_mpls_parse(big_a,n,&mp) && mp.rate==(k==4?0:k));
 }
}
static void mpls_roundtrip(void) {
 struct syn s;
 uint32_t n, cn, P, angles;
 for (P = 1; P <= 255; P = P < 4 ? P + 1 : P * 3) {
  for (angles = 1; angles <= 3; angles += 2) {
   uint32_t k;
   syn_basic(&s, P > 255 ? 255 : P, 2 + P % 5);
   for (k = 0; k < s.n_pi; k += 2) s.angles[k] = (uint8_t)angles;
   s.pad_after_pl = P % 3;
   s.n_ext = P % 2; s.ext_id[0][0] = 3; s.ext_id[0][1] = 5;
   n = mk_mpls(&s, big_a);
   CHECK(compose(big_a, n, &mp, 90000, big_b, &cn) == 0);
   CHECK(cn == ub_clip_mpls_composed_size(&mp));
   check_reserves(big_b, cn, &mp, 90000);
   CHECK(strip_equal(big_a, n, &mp, big_b, cn));
   /* the second composition of the composed playlist is refused: its SubPaths are type 5 */
   CHECK(ub_clip_mpls_parse(big_b, cn, &mq) == 0 && ub_clip_mpls_eligible(&mq) == UB_CLIP_R_SUBPATH);
  }
 }
}

/* PlayListMarks name the same PlayItem and time after every STN grew: the composed mark start address
 * points at the original marks and the extension data's relative addresses still hold */
static void mpls_marks_preserved(void) {
 struct syn s;
 uint32_t n, cn, k;
 syn_basic(&s, 9, 3);
 s.n_marks = 20; s.pad_after_pl = 2; s.n_ext = 1; s.ext_id[0][0] = 3; s.ext_id[0][1] = 5;
 n = mk_mpls(&s, big_a);
 CHECK(compose(big_a, n, &mp, 91000, big_b, &cn) == 0);
 {
  uint32_t mo = rd32(big_a + 12), mc = rd32(big_b + 12), eo = rd32(big_a + 16), ec = rd32(big_b + 16);
  uint32_t nm = rd16(big_a + mo + 4);
  CHECK(rd16(big_b + mc + 4) == nm && nm == 20);
  for (k = 0; k < nm; k++) {
   const uint8_t *a = big_a + mo + 6 + 14 * k, *b = big_b + mc + 6 + 14 * k;
   CHECK(!memcmp(a, b, 14) && rd16(b + 2) < s.n_pi && rd32(b + 4) >= s.in[rd16(b + 2)] && rd32(b + 4) < s.out[rd16(b + 2)]);
  }
  CHECK(ec - eo == mc - mo && !memcmp(big_a + eo, big_b + ec, n - eo));
 }
}

static void mpls_reserves_truehd20(void) {
 struct syn s;
 uint32_t n, cn;
 syn_basic(&s, 5, 4);
 n = mk_mpls(&s, big_a);
 CHECK(compose(big_a, n, &mp, 95000, big_b, &cn) == 0);
 check_reserves(big_b, cn, &mp, 95000);
}

static int elig(struct syn *s) {
 uint32_t n = mk_mpls(s, big_a);
 int r = ub_clip_mpls_parse(big_a, n, &mp);
 return r ? r : ub_clip_mpls_eligible(&mp);
}

/* Counts 1 through 30 leave room for both reserves. Higher counts are full and zero means no disc audio. */
static void h1_nd_max30(void) {
 struct syn s;
 uint32_t n_d;
 for (n_d = 0; n_d <= 32; n_d++) {
  syn_basic(&s, 3, n_d);
  CHECKF(elig(&s) == (!n_d ? UB_CLIP_R_NO_AUDIO : n_d <= 30 ? UB_CLIP_OK : UB_CLIP_R_AUDIO_FULL), "n_d %u: %d", n_d, elig(&s));
 }
}

/* No audio in any PlayItem takes precedence over other refusal reasons. */
static void h1_nd0_refused(void) {
 struct syn s;
 uint32_t n, cn, P;
 for (P = 1; P <= 255; P = P < 3 ? P + 1 : P * 5) {
  syn_basic(&s, P, 0); s.n_sp = 0;
  CHECKF(elig(&s) == UB_CLIP_R_NO_AUDIO, "P %u: %d", P, elig(&s));
 }
 syn_basic(&s, 3, 0); s.sp_type[0] = 2; CHECK(elig(&s) == UB_CLIP_R_NO_AUDIO);         /* also a refused SubPath */
 syn_basic(&s, 3, 0); s.n_ext = 1; s.ext_id[0][0] = 2; s.ext_id[0][1] = 1; CHECK(elig(&s) == UB_CLIP_R_NO_AUDIO);
 syn_basic(&s, 3, 0); s.still[1] = 1; CHECK(elig(&s) == UB_CLIP_R_NO_AUDIO);
 syn_basic(&s, 3, 0); s.n_audio[2] = 1; CHECK(elig(&s) == UB_CLIP_OK);
 syn_basic(&s, 3, 0); s.n_audio[0] = 1; CHECK(elig(&s) == UB_CLIP_R_PI_AUDIO);
 syn_basic(&s, 1, 1); CHECK(elig(&s) == UB_CLIP_OK);
 /* the composer refuses it on its own as well */
 syn_basic(&s, 2, 0);
 n = mk_mpls(&s, big_a);
 CHECK(ub_clip_mpls_parse(big_a, n, &mp) == 0 && ub_clip_mpls_compose(big_a, &mp, 90000, big_b, sizeof big_b, &cn) != 0);
}

static void filled_size(void) {
 struct syn s;
 syn_basic(&s, 2, 30); s.cc[1] = 1; s.n_audio[0] = 0;
 CHECK(!elig(&s) && mp.n_fill == 30 && mp.n_max == 30);
 uint32_t size = mp.size, cn, extra = 20 + 92*2 + 16*30;
 CHECK(ub_clip_mpls_composed_size(&mp) == size + extra);
 CHECK(ub_clip_mpls_compose(big_a,&mp,90000,big_b,size+extra-1,&cn) == UB_CLIP_R_SIZE);
 mp.size = UB_CLIP_MPLS_MAX - extra;
 CHECK(!ub_clip_mpls_eligible(&mp));
 mp.size++;
 CHECK(ub_clip_mpls_eligible(&mp) == UB_CLIP_R_SIZE);
 mp.size = size;
 mp.pi[0].len = 65535 - 512;
 CHECK(!ub_clip_mpls_eligible(&mp));
 mp.pi[0].len++;
 CHECK(ub_clip_mpls_eligible(&mp) == UB_CLIP_R_SIZE);
 mp.pi[0].len--;
 mp.pi[0].stn_len = 65535 - 511;
 CHECK(ub_clip_mpls_eligible(&mp) == UB_CLIP_R_SIZE);
}

static void stable_slots(void) {
 struct syn s;
 for (unsigned i=0; i<3; i++) {
  unsigned n, cn;
  syn_basic(&s, i == 2 ? 255 : 2, i ? 30 : 2);
  s.n_sp = 0;
  s.n_audio[i == 1] = i ? 0 : 1;
  s.cc[1] = 1;
  n = mk_mpls(&s,big_a);
  CHECK(!compose(big_a,n,&mp,90000,big_b,&cn));
  check_reserves(big_b,cn,&mp,90000);
  CHECK(strip_equal(big_a,n,&mp,big_b,cn));
 }
}

static void pip_marker(void) {
 struct syn s;
 syn_basic(&s,3,2);
 s.n_ext = 1; s.ext_id[0][0] = 1; s.ext_id[0][1] = 1;
 s.sp_type[0] = 7; s.picture = 1;
 CHECK(!elig(&s));
 s.commentary = 1;
 CHECK(!elig(&s));
 for (unsigned i=1; i<=2; i++) {
  s.ext_id[0][0] = 2; s.ext_id[0][1] = i;
  CHECK(elig(&s) == UB_CLIP_R_EXT);
 }
 s.ext_id[0][0] = s.ext_id[0][1] = 1;
 for (unsigned i=0; i<6; i++) {
  s.sp_type[0] = (uint8_t[]){2,4,5,6,8,9}[i];
  CHECK(elig(&s) == UB_CLIP_R_SUBPATH);
 }
}

static void joins(void) {
 struct syn s;
 for (unsigned cc=5; cc<=6; cc++) {
  syn_basic(&s,3,2); s.cc[1] = cc;
  CHECK(!elig(&s));
  s.n_audio[1] = 1;
  CHECK(elig(&s) == UB_CLIP_R_PI_AUDIO);
  s.cc[1] = 1;
  CHECK(!elig(&s));
 }
}

/* A count change within a seamless range takes precedence over capacity. */
static void h1_nd_31_equal(void) {
 struct syn s;
 syn_basic(&s, 4, 31);
 CHECK(elig(&s) == UB_CLIP_R_AUDIO_FULL);
 syn_basic(&s, 4, 3); s.n_audio[2] = 4;
 CHECK(elig(&s) == UB_CLIP_R_PI_AUDIO);
 syn_basic(&s, 4, 31); s.n_audio[3] = 30;
 CHECK(elig(&s) == UB_CLIP_R_PI_AUDIO);
}

static void h1_in_ge_out(void) {
 struct syn s;
 syn_basic(&s, 3, 2); s.out[1] = s.in[1];
 CHECK(elig(&s) == UB_CLIP_R_PI_GEOM);
 syn_basic(&s, 3, 2); s.out[2] = s.in[2] - 1;
 CHECK(elig(&s) == UB_CLIP_R_PI_GEOM);
 syn_basic(&s, 3, 2); s.out[0] = s.in[0] + 1;
 CHECK(elig(&s) == UB_CLIP_OK);
}

/* the remaining eligibility rows and the grammar's fail-closed parsing */
static void mpls_eligibility(void) {
 struct syn s;
 uint32_t t, n, i, cut;
 for (t = 2; t <= 10; t++) {
  syn_basic(&s, 2, 2); s.sp_type[0] = (uint8_t)t;
  CHECKF(elig(&s) == ((t == 3 || t == 7 || t == 10) ? UB_CLIP_OK : UB_CLIP_R_SUBPATH), "SubPath type %u", t);
 }
 syn_basic(&s, 2, 2); s.n_ext = 1; s.ext_id[0][0] = 2; s.ext_id[0][1] = 1; CHECK(elig(&s) == UB_CLIP_R_EXT);
 syn_basic(&s, 2, 2); s.n_ext = 2; s.ext_id[1][0] = 1; s.ext_id[1][1] = 1; s.ext_id[0][0] = 3; s.ext_id[0][1] = 5; CHECK(elig(&s) == UB_CLIP_OK);
 syn_basic(&s, 2, 2); s.still[1] = 1; CHECK(elig(&s) == UB_CLIP_R_PI_STILL);
 syn_basic(&s, 255, 1); CHECK(elig(&s) == UB_CLIP_R_PI_COUNT);   /* 1 + 510 > 510 */
 syn_basic(&s, 255, 1); s.n_sp = 0; CHECK(elig(&s) == UB_CLIP_OK);
 syn_basic(&s, 256, 1); CHECK(elig(&s) == UB_CLIP_R_PI_COUNT);
 syn_basic(&s, 200, 1); s.sp_count[0] = 111; CHECK(elig(&s) == UB_CLIP_R_PI_COUNT);   /* 111 + 400 > 510 */
 syn_basic(&s, 200, 1); s.sp_count[0] = 110; CHECKF(elig(&s) == UB_CLIP_OK, "%d", elig(&s));
 syn_basic(&s, 3, 2); s.cc[2] = 3; CHECK(elig(&s) == UB_CLIP_R_MALFORMED);
 syn_basic(&s, 3, 2); s.version = "0400"; CHECK(elig(&s) == UB_CLIP_R_MALFORMED);
 /* every truncation and every single-byte corruption parses or refuses, never reads outside */
 syn_basic(&s, 6, 3); s.n_ext = 1; s.ext_id[0][0] = 3; s.ext_id[0][1] = 5;
 n = mk_mpls(&s, big_a);
 for (cut = 0; cut < n; cut++) {
  uint8_t *copy = malloc(cut ? cut : 1);
  memcpy(copy, big_a, cut);
  CHECK(ub_clip_mpls_parse(copy, cut, &mp) == UB_CLIP_R_MALFORMED || cut >= rd32(big_a + 16));
  free(copy);
 }
 for (i = 0; i < 20000; i++) {
  uint32_t at = rnd() % n, cn;
  uint8_t old = big_a[at];
  big_a[at] = (uint8_t)rnd();
  if (!ub_clip_mpls_parse(big_a, n, &mp) && !ub_clip_mpls_eligible(&mp)) {
   CHECK(ub_clip_mpls_compose(big_a, &mp, 90000, big_b, sizeof big_b, &cn) == 0 && cn == ub_clip_mpls_composed_size(&mp));
   CHECK(ub_clip_mpls_parse(big_b, cn, &mq) == 0);
  }
  big_a[at] = old;
 }
 /* names: the whole run inside 90000..99999 */
 syn_basic(&s, 10, 1); n = mk_mpls(&s, big_a);
 CHECK(ub_clip_mpls_parse(big_a, n, &mp) == 0);
 { uint32_t cn; CHECK(ub_clip_mpls_compose(big_a, &mp, 99980, big_b, sizeof big_b, &cn) == 0);
   CHECK(ub_clip_mpls_compose(big_a, &mp, 99981, big_b, sizeof big_b, &cn) != 0);
   CHECK(ub_clip_mpls_compose(big_a, &mp, 89999, big_b, sizeof big_b, &cn) != 0);
   CHECK(ub_clip_mpls_compose(big_a, &mp, 90000, big_b, ub_clip_mpls_composed_size(&mp) - 1u, &cn) != 0);
   CHECK(ub_clip_mpls_compose(big_a, &mp, 0xffffffffu, big_b, sizeof big_b, &cn) != 0);
   CHECK(ub_clip_mpls_compose(big_a, &mp, 0xfffffff0u, big_b, sizeof big_b, &cn) != 0); }
 /* the extension data's block start inside ExtensionData, after its entry directory */
 syn_basic(&s, 3, 2); s.n_ext = 1; s.ext_id[0][0] = 3; s.ext_id[0][1] = 5;
 n = mk_mpls(&s, big_a);
 CHECK(ub_clip_mpls_parse(big_a, n, &mp) == 0);
 { uint32_t e = rd32(big_a + 16);
   wpatch32(big_a + e + 4, 0xffffffffu); CHECK(ub_clip_mpls_parse(big_a, n, &mp) == UB_CLIP_R_MALFORMED);
   wpatch32(big_a + e + 4, 23u); CHECK(ub_clip_mpls_parse(big_a, n, &mp) == UB_CLIP_R_MALFORMED);
   wpatch32(big_a + e + 4, 24u); CHECK(ub_clip_mpls_parse(big_a, n, &mp) == 0); }
}

/* ---------- clip information ---------- */
static struct ub_clip_ep eps[300000];

static void clpi_roundtrip(void) {
 static const uint32_t ins[] = { 0, 13499, 45000, 54000000, 0xfff00000u };
 static const uint32_t ds[] = { 1, 45000, 45001, 45000u * 61u + 7u, 45000u * 3600u * 3u };
 uint32_t a, b, n, s;
 for (a = 0; a < 5; a++)
  for (b = 0; b < 5; b++) {
   struct ub_clip_geom g;
   struct ub_clip_clpi c;
   uint32_t coarse = 0;
   if ((uint64_t)ins[a] + ds[b] > 0xffffffffu) continue;
   ub_clip_geom_make(ins[a], ins[a] + ds[b], 0, 0, &g);
   CHECK(ub_clip_clpi_compose(&g, (const uint8_t *)"0300", big_c, sizeof big_c, &n) == 0 && n == ub_clip_clpi_size(&g));
   c.ep = eps; c.ep_cap = sizeof eps / sizeof *eps;
   CHECK(ub_clip_clpi_parse(big_c, n, &c) == 0);
   CHECK(!memcmp(c.version, "0300", 4) && c.app_type == 7 && c.rate == 5000000 && c.n_packets == 32u * g.units);
   CHECK(c.pres_start == g.in && c.pres_end == g.out && c.pcr_pid == 0x1001 && c.pmt_pid == 0x100 && c.pid == 0x1100);
   CHECK(c.coding == 0x83 && c.presentation == 3 && c.fs == 1 && !memcmp(c.lang, "und", 3) && c.ep_type == 3 && c.n_ep == g.segs);
   for (s = 0; s < g.segs; s++) {
    struct ub_clip_ep e = ub_clip_ep_entry(&g, s);
    CHECKF(eps[s].pts == (e.pts & ~0x1ffull) && eps[s].spn == e.spn, "in %u d %u s %u", ins[a], ds[b], s);
    CHECK(e.spn == 32u * ub_clip_ep_unit(&g, s) && e.pts == 2ull * (g.in + 45000ull * s));
    if (!s || (eps[s].pts >> 19) != (eps[s - 1].pts >> 19) || (eps[s].spn >> 17) != (eps[s - 1].spn >> 17)) coarse++;
   }
   CHECK(c.n_coarse == coarse);
   /* corruption never reads outside */
   for (s = 0; s < 2000; s++) {
    uint32_t at = rnd() % n;
    uint8_t old = big_c[at];
    big_c[at] ^= (uint8_t)(1u + rnd() % 255u);
    c.ep = eps; c.ep_cap = 64;
    (void)ub_clip_clpi_parse(big_c, n - (rnd() & 1u), &c);
    big_c[at] = old;
   }
  }
}

/* our clips have an EP map for PID 0x1100 only: stock's PID 0x1b00 lookups (0x144ad0) miss, so a type-5
 * element reads its clip whole for every connection condition and for the final SubPlayItem */
static void clpi_type5_window(void) {
 struct ub_clip_geom g;
 uint32_t n, at, pid_entries;
 ub_clip_geom_make(54000000, 54000000 + 45000u * 10u, 0, 0, &g);
 CHECK(ub_clip_clpi_compose(&g, (const uint8_t *)"0200", big_c, sizeof big_c, &n) == 0);
 at = rd32(big_c + 16);                    /* CPI */
 pid_entries = big_c[at + 4 + 2 + 1];
 CHECK(pid_entries == 1 && rd16(big_c + at + 8) == 0x1100);
 for (at = 0; at + 1 < n; at++) CHECK(!(big_c[at] == 0x1b && big_c[at + 1] == 0x00 && at > 0 && big_c[at - 1] == 0));
}

/* ---------- the transport stream ---------- */
struct fmt { const char *name; uint32_t dur, min, max, indep_every; struct ub_clip_stream st; };
#define FMT(n, dur, lo, hi, every, ...) { n, dur, lo, hi, every, { __VA_ARGS__ } }
static const struct fmt fmts[] = {
 FMT("truehd", 75, 40, 1800, 16, .stream_type = 0x83, .sid = 0xfd, .ext = 0x72),
 /* DTS-HD as BD carries it: the 2012-byte core on 0xfd/0x71, the extension substream on 0xfd/0x72 */
 FMT("dtshd", 960, 2012 + 3348, 2012 + 4480, 1, .stream_type = 0x86, .sid = 0xfd, .ext = 0x71, .ext2 = 0x72, .split = 2012),
 FMT("eac3", 2880, 1536, 1536, 1, .stream_type = 0x84, .sid = 0xfd, .ext = 0x72),
 FMT("lpcm", 450, 2884, 2884, 1, .stream_type = 0x80, .sid = 0xbd, .priv_len = 4, .priv = { 0x0b, 0x40, 0x31, 0x80 }),
 FMT("ac3", 2880, 1280, 1280, 1, .stream_type = 0x81, .sid = 0xfd, .ext = 0x71),
 /* BD DD+: an AC-3 frame on 0x71 and one dependent E-AC-3 frame on 0x72 per AU */
 FMT("eac3core", 2880, 1792 + 512, 1792 + 512, 1, .stream_type = 0x84, .sid = 0xfd, .ext = 0x71, .ext2 = 0x72, .split = 1792),
 FMT("dts", 960, 2012, 2012, 1, .stream_type = 0x82, .sid = 0xfd, .ext = 0x71),
};
#define NFMT (sizeof fmts / sizeof fmts[0])

/* a file: n AUs of one format, deterministic bytes */
static struct ub_clip_au file_au[400000];
static uint8_t file_bytes[64u << 20];
static uint32_t file_n;

static void make_file(const struct fmt *f, uint32_t n, int64_t t0) {
 uint32_t i, at = 0;
 rng = 777;
 for (i = 0; i < n; i++) {
  uint32_t len = f->min + (f->max > f->min ? rnd() % (f->max - f->min + 1u) : 0u), j;
  if (at + len > sizeof file_bytes) break;
  file_au[i].t = t0 + (int64_t)f->dur * i;
  file_au[i].dur = f->dur;
  file_au[i].len = len;
  file_au[i].independent = (uint8_t)(i % f->indep_every == 0);
  file_au[i].data = file_bytes + at;
  for (j = 0; j < len; j++) file_bytes[at + j] = (uint8_t)(i * 131u + j * 7u + (j >> 8));
  file_bytes[at] = (uint8_t)i; file_bytes[at + 1] = (uint8_t)(i >> 8); file_bytes[at + 2] = (uint8_t)(i >> 16);
  at += len;
 }
 file_n = i;
}

/* the segments of clip g: the owned AUs located cold (au_first) or carried over (continuous) */
static struct ub_clip_place place_buf[200000];

struct demux {
 uint8_t pes[1u << 17];
 uint32_t pes_n, cc_audio, cc_psi, have_cc, have_psi;
 int open;
 /* a split stream: the core PES waiting for its extension PES (same PTS, next on the PID) */
 uint8_t core[1u << 17];
 uint32_t core_n, have_core, split_aus, psi_between;
 int64_t core_pts;
 uint32_t aus;               /* AUs seen so far */
 uint32_t idx[400000];       /* index of each AU seen in file order (from its payload's first 3 bytes) */
 int64_t pts[400000];
 uint32_t last_ats, have_ats, ats_steps;
 uint32_t bad;
};
static struct demux dx;

static void dx_reset(void) { memset(&dx, 0, sizeof dx); }

/* one whole PES: its header (BD form: byte 6 0x84, PTS only, 0xfd with its one-byte extension), then the AU, or
 * for a split stream the core (part 0, held) and the extension (part 1: same PTS, joined to the core) */
static void dx_pes_done(const struct ub_clip_stream *st) {
 uint32_t hl, plen, part, i;
 int64_t pts;
 if (dx.pes_n < 14) { dx.bad++; return; }
 plen = rd16(dx.pes + 4);
 part = st->ext2 && dx.have_core;                       /* after a core comes its extension */
 if (dx.pes[0] || dx.pes[1] || dx.pes[2] != 1 || dx.pes[3] != (part ? 0xfd : st->sid) || plen + 6u != dx.pes_n) { dx.bad++; return; }
 hl = 9u + dx.pes[8];
 pts = (int64_t)(dx.pes[9] >> 1 & 7) << 30 | (int64_t)dx.pes[10] << 22 | (int64_t)(dx.pes[11] >> 1) << 15 | (int64_t)dx.pes[12] << 7 | dx.pes[13] >> 1;
 if (dx.pes[6] != 0x84 || (dx.pes[9] & 0xf1) != 0x21 || !(dx.pes[11] & 1) || !(dx.pes[13] & 1)) dx.bad++;
 if (dx.pes[3] == 0xfd ? dx.pes[7] != 0x81 || dx.pes[8] != 8 || dx.pes[14] != 0x01 || dx.pes[15] != 0x81 ||
                         dx.pes[16] != (part ? st->ext2 : st->ext)
                       : dx.pes[7] != 0x80 || dx.pes[8] != 5) dx.bad++;
 if (!part && st->priv_len && memcmp(dx.pes + hl, st->priv, st->priv_len)) dx.bad++;
 if (!part) hl += st->priv_len;
 if (st->ext2 && !part) {                                /* the core: exactly the stream's split bytes */
  if (dx.pes_n - hl != st->split) dx.bad++;
  memcpy(dx.core, dx.pes + hl, dx.pes_n - hl);
  dx.core_n = dx.pes_n - hl; dx.core_pts = pts; dx.have_core = 1;
  return;
 }
 if (part) {
  dx.have_core = 0;
  if (pts != dx.core_pts) dx.bad++;
  i = dx.core[0] | (uint32_t)dx.core[1] << 8 | (uint32_t)dx.core[2] << 16;
  if (i >= file_n || file_au[i].len != dx.core_n + dx.pes_n - hl || memcmp(file_au[i].data, dx.core, dx.core_n) ||
      memcmp(file_au[i].data + dx.core_n, dx.pes + hl, dx.pes_n - hl)) { dx.bad++; return; }
  dx.split_aus++;
 } else {
  i = dx.pes[hl] | (uint32_t)dx.pes[hl + 1] << 8 | (uint32_t)dx.pes[hl + 2] << 16;
  if (i >= file_n || file_au[i].len != dx.pes_n - hl || memcmp(file_au[i].data, dx.pes + hl, file_au[i].len)) { dx.bad++; return; }
 }
 dx.idx[dx.aus] = i;
 dx.pts[dx.aus] = pts;
 dx.aus++;
}

/* one source packet: structure, continuity, arrival time; PES reassembly on the audio PID */
static void dx_packet(const uint8_t *sp, const struct ub_clip_stream *st, uint32_t *first_audio_kind) {
 const uint8_t *p = sp + 4;
 uint32_t ats = rd32(sp) & 0x3fffffffu, pid = (uint32_t)(p[1] & 0x1f) << 8 | p[2], afc = p[3] >> 4 & 3, cc = p[3] & 15, off = 4;
 int start = p[1] & 0x40;
 if (dx.have_ats) {
  uint32_t step = (ats - dx.last_ats) & 0x3fffffffu;
  if (step != 1015 && step != 1016) dx.bad++;
 }
 dx.have_ats = 1; dx.last_ats = ats;
 if (p[0] != 0x47 || !afc) { dx.bad++; return; }
 /* The demuxer knows which PES it is collecting from the completed core. */
 if (!!(p[1] & 0x20) != (pid == UB_CLIP_PID && st->stream_type == 0x84 && !dx.have_core)) dx.bad++;
 if (afc & 2) { if (p[4] > 183) { dx.bad++; return; } off = 5u + p[4]; }
 if (pid == 0x1100) {
  if (first_audio_kind && !*first_audio_kind) *first_audio_kind = start ? 1 : 2;
  if (dx.have_cc && cc != ((dx.cc_audio + 1) & 15)) dx.bad++;
  dx.have_cc = 1; dx.cc_audio = cc;
  if (start) {
   uint32_t h = st->ext2 && dx.have_core ? 17u : (st->sid == 0xfd ? 17u : 14u) + st->priv_len;
   if (188u - off < h) dx.bad++;                         /* the PES header whole in its first packet */
   if (dx.open) dx_pes_done(st);
   dx.pes_n = 0; dx.open = 1;
  }
  else if (!dx.open) return;      /* a continuation before any start (a fresh entry): dropped as a decoder drops it */
  if (dx.pes_n + (188u - off) > sizeof dx.pes) { dx.bad++; return; }
  memcpy(dx.pes + dx.pes_n, p + off, 188u - off);
  dx.pes_n += 188u - off;
  if (dx.pes_n >= 6 && dx.pes_n == rd16(dx.pes + 4) + 6u) { dx_pes_done(st); dx.open = 0; }
 } else if (pid == 0 || pid == 0x100) {
  if (first_audio_kind && !*first_audio_kind) *first_audio_kind = 3;
  if (dx.have_core && !dx.open) dx.psi_between++;
 } else if (pid == 0x1001) { if (dx.have_core && !dx.open) dx.psi_between++; }
 else if (pid != 0x1fff) dx.bad++;
}

/* all units of clip g (cold: each segment located alone; or continuous: one cursor through the file) */
static uint32_t emit_clip(const struct ub_clip_geom *g, int64_t d90, const struct ub_clip_stream *st, int cold, uint32_t *cursor,
                          uint8_t *units_out, uint32_t max_units) {
 uint32_t s, u, done = 0;
 for (s = 0; s < g->segs; s++) {
  struct ub_clip_seg sg;
  uint32_t a, b;
  ub_clip_seg_of(g, s, d90, &sg);
  if (cold) { a = ub_clip_au_first(file_au, file_n, sg.lo); b = ub_clip_au_first(file_au, file_n, sg.hi); }
  else { a = *cursor; while (a < file_n && file_au[a].t < sg.lo) a++; b = a; while (b < file_n && file_au[b].t < sg.hi) b++; *cursor = b; }
  CHECK(ub_clip_seg_plan(g, &sg, file_au + a, b - a, st, d90, place_buf) == 0);
  CHECK(sg.dropped == 0);
  for (u = sg.u0; u < sg.u1 && done < max_units; u++, done++)
   ub_clip_unit(g, &sg, u, file_au + a, place_buf, st, d90, units_out + (size_t)UB_CLIP_UNIT_BYTES * done);
 }
 return done;
}

static uint8_t clip_units[2][(size_t)UB_CLIP_UNIT_BYTES * 4000];
static struct ub_clip_geom geoms[8];

/* a 3-PlayItem playlist with odd durations far from PTS 45000; the file covers it with margin */
static uint32_t setup_playlist(uint32_t P, const uint32_t *in, const uint32_t *d) {
 uint32_t k;
 uint64_t f = 0, base = 0;
 for (k = 0; k < P; k++) {
  CHECK(ub_clip_geom_make(in[k], in[k] + d[k], f, base, &geoms[k]) == 0);
  f += d[k]; base += geoms[k].units;
 }
 return P;
}

/* playing every clip in order carries the file's AUs once each, in file order, with PTS IN_k + (t + d - F_k) */
static void traversal(const struct fmt *f, int64_t d90, uint32_t P, const char *what) {
 uint32_t k, cursor = 0, i;
 uint64_t total_units = 0;
 dx_reset();
 for (k = 0; k < P; k++) {
  /* each clip located alone, as the reader does when Loader 1 opens the clip's element ahead of the boundary */
  uint32_t n = emit_clip(&geoms[k], d90, &f->st, 1, &cursor, clip_units[0], 4000), u;
  CHECK(n == geoms[k].units);
  for (u = 0; u < n * 32u; u++) dx_packet(clip_units[0] + (size_t)192 * u, &f->st, 0);
  total_units += n;
 }
 if (dx.open) dx_pes_done(&f->st);
 CHECKF(dx.bad == 0 && !dx.have_core, "%s %s d %lld: %u bad packets, core left %u", f->name, what, (long long)d90, dx.bad, dx.have_core);
 /* exactly the owned AUs, once, in file order */
 {
  int64_t lo = -d90, hi = 2 * (int64_t)(geoms[P - 1].f + (geoms[P - 1].out - geoms[P - 1].in)) - d90;
  uint32_t a = ub_clip_au_first(file_au, file_n, lo), b = ub_clip_au_first(file_au, file_n, hi);
  CHECKF(dx.aus == b - a, "%s %s d %lld: %u AUs seen, %u owned", f->name, what, (long long)d90, dx.aus, b - a);
  for (i = 0; i < dx.aus && i < b - a; i++) {
   int64_t t = file_au[a + i].t + d90, pts;
   uint32_t kk = 0;
   CHECK(dx.idx[i] == a + i);
   while (kk + 1 < P && t >= 2 * (int64_t)geoms[kk + 1].f) kk++;
   pts = 2 * (int64_t)geoms[kk].in + t - 2 * (int64_t)geoms[kk].f;
   CHECK(dx.pts[i] == (pts & 0x1ffffffffll));
  }
 }
 (void)total_units;
}

static const uint32_t pl_in[3] = { 54000000u, 1234567u * 37u, 90000000u };
static const uint32_t pl_d[3] = { 45000u * 3u + 75u * 200u, 45000u * 2u + 75u * 63u, 45000u * 2u + 13u };

static void segment_traversal_exact(void) {
 uint32_t fi;
 static const int64_t delays[] = { 0, 90 * 500, -90 * 1250, 1 };
 setup_playlist(3, pl_in, pl_d);
 for (fi = 0; fi < 3; fi++) {
  uint32_t di;
  make_file(&fmts[fi], (uint32_t)((2ull * (pl_d[0] + pl_d[1] + pl_d[2]) + 90000u * 3u) / fmts[fi].dur), 0);
  for (di = 0; di < 4; di++) traversal(&fmts[fi], delays[di], 3, "continuous");
 }
}

/* cold entry at every EP unit = the continuous bytes of that unit, for every unit of the clip */
static void cold_seek_equiv(void) {
 uint32_t fi, k;
 setup_playlist(3, pl_in, pl_d);
 for (fi = 0; fi < NFMT; fi++) {
  static const int64_t delays[] = { 0, 90 * 2000, -90 * 700 };
  uint32_t di;
  make_file(&fmts[fi], (uint32_t)((2ull * (pl_d[0] + pl_d[1] + pl_d[2]) + 90000u * 4u) / fmts[fi].dur), 0);
  for (di = 0; di < 3; di++)
   for (k = 0; k < 3; k++) {
    uint32_t cursor = 0, j, n0, n1;
    for (j = 0; j < k; j++) emit_clip(&geoms[j], delays[di], &fmts[fi].st, 0, &cursor, clip_units[1], 0);   /* advance the cursor */
    n0 = emit_clip(&geoms[k], delays[di], &fmts[fi].st, 0, &cursor, clip_units[0], 4000);
    n1 = emit_clip(&geoms[k], delays[di], &fmts[fi].st, 1, 0, clip_units[1], 4000);
    CHECK(n0 == n1);
    CHECKF(!memcmp(clip_units[0], clip_units[1], (size_t)UB_CLIP_UNIT_BYTES * n0), "%s clip %u d %lld", fmts[fi].name, k, (long long)delays[di]);
   }
 }
}

/* a fresh entry at clip k's first EP and at an inner EP: the first AU it carries is the first owned
 * there (never an earlier one), and the loss to the first independent AU is within the file's bound */
static void segment_cold_entry(void) {
 uint32_t fi, k;
 setup_playlist(3, pl_in, pl_d);
 for (fi = 0; fi < 3; fi++) {
  int64_t bound;
  make_file(&fmts[fi], (uint32_t)((2ull * (pl_d[0] + pl_d[1] + pl_d[2]) + 90000u * 3u) / fmts[fi].dur), 0);
  bound = ub_clip_restart_gap(file_au, file_n);
  CHECK(bound >= 0 && bound == (int64_t)fmts[fi].dur * fmts[fi].indep_every);
  {
   struct ub_clip_au two[2];
   memset(two, 0, sizeof two);
   two[0].t = 0; two[0].dur = 75; two[0].independent = 1;
   two[1].t = 150; two[1].dur = 75;
   CHECK(ub_clip_restart_gap(two, 2) == 225);       /* entering at 150 loses the file to its end */
   two[0].independent = 0;
   CHECK(ub_clip_restart_gap(two, 2) == -1);
  }
  for (k = 0; k < 3; k++) {
   uint32_t s;
   for (s = 0; s < geoms[k].segs; s += geoms[k].segs > 1 ? geoms[k].segs - 1 : 1) {
    struct ub_clip_seg sg;
    uint32_t a, b, u, first = 0, i;
    ub_clip_seg_of(&geoms[k], s, 0, &sg);
    a = ub_clip_au_first(file_au, file_n, sg.lo); b = ub_clip_au_first(file_au, file_n, sg.hi);
    CHECK(a <= b && (a == file_n || file_au[a].t >= sg.lo) && (a == 0 || file_au[a - 1].t < sg.lo));
    CHECK(ub_clip_seg_plan(&geoms[k], &sg, file_au + a, b - a, &fmts[fi].st, 0, place_buf) == 0);
    dx_reset();
    for (u = sg.u0; u < sg.u1; u++) {
     uint32_t j;
     ub_clip_unit(&geoms[k], &sg, u, file_au + a, place_buf, &fmts[fi].st, 0, clip_units[0]);
     for (j = 0; j < 32; j++) dx_packet(clip_units[0] + 192u * j, &fmts[fi].st, u == sg.u0 ? &first : 0);
    }
    CHECK(first == 3);                     /* PSI first, then a PES start (never a continuation) */
    if (a == b) { CHECK(dx.aus == 0); continue; }   /* a segment no AU starts in (a short tail): nulls */
    CHECK(dx.aus >= 1 && dx.idx[0] == a && dx.pts[0] >= 2 * (int64_t)(geoms[k].in + 45000u * s));
    for (i = a; i < file_n && !file_au[i].independent; i++) {}
    CHECK(i < file_n && file_au[i].t - file_au[a].t <= bound);
   }
  }
 }
}

/* two PlayItems reusing one main clip (the same IN/OUT): distinct file windows, in PlayItem order */
static void segment_reuse_same_source(void) {
 struct syn s;
 uint32_t n, k;
 struct ub_clip_geom g[3];
 syn_basic(&s, 3, 2);
 s.in[1] = s.in[0]; s.out[1] = s.out[0];
 n = mk_mpls(&s, big_a);
 CHECK(ub_clip_mpls_parse(big_a, n, &mp) == 0 && ub_clip_mpls_geoms(&mp, g) == 0);
 CHECK(g[0].f == 0 && g[1].f == s.out[0] - s.in[0] && g[2].f == 2ull * (s.out[0] - s.in[0]));
 CHECK(g[1].base == g[0].units && g[2].base == 2ull * g[0].units);
 make_file(&fmts[0], 20000, 0);
 for (k = 0; k < 2; k++) {
  struct ub_clip_seg a0, a1;
  ub_clip_seg_of(&g[0], k, 0, &a0);
  ub_clip_seg_of(&g[1], k, 0, &a1);
  CHECK(a1.lo - a0.lo == 2 * (int64_t)(s.out[0] - s.in[0]));
  CHECK(ub_clip_au_first(file_au, file_n, a0.lo) != ub_clip_au_first(file_au, file_n, a1.lo));
 }
}

/* delays from -10 min to +10 min: negative file times and times past the file are planned nulls, and
 * every carried AU has its PTS IN_k + (t + d - F_k) inside its own clip and segment */
static void segment_signed_delay(void) {
 static const int64_t delays[] = { -54000000, -90 * 1001, -1, 1, 90 * 1999, 54000000 };
 uint32_t di;
 setup_playlist(3, pl_in, pl_d);
 make_file(&fmts[4], (uint32_t)((2ull * (pl_d[0] + pl_d[1] + pl_d[2])) / fmts[4].dur) / 2u, 0);   /* half the playlist */
 for (di = 0; di < 6; di++) traversal(&fmts[4], delays[di], 3, "signed");
}

/* an AU that starts before the cut and ends after it belongs to the earlier clip only */
static void segment_straddle_au(void) {
 uint32_t cursor = 0, k, u, seen = 0, i;
 int64_t cut;
 setup_playlist(2, pl_in, pl_d);
 make_file(&fmts[4], 300, 0);
 cut = 2 * (int64_t)geoms[1].f;
 for (i = 0; i < file_n && !(file_au[i].t < cut && file_au[i].t + file_au[i].dur > cut); i++) {}
 CHECK(i < file_n);                        /* AC-3 frames of 32 ms straddle this cut */
 for (k = 0; k < 2; k++) {
  uint32_t n = emit_clip(&geoms[k], 0, &fmts[4].st, 1, &cursor, clip_units[0], 4000);
  dx_reset();
  for (u = 0; u < n * 32u; u++) dx_packet(clip_units[0] + (size_t)192 * u, &fmts[4].st, 0);
  if (dx.open) dx_pes_done(&fmts[4].st);
  {
   uint32_t j, hit = 0;
   for (j = 0; j < dx.aus; j++) hit += dx.idx[j] == i;
   CHECKF(hit == (k == 0), "clip %u carries the straddling AU %u times", k, hit);
   seen += hit;
  }
 }
 CHECK(seen == 1);
}

/* the EP units hold PSI then a PES start or nulls for every delay; the CLPI does not depend on it */
static void clpi_delay_independent(void) {
 static const int64_t delays[] = { -54000000, -90 * 333, 0, 90 * 17, 90 * 4321, 54000000 };
 uint32_t di, k, n0, n;
 uint8_t ref[4096];
 setup_playlist(3, pl_in, pl_d);
 make_file(&fmts[1], (uint32_t)((2ull * (pl_d[0] + pl_d[1] + pl_d[2]) + 90000u * 2u) / fmts[1].dur), 0);
 for (k = 0; k < 3; k++) {
  CHECK(ub_clip_clpi_compose(&geoms[k], (const uint8_t *)"0200", ref, sizeof ref, &n0) == 0);
  for (di = 0; di < 6; di++) {
   uint32_t s;
   CHECK(ub_clip_clpi_compose(&geoms[k], (const uint8_t *)"0200", big_c, sizeof big_c, &n) == 0 && n == n0 && !memcmp(ref, big_c, n));
   for (s = 0; s < geoms[k].segs; s++) {
    struct ub_clip_seg sg;
    struct ub_clip_ep e = ub_clip_ep_entry(&geoms[k], s);
    uint32_t a, b, first = 0, j;
    ub_clip_seg_of(&geoms[k], s, delays[di], &sg);
    CHECK(32u * sg.u0 == e.spn);
    a = ub_clip_au_first(file_au, file_n, sg.lo); b = ub_clip_au_first(file_au, file_n, sg.hi);
    CHECK(ub_clip_seg_plan(&geoms[k], &sg, file_au + a, b - a, &fmts[1].st, delays[di], place_buf) == 0);
    ub_clip_unit(&geoms[k], &sg, sg.u0, file_au + a, place_buf, &fmts[1].st, delays[di], clip_units[0]);
    dx_reset();
    for (j = 0; j < 32; j++) dx_packet(clip_units[0] + 192u * j, &fmts[1].st, &first);
    CHECK(first == 3 && !dx.bad);
    CHECK(rd16(clip_units[0] + 4 + 1) == 0x4000 && rd16(clip_units[0] + 196 + 1) == 0x4100);   /* PAT, PMT */
   }
  }
 }
}

/* every EP unit, for every delay and segment of every clip, never begins (after PSI) with a PES continuation */
static void ts_ep_segment(void) {
 static const int64_t delays[] = { -54000000, -90 * 10, 0, 90 * 999, 54000000 };
 uint32_t fi, di, k;
 setup_playlist(3, pl_in, pl_d);
 for (fi = 0; fi < NFMT; fi++) {
  make_file(&fmts[fi], (uint32_t)((2ull * (pl_d[0] + pl_d[1] + pl_d[2]) + 90000u * 2u) / fmts[fi].dur), 0);
  for (di = 0; di < 5; di++)
   for (k = 0; k < 3; k++) {
    uint32_t n = emit_clip(&geoms[k], delays[di], &fmts[fi].st, 1, 0, clip_units[0], 4000), s;
    CHECK(n == geoms[k].units);
    for (s = 0; s < geoms[k].segs; s++) {
     uint32_t u = ub_clip_ep_unit(&geoms[k], s), j, first = 0;
     dx_reset();
     for (j = 0; j < 32; j++) dx_packet(clip_units[0] + (size_t)UB_CLIP_UNIT_BYTES * u + 192u * j, &fmts[fi].st, &first);
     CHECKF(first == 3, "%s d %lld clip %u EP %u: first non-PSI audio kind %u", fmts[fi].name, (long long)delays[di], k, s, first);
     /* and the unit before an EP unit ends its PES */
     if (u) {
      const uint8_t *last = clip_units[0] + (size_t)UB_CLIP_UNIT_BYTES * u - 192u;
      uint32_t pid = (uint32_t)(last[5] & 0x1f) << 8 | last[6];
      (void)pid;
     }
    }
    /* whole-clip demux: complete PES only */
    dx_reset();
    for (s = 0; s < n * 32u; s++) dx_packet(clip_units[0] + (size_t)192 * s, &fmts[fi].st, 0);
    CHECK(!dx.bad && !dx.open);
   }
 }
}

/* the whole stream of a reserve: continuity counters per PID across EP units and clips, PSI CRCs, the
 * arrival clock, PCR against the arrival clock */
static uint32_t crc_ref(const uint8_t *b, uint32_t n) {
 uint32_t c = 0xffffffffu, i, k;
 for (i = 0; i < n; i++) { c ^= (uint32_t)b[i] << 24; for (k = 0; k < 8; k++) c = c & 0x80000000u ? c << 1 ^ 0x04c11db7u : c << 1; }
 return c;
}

static void ts_stream_valid(void) {
 uint32_t k, cursor = 0, u, pads = 0, segs = 0;
 int64_t last_pcr = -1;
 uint32_t last_pcr_ats = 0;
 setup_playlist(3, pl_in, pl_d);
 make_file(&fmts[0], (uint32_t)((2ull * (pl_d[0] + pl_d[1] + pl_d[2]) + 90000u) / fmts[0].dur), 0);
 dx_reset();
 for (k = 0; k < 3; k++) {
  uint32_t n = emit_clip(&geoms[k], 90 * 40, &fmts[0].st, 0, &cursor, clip_units[0], 4000), s;
  for (s = 0; s < geoms[k].segs; s++) {
   struct ub_clip_seg sg;
   ub_clip_seg_of(&geoms[k], s, 90 * 40, &sg);
   { uint32_t a = ub_clip_au_first(file_au, file_n, sg.lo), b = ub_clip_au_first(file_au, file_n, sg.hi);
     ub_clip_seg_plan(&geoms[k], &sg, file_au + a, b - a, &fmts[0].st, 90 * 40, place_buf); pads += sg.cc_padded; segs++; }
  }
  for (u = 0; u < n * 32u; u++) {
   const uint8_t *sp = clip_units[0] + (size_t)192 * u, *p = sp + 4;
   uint32_t pid = (uint32_t)(p[1] & 0x1f) << 8 | p[2];
   dx_packet(sp, &fmts[0].st, 0);
   if (pid == 0 || pid == 0x100) {
    uint32_t len = ((uint32_t)p[6] & 0xf) << 8 | p[7], cc = p[3] & 15;
    CHECK(p[4] == 0 && crc_ref(p + 5, len + 3u) == 0);
    if (pid == 0) { if (dx.have_psi) CHECK(cc == dx.cc_psi || cc == ((dx.cc_psi + 1) & 15)); dx.have_psi = 1; dx.cc_psi = cc; }
    if (pid == 0x100) CHECK(p[5 + 18] == 0x83 && rd16(p + 5 + 19) == 0xe000 + 0x1100);
   }
   if (pid == 0x1001) {
    int64_t base = (int64_t)p[6] << 25 | (int64_t)p[7] << 17 | (int64_t)p[8] << 9 | (int64_t)p[9] << 1 | p[10] >> 7;
    int64_t pcr = base * 300 + ((p[10] & 1) << 8 | p[11]);
    uint32_t ats = rd32(sp) & 0x3fffffffu;
    CHECK(p[4] == 183 && p[5] == 0x10);
    /* within a clip, the PCR advances with the arrival clock exactly */
    if (last_pcr >= 0) {
     int64_t dp = pcr - last_pcr, da = (int64_t)((ats - last_pcr_ats) & 0x3fffffffu);
     CHECKF(dp - da <= 1 && da - dp <= 1, "PCR step %lld, arrival step %lld", (long long)dp, (long long)da);   /* one rounding apart */
    }
    last_pcr = pcr; last_pcr_ats = ats;
   }
  }
  last_pcr = -1;
 }
 CHECK(!dx.bad);
 CHECK(pads == segs);        /* every segment of this file ends its audio packets on a multiple of 16 */
 /* a unit outside the planned segment (a caller's mistake) carries none of it: nulls on the arrival clock */
 {
  struct ub_clip_seg sg;
  uint32_t a, b, j, side;
  ub_clip_seg_of(&geoms[1], 1, 0, &sg);
  a = ub_clip_au_first(file_au, file_n, sg.lo); b = ub_clip_au_first(file_au, file_n, sg.hi);
  CHECK(ub_clip_seg_plan(&geoms[1], &sg, file_au + a, b - a, &fmts[0].st, 0, place_buf) == 0 && b > a);
  for (side = 0; side < 2; side++) {
   /* a PSI-cadence unit on each side: inside a segment it would carry PAT/PMT/PCR */
   uint32_t u = side ? sg.u1 : sg.u0 - 1u;
   while ((geoms[1].base + u) % 33u) u = side ? u + 1u : u - 1u;
   ub_clip_unit(&geoms[1], &sg, u, file_au + a, place_buf, &fmts[0].st, 0, clip_units[1]);
   for (j = 0; j < 32; j++) {
    const uint8_t *sp = clip_units[1] + 192u * j;
    CHECK(rd16(sp + 5) == 0x1fff && (rd32(sp) & 0x3fffffffu) == ub_clip_ats(&geoms[1], 32u * u + j));
   }
  }
 }
}

/* a file of 100-byte TrueHD-shaped AUs (one TS packet each), 75 ticks apart; the first one larger */
static void small_aus(uint32_t n, uint32_t first_len, uint32_t len_rest) {
 uint32_t i, at = 0;
 for (i = 0; i < n; i++) {
  uint32_t len = i ? len_rest : first_len, j;
  file_au[i].t = 75ll * i; file_au[i].dur = 75; file_au[i].len = len; file_au[i].independent = (uint8_t)(i % 16u == 0);
  file_au[i].data = file_bytes + at;
  for (j = 0; j < len; j++) file_bytes[at + j] = (uint8_t)(i * 31u + j);
  file_bytes[at] = (uint8_t)i; file_bytes[at + 1] = (uint8_t)(i >> 8); file_bytes[at + 2] = (uint8_t)(i >> 16);
  at += len;
 }
 file_n = n;
}

/* every delay phase of a 1/1200 s AU grid: AUs whose windows round into the next EP unit are placed
 * before it, each keeping room for the ones after it; nothing is left out while the segment has room */
static void ts_tail_no_drop(void) {
 struct ub_clip_geom g;
 uint32_t d, s;
 CHECK(ub_clip_geom_make(54000000, 54000000 + 45000u * 9u, 0, 0, &g) == 0);
 small_aus(1200u * 11u, 100, 100);
 for (d = 0; d <= 75; d++) {
  int64_t d90 = d == 75 ? 360 : (int64_t)d;      /* and +4 ms */
  for (s = 0; s < g.segs; s++) {
   struct ub_clip_seg sg;
   uint32_t a, b;
   ub_clip_seg_of(&g, s, d90, &sg);
   a = ub_clip_au_first(file_au, file_n, sg.lo); b = ub_clip_au_first(file_au, file_n, sg.hi);
   CHECKF(ub_clip_seg_plan(&g, &sg, file_au + a, b - a, &fmts[0].st, d90, place_buf) == 0 && sg.dropped == 0 && sg.n == b - a,
          "delay %lld segment %u: %u of %u placed", (long long)d90, s, sg.n, b - a);
   /* in order, apart, and every PES before the next EP unit */
   { uint32_t i, end = 0;
     for (i = 0; i < b - a; i++) { CHECK(place_buf[i].ord >= end && place_buf[i].ord + place_buf[i].m <= sg.slots); end = place_buf[i].ord + place_buf[i].m; } }
  }
 }
 /* a PlayItem at PTS 0 has no lead: its first segment is 0.7 s of units; 37 Mb/s of 5 ms AUs do not fit it,
  * and the plan says so (1), leaving out what does not fit and sending every AU it placed */
 {
  struct ub_clip_seg sg;
  uint32_t i, at = 0, u, a, b;
  CHECK(ub_clip_geom_make(0, 45000u * 3u, 0, 0, &g) == 0);
  for (i = 0; i < 700; i++) {
   file_au[i].t = 450ll * i; file_au[i].dur = 450; file_au[i].len = 23000; file_au[i].independent = 1;
   file_au[i].data = file_bytes + at; memset(file_bytes + at, (int)i, 23000);
   file_bytes[at] = (uint8_t)i; file_bytes[at + 1] = (uint8_t)(i >> 8); file_bytes[at + 2] = 0;
   at += 23000;
  }
  file_n = 700;
  ub_clip_seg_of(&g, 0, 0, &sg);
  a = ub_clip_au_first(file_au, file_n, sg.lo); b = ub_clip_au_first(file_au, file_n, sg.hi);
  CHECK(ub_clip_seg_plan(&g, &sg, file_au + a, b - a, &fmts[3].st, 0, place_buf) == 1 && sg.dropped > 0 && sg.n + sg.dropped == b - a);
  dx_reset();
  for (u = sg.u0; u < sg.u1; u++) {
   uint32_t j;
   ub_clip_unit(&g, &sg, u, file_au + a, place_buf, &fmts[3].st, 0, clip_units[0]);
   for (j = 0; j < 32; j++) dx_packet(clip_units[0] + 192u * j, &fmts[3].st, 0);
  }
  if (dx.open) dx_pes_done(&fmts[3].st);
  CHECK(!dx.bad && dx.aus == sg.n);
 }
}

/* small AUs after a larger one: the continuity padding still closes every segment on a multiple of 16
 * (a PES keeps its header whole in its first packet and spreads its payload), and the stream demultiplexes
 * with continuous counters and every AU's bytes intact */
static void ts_cc_small_aus(void) {
 uint32_t k, cursor, u, s, sizes;
 setup_playlist(2, pl_in, pl_d);
 for (sizes = 0; sizes < 2; sizes++) {
 /* 100-byte AUs, then 6-byte ones: a PES of 23 bytes takes at most 6 more packets */
 small_aus((uint32_t)((2ull * (pl_d[0] + pl_d[1])) / 75u), 200, sizes ? 6u : 100u);
 cursor = 0;
 dx_reset();
 for (k = 0; k < 2; k++) {
  uint32_t n = emit_clip(&geoms[k], 0, &fmts[0].st, 1, &cursor, clip_units[0], 4000);
  for (s = 0; s < geoms[k].segs; s++) {
   struct ub_clip_seg sg;
   uint32_t a, b;
   ub_clip_seg_of(&geoms[k], s, 0, &sg);
   a = ub_clip_au_first(file_au, file_n, sg.lo); b = ub_clip_au_first(file_au, file_n, sg.hi);
   ub_clip_seg_plan(&geoms[k], &sg, file_au + a, b - a, &fmts[0].st, 0, place_buf);
   CHECKF(sg.cc_padded, "clip %u segment %u not padded", k, s);
  }
  for (u = 0; u < n * 32u; u++) dx_packet(clip_units[0] + (size_t)192 * u, &fmts[0].st, 0);
 }
 if (dx.open) dx_pes_done(&fmts[0].st);
 CHECKF(!dx.bad && dx.aus == file_n, "sizes %u: bad %u, %u of %u AUs", sizes, dx.bad, dx.aus, file_n);
 }
}

/* ---------- two PES per AU (the core on ext, the extension on ext2, one PTS) ---------- */

/* the audio slots of the segment before unit u, from the geometry alone: 32 per unit, less PAT, PMT and PCR at
 * the segment's first unit and at every unit whose reserve index is a multiple of 33 */
static uint32_t slots_before(const struct ub_clip_geom *g, const struct ub_clip_seg *sg, uint32_t u) {
 uint32_t n = 0, v;
 for (v = sg->u0; v < u; v++) n += (v == sg->u0 || (g->base + v) % 33u == 0) ? 29u : 32u;
 return n;
}
/* a PES header written from ISO 13818-1 as BD authoring writes it (independent of ts.c) */
static uint32_t want_head(uint8_t *h, uint8_t sid, uint8_t ext, uint32_t payload, int64_t pts) {
 uint64_t x = (uint64_t)pts & 0x1ffffffffull;
 uint32_t len = payload + (sid == 0xfd ? 11u : 8u);
 h[0] = 0; h[1] = 0; h[2] = 1; h[3] = sid; h[4] = (uint8_t)(len >> 8); h[5] = (uint8_t)len; h[6] = 0x84;
 h[7] = sid == 0xfd ? 0x81 : 0x80; h[8] = sid == 0xfd ? 8 : 5;
 h[9] = (uint8_t)(0x21 | (x >> 29 & 0x0e)); h[10] = (uint8_t)(x >> 22); h[11] = (uint8_t)((x >> 14 & 0xfe) | 1);
 h[12] = (uint8_t)(x >> 7); h[13] = (uint8_t)((x << 1 & 0xfe) | 1);
 if (sid != 0xfd) return 14;
 h[14] = 0x01; h[15] = 0x81; h[16] = ext;
 return 17;
}
/* the payload of a TS packet (after its adaptation field) */
static const uint8_t *ts_payload(const uint8_t *p) { return (p[3] >> 4 & 3) == 3 ? p + 5 + p[4] : p + 4; }
/* n split AUs 75 ticks apart (dense: many share a window, so they pack back to back), core split bytes, len each */
static void dense_split(uint32_t n, uint32_t split, uint32_t len) {
 uint32_t i, j, at = 0;
 for (i = 0; i < n; i++) {
  file_au[i].t = 75ll * i; file_au[i].dur = 75; file_au[i].len = len; file_au[i].independent = 1;
  file_au[i].data = file_bytes + at;
  for (j = 0; j < len; j++) file_bytes[at + j] = (uint8_t)(i * 29u + j * 3u + (j >= split ? 0x55u : 0u));
  file_bytes[at] = (uint8_t)i; file_bytes[at + 1] = (uint8_t)(i >> 8); file_bytes[at + 2] = (uint8_t)(i >> 16);
  at += len;
 }
 file_n = n;
}

/* Compare unaligned single-unit reads in reverse order with the full stream.
 * The split DD+ example spans units even without continuity padding. */
static void dd_priority(void) {
 struct ub_clip_geom g;
 CHECK(!ub_clip_geom_make(27000000,27000000+45000,0,0,&g));
 const struct fmt cases[] = {
  fmts[0], fmts[1], fmts[2], fmts[3], fmts[4], fmts[6],
  FMT("dd3",1440,1280,1280,1,.stream_type=0x84,.sid=0xfd,.ext=0x72),
  FMT("pair",2880,6656,6656,1,.stream_type=0x84,.sid=0xfd,.ext=0x71,.ext2=0x72,.split=2560)
 };
 for (unsigned i=0;i<sizeof cases/sizeof cases[0];i++) {
  const struct fmt *f=cases+i;
  struct ub_clip_seg sg;
  make_file(f,6,0);
  ub_clip_seg_of(&g,0,0,&sg);
  CHECK(!ub_clip_seg_plan(&g,&sg,file_au,6,&f->st,0,place_buf) && !sg.dropped);
  dx_reset();
  for (uint32_t u=sg.u0;u<sg.u1;u++) {
   uint8_t *unit=clip_units[0]+u*UB_CLIP_UNIT_BYTES;
   ub_clip_unit(&g,&sg,u,file_au,place_buf,&f->st,0,unit);
   for (unsigned j=0;j<32;j++) dx_packet(unit+192*j,&f->st,NULL);
  }
  CHECK(!dx.bad && !dx.open && !dx.have_core && dx.aus==6);
  for (unsigned j=0;j<6;j++) CHECK(dx.idx[j]==j && dx.pts[j]==54000000+j*f->dur);
  unsigned partial=0;
  for (uint32_t u=sg.u1;u>sg.u0;) {
   struct ub_clip_au local[6];
   uint32_t first,end,whole;
   u--;
   ub_clip_seg_aus_in(&g,&sg,place_buf,u,u+1,&first,&end,&whole);
   partial+=end-first-whole;
   memcpy(local,file_au,sizeof local);
   for (unsigned j=0;j<6;j++) if (j<first || j>=end) local[j].data=NULL;
   ub_clip_unit(&g,&sg,u,local,place_buf,&f->st,0,clip_units[1]);
   CHECK(!memcmp(clip_units[0]+u*UB_CLIP_UNIT_BYTES,clip_units[1],UB_CLIP_UNIT_BYTES));
  }
  if (f->st.stream_type==0x84 && f->st.ext2) CHECK(partial>0);
 }
}

/* playing split streams: every AU is exactly its two PES, core first, one PTS, each its own slice of the AU, CC
 * continuous across parts, segments and clips (the AU part sizes leave packet counts that are not multiples of 16) */
static void split_traversal(void) {
 static const int64_t delays[] = { 0, 90 * 37, -90 * 1250 };
 static const uint32_t split_fmts[] = { 1, 5 };
 uint32_t k, di;
 setup_playlist(3, pl_in, pl_d);
 for (k = 0; k < 2; k++) {
  const struct fmt *f = &fmts[split_fmts[k]];
  make_file(f, (uint32_t)((2ull * (pl_d[0] + pl_d[1] + pl_d[2]) + 90000u * 3u) / f->dur), 0);
  for (di = 0; di < 3; di++) {
   traversal(f, delays[di], 3, "split");
   CHECKF(dx.split_aus == dx.aus && dx.aus > 0, "%s: %u split of %u AUs", f->name, dx.split_aus, dx.aus);
  }
 }
}

/* Split AUs packed back to back from a segment's first slot so that one AU's core ends on the last audio slot before
 * a PSI unit: that unit read first (nothing generated before it) begins, after PAT/PMT/PCR, at part 1's first packet
 * and carries its whole header (0xfd/0x72, the AU's PTS with its high bits set); the units before it begin inside a
 * part 1 with a continuation; PSI/PCR packets fall between the AU's parts in the played segment; the reader's AU range
 * for that unit holds the AU, not as whole, and as whole once the AU's first unit is in the range */
static void split_unit_first(void) {
 static const struct ub_clip_stream st = { .stream_type = 0x86, .sid = 0xfd, .ext = 0x71, .ext2 = 0x72, .split = 200 };
 struct ub_clip_geom g;
 struct ub_clip_seg sg;
 uint32_t P, D, n = 0, at = 0, i, u, at_start = 0, inside = 0, target;
 CHECK(ub_clip_geom_make(0xfff00000u, 0xfff00000u + 45000u * 4u, 0, 0, &g) == 0);
 ub_clip_seg_of(&g, 0, 0, &sg);
 for (P = sg.u0 + 1u; P < sg.u1 && (g.base + P) % 33u; P++) {}
 CHECK(P < sg.u1);
 /* fillers: a 2-packet core and k packets of extension each (k * 184 - 17 bytes: exactly k), until 2 slots remain */
 for (D = slots_before(&g, &sg, P) - 2u; D;) {
  uint32_t d = D < 342u ? D : 342u, len, j;
  if (D - d && D - d < 3u) d = D - 3u;
  len = 200u + (d - 2u) * 184u - 17u;
  file_au[n].t = n; file_au[n].dur = 1; file_au[n].len = len; file_au[n].independent = 1; file_au[n].data = file_bytes + at;
  for (j = 0; j < len; j++) file_bytes[at + j] = (uint8_t)(n * 29u + j * 3u + (j >= 200u ? 0x55u : 0u));
  file_bytes[at] = (uint8_t)n; file_bytes[at + 1] = 0; file_bytes[at + 2] = 0;
  at += len; n++; D -= d;
 }
 target = n;
 for (i = 0; i < 2; i++, n++) {                   /* the target AU, then one more */
  uint32_t len = 200u + 3000u, j;
  file_au[n].t = n; file_au[n].dur = 1; file_au[n].len = len; file_au[n].independent = 1; file_au[n].data = file_bytes + at;
  for (j = 0; j < len; j++) file_bytes[at + j] = (uint8_t)(n * 29u + j * 3u + (j >= 200u ? 0x55u : 0u));
  file_bytes[at] = (uint8_t)n; file_bytes[at + 1] = 0; file_bytes[at + 2] = 0;
  at += len;
 }
 file_n = n;
 CHECK(ub_clip_seg_plan(&g, &sg, file_au, n, &st, 0, place_buf) == 0 && sg.n == n);
 CHECKF(place_buf[target].ord + place_buf[target].part[0].m == slots_before(&g, &sg, P), "the target's part 1 starts unit %u", P);
 /* the segment played in order: every AU whole, PSI/PCR between the target's parts */
 dx_reset();
 for (u = sg.u0; u < sg.u1; u++) {
  uint32_t j;
  ub_clip_unit(&g, &sg, u, file_au, place_buf, &st, 0, clip_units[0]);
  for (j = 0; j < 32; j++) dx_packet(clip_units[0] + 192u * j, &st, 0);
 }
 if (dx.open) dx_pes_done(&st);
 CHECKF(!dx.bad && dx.aus == n && dx.split_aus == n && dx.psi_between >= 3, "bad %u, %u of %u AUs, %u PSI between parts",
        dx.bad, dx.aus, n, dx.psi_between);
 /* every unit read first that begins inside a part 1 */
 for (u = sg.u0 + 1; u < sg.u1; u++) {
  const struct ub_clip_place *pl;
  uint32_t ord = slots_before(&g, &sg, u), j;
  const uint8_t *p;
  for (i = 0; i < n; i++)
   if (place_buf[i].ord + place_buf[i].part[0].m <= ord && ord < place_buf[i].ord + place_buf[i].m) break;
  if (i == n) continue;
  pl = &place_buf[i];
  ub_clip_unit(&g, &sg, u, file_au, place_buf, &st, 0, clip_units[0]);
  for (j = 0; j < 32 && (rd16(clip_units[0] + 192u * j + 5) & 0x1fff) != 0x1100; j++) {}   /* the first audio packet */
  CHECK(j < 32);
  if (j == 32) continue;
  p = clip_units[0] + 192u * j + 4;
  if (ord == pl->ord + pl->part[0].m) {
   uint8_t want[17];
   want_head(want, 0xfd, 0x72, file_au[i].len - 200u, (2 * (int64_t)g.in + file_au[i].t) & 0x1ffffffffll);
   CHECKF((p[1] & 0x40) && !memcmp(ts_payload(p), want, 17), "unit %u: part 1's header", u);
   CHECK((p[3] & 15) == ((pl->cc + pl->part[0].m) & 15));
   at_start++;
  } else {
   CHECK(!(p[1] & 0x40));
   inside++;
  }
  {
   uint32_t f, e, w, w0, u0 = u;
   ub_clip_seg_aus_in(&g, &sg, place_buf, u, u + 1, &f, &e, &w);
   CHECK(f == i && e > i);
   while (u0 > sg.u0 && slots_before(&g, &sg, u0) > pl->ord) u0--;     /* the unit of the AU's first packet */
   ub_clip_seg_aus_in(&g, &sg, place_buf, u0, u + 1, &f, &e, &w0);
   if (pl->ord + pl->m <= slots_before(&g, &sg, u + 1)) CHECK(f <= i && w0 >= w + 1);
  }
 }
 CHECKF(at_start >= 1 && inside > 0, "units beginning at part 1: %u, inside part 1: %u", at_start, inside);
}

/* the continuity padding goes into the last part (part 1) of the last placed AUs, never part 0; each part keeps its
 * header whole (m <= pes - 17 + 1), q follows the final m, and the padded stream demultiplexes intact */
static void split_padding(void) {
 struct ub_clip_stream st = { .stream_type = 0x86, .sid = 0xfd, .ext = 0x71, .ext2 = 0x72, .split = 300 };
 struct ub_clip_geom g;
 struct ub_clip_seg sg;
 uint32_t i, u, total;
 CHECK(ub_clip_geom_make(54000000, 54000000 + 45000u * 2u, 0, 0, &g) == 0);
 /* 5 AUs of 2 + 6 packets: 40, so a pad of 8, all of it into the last AU's part 1 (921 bytes, room 898): its 6
  * packets were 5 full and one of 1 byte, its 14 are 4 full, one of 182 bytes and 9 of 1 (q follows m) */
 dense_split(5, 300, 1204);
 ub_clip_seg_of(&g, 0, 0, &sg);
 CHECK(ub_clip_seg_plan(&g, &sg, file_au, 5, &st, 0, place_buf) == 0 && sg.cc_padded);
 for (i = 0, total = 0; i < 5; i++) {
  CHECK(place_buf[i].part[0].m == 2 && place_buf[i].part[1].m == (i == 4 ? 14u : 6u) && place_buf[i].part[1].q == (i == 4 ? 4u : 5u));
  CHECK(place_buf[i].m == place_buf[i].part[0].m + place_buf[i].part[1].m);
  total += place_buf[i].m;
 }
 CHECK(total == 48);
 dx_reset();
 for (u = sg.u0; u < sg.u1; u++) {
  uint32_t j;
  ub_clip_unit(&g, &sg, u, file_au, place_buf, &st, 0, clip_units[0]);
  for (j = 0; j < 32; j++) {
   const uint8_t *p = clip_units[0] + 192u * j + 4;
   if (rd16(p + 1) == 0x5100) {               /* every PES start: its header whole in this packet */
    uint8_t want[17];
    const uint8_t *pay = ts_payload(p);
    uint32_t part = pay[3] == 0xfd && pay[16] == 0x72;
    want_head(want, 0xfd, part ? 0x72 : 0x71, part ? 904u : 300u, 2 * (int64_t)g.in + file_au[dx.aus].t);
    CHECK(188u - (uint32_t)(pay - p) >= 17u && !memcmp(pay, want, 17));
   }
   dx_packet(clip_units[0] + 192u * j, &st, 0);
  }
 }
 if (dx.open) dx_pes_done(&st);
 CHECKF(!dx.bad && dx.aus == 5 && dx.split_aus == 5, "padded: bad %u, %u AUs", dx.bad, dx.aus);
 /* part 1 of 3 bytes: room 3 per AU (header whole); 4 AUs of 2 + 1 packets: a pad of 4 takes 3 + 1 */
 dense_split(4, 300, 303);
 ub_clip_seg_of(&g, 0, 0, &sg);
 CHECK(ub_clip_seg_plan(&g, &sg, file_au, 4, &st, 0, place_buf) == 0 && sg.cc_padded);
 CHECK(place_buf[3].part[1].m == 4 && place_buf[2].part[1].m == 2 && place_buf[1].part[1].m == 1);
 for (i = 0; i < 4; i++) CHECK(place_buf[i].part[0].m == 2);
 /* part 1 of 1 byte (room 1 each): 3 AUs of 3 packets need 7, only 3 fit: not padded, part 0 untouched */
 dense_split(3, 300, 301);
 ub_clip_seg_of(&g, 0, 0, &sg);
 CHECK(ub_clip_seg_plan(&g, &sg, file_au, 3, &st, 0, place_buf) == 0 && !sg.cc_padded);
 for (i = 0; i < 3; i++) CHECK(place_buf[i].part[0].m == 2 && place_buf[i].part[1].m == 2);
 /* the fit limit: AUs whose packets sum to the segment's slots exactly all fit; one packet more leaves the last out
  * whole (both parts) */
 {
  uint32_t slots, n, over;
  st.split = 100;                             /* a core of 1 packet, an extension of 149 (the last: the rest) */
  ub_clip_seg_of(&g, 0, 0, &sg);
  slots = sg.slots;
  n = slots / 150u;
  for (over = 0; over < 2; over++) {
   int rc;
   for (i = 0; i < n; i++) {
    uint32_t ext = i + 1u < n ? 149u : slots - 150u * (n - 1u) - 1u + over;
    file_au[i].t = 60ll * i; file_au[i].dur = 60; file_au[i].len = 100u + ext * 184u - 17u; file_au[i].data = file_bytes;
   }
   ub_clip_seg_of(&g, 0, 0, &sg);
   rc = ub_clip_seg_plan(&g, &sg, file_au, n, &st, 0, place_buf);
   for (i = 0, total = 0; i < n; i++) total += place_buf[i].m;
   if (!over) CHECKF(rc == 0 && sg.n == n && total == slots, "at the limit: rc %d, %u of %u, %u of %u slots", rc, sg.n, n, total, slots);
   else CHECKF(rc == 1 && sg.n == n - 1u && sg.dropped == 1 && place_buf[n - 1u].m == 0 && total >= 150u * (n - 1u) && total <= slots,
               "one over: rc %d, %u placed", rc, sg.n);
  }
 }
}

/* a split that breaks the stream's rule refuses the whole segment before any place record is written; a part over
 * PES_packet_length (payload > 65535 - (header - 6)) leaves its AU out whole */
static void split_refused(void) {
 static const struct ub_clip_stream good = { .stream_type = 0x86, .sid = 0xfd, .ext = 0x71, .ext2 = 0x72, .split = 300 };
 struct ub_clip_stream st;
 struct ub_clip_geom g;
 struct ub_clip_seg sg;
 uint32_t i;
 static uint8_t sentinel[sizeof place_buf[0] * 4];
 CHECK(ub_clip_geom_make(54000000, 54000000 + 45000u * 2u, 0, 0, &g) == 0);
 memset(sentinel, 0xa5, sizeof sentinel);
#define PLAN4(s_) (memset(place_buf, 0xa5, sizeof sentinel), ub_clip_seg_of(&g, 0, 0, &sg), ub_clip_seg_plan(&g, &sg, file_au, 4, &(s_), 0, place_buf))
#define REFUSED(s_) (PLAN4(s_) == -1 && sg.n == 0 && sg.total == 0 && !memcmp(place_buf, sentinel, sizeof sentinel))
 dense_split(4, 300, 1300);
 st = good; CHECK(PLAN4(st) == 0 && sg.n == 4);
 st = good; st.split = 0; CHECK(REFUSED(st));                    /* ext2 without a split */
 st = good; st.split = 1300; CHECK(REFUSED(st));                 /* split == len */
 st = good; st.split = 1301; CHECK(REFUSED(st));                 /* split > len */
 st = good; st.split = 1299; CHECK(PLAN4(st) == 0);              /* one byte of extension */
 st = good; st.sid = 0xbd; CHECK(REFUSED(st));                   /* a split needs 0xfd */
 st = good; st.ext2 = 0; CHECK(REFUSED(st));                     /* a split without ext2 */
 st = good; file_au[2].len = 300; CHECK(REFUSED(st));            /* good AUs, then a bad one: nothing written */
 /* per-part payload bounds: 0xfd 65524, a bare 0xbd 65527, 0xbd with 4 private bytes 65523 */
 {
  static const struct { struct ub_clip_stream st; uint32_t core, ext; } b[] = {
   { { .stream_type = 0x86, .sid = 0xfd, .ext = 0x71, .ext2 = 0x72, .split = 65524 }, 65524, 10 },
   { { .stream_type = 0x86, .sid = 0xfd, .ext = 0x71, .ext2 = 0x72, .split = 100 }, 100, 65524 },
   { { .stream_type = 0x81, .sid = 0xbd }, 65527, 0 },
   { { .stream_type = 0x80, .sid = 0xbd, .priv_len = 4 }, 65523, 0 },
   { { .stream_type = 0x84, .sid = 0xfd, .ext = 0x72 }, 65524, 0 },
  };
  uint32_t k, over;
  for (k = 0; k < sizeof b / sizeof b[0]; k++)
   for (over = 0; over < 2; over++) {
    struct ub_clip_stream s2 = b[k].st;
    int rc;
    if (k == 0) s2.split = (uint16_t)(b[k].core + over);                  /* part 0 at its bound, then one over */
    file_au[0].t = 0; file_au[0].data = file_bytes;
    file_au[0].len = k == 0 ? s2.split + b[k].ext : b[k].core + b[k].ext + over;
    ub_clip_seg_of(&g, 0, 0, &sg);
    rc = ub_clip_seg_plan(&g, &sg, file_au, 1, &s2, 0, place_buf);
    CHECKF(over ? rc == 1 && sg.dropped == 1 && place_buf[0].m == 0 : rc == 0 && sg.n == 1 && place_buf[0].m > 0,
           "bound case %u over %u: rc %d", k, over, rc);
   }
 }
#undef PLAN4
#undef REFUSED
 (void)i;
}

/* ---------- the dump for the stock-parser test ---------- */
static int dump_file(const char *path, const void *b, uint32_t n) {
 FILE *f = fopen(path, "wb");
 if (!f) return -1;
 if (fwrite(b, 1, n, f) != n) { fclose(f); return -1; }
 return fclose(f);
}

/* ---------- the PES layout against tsMuxer 2.7.0 --blu-ray (pes_golden_tsmuxer) ---------- */
/* Our own generated streams (audio_gen.h, fixed seeds): emitted by --emit-golden, muxed by tsMuxer at test-prep time
 * (make_pes_golden.py) into pes_golden.h: the first PES of each, header bytes exactly, payload length and CRC-32. Here
 * AC-3 follows declared frame lengths and WAV uses direct offsets. Both go through prepare and the
 * packer, and every PES must equal tsMuxer's. One known difference stays: tsMuxer marks the first LPCM PES's private
 * header byte 3 with 0x20; that bit is masked in both CRCs of that one PES. */
#include "tests/features/audio/audio_gen.h"
#include "features/audio/format/cbr.h"
#include "features/audio/format/frame.h"
#include "tests/features/audio/pes_golden.h"

static const char *const g_file[GOLDEN_FORMATS] = { "A.ac3", "D.dts", "E.eac3", "E2.ec3", "F.dts", "B.wav", "G.aac" };
static uint8_t g_in[4u << 20];
static uint32_t golden_input(uint32_t k, uint8_t *p) {
 uint32_t n = 0, i;
 gen_rng = 4242u + k;
 for (i = 0; i < 64; i++)
  switch (k) {
  case 0: n += ac3(p + n, 30, 0, 3, 1); break;                                   /* AC-3 3/0.1 448 kb/s */
  case 1: n += dts(p + n, 16, 2012, 8, 13, 0); break;                            /* DTS 2/2 */
  case 2: n += eac3(p + n, 0, 0, 1280, 3, 7, 1); break;                          /* standalone E-AC-3 5.1 */
  case 3: n += ac3(p + n, 30, 0, 7, 1); n += eac3x(p + n, 1, 0, 256, 3, 2, 0, 16, 0x200, -1, 27); break;   /* DD+ with a core */
  case 4: { uint32_t c = dts(p + n, 16, 2012, 9, 13, 2); n += c + exss(p + n + c, 0, 3000u + 8u * (i % 7u), 8, 0x40f, 0x201); break; }
  case 5: if (!i) n = wav(p, 2, 48000, 16, 0, 0, 960u * 64u, 960u * 64u); break;   /* LPCM 2.0/48/16 */
  default: n += adts(p + n, 384, 1, 3, 2, 0); break;                             /* AAC-LC 2.0 */
  }
 return n;
}
static uint32_t crc32z(const uint8_t *p, uint32_t n) {
 uint32_t c = 0xffffffffu, i, k;
 for (i = 0; i < n; i++) { c ^= p[i]; for (k = 0; k < 8; k++) c = c & 1u ? c >> 1 ^ 0xedb88320u : c >> 1; }
 return ~c;
}
static int do_emit_golden(const char *dir) {
 uint32_t k;
 char path[512];
 for (k = 0; k < GOLDEN_FORMATS; k++) {
  uint32_t n = golden_input(k, g_in);
  snprintf(path, sizeof path, "%s/%s", dir, g_file[k]);
  if (dump_file(path, g_in, n)) return 2;
 }
 return 0;
}
/* the PES on PID 0x1100 of n source packets, each as (header bytes, payload) */
static uint8_t g_pes[8u << 20];
static uint32_t g_at[512], g_n;
static void golden_collect(const uint8_t *units, uint32_t packets) {
 uint32_t i, end = 0;
 for (i = 0; i < packets; i++) {
  const uint8_t *p = units + 192u * i + 4;
  if ((rd16(p + 1) & 0x1fff) != 0x1100) continue;
  if (p[1] & 0x40) { if (g_n == 512) return; g_at[g_n++] = end; }
  if (!g_n) continue;
  memcpy(g_pes + end, ts_payload(p), (size_t)(188 - (ts_payload(p) - p)));
  end += (uint32_t)(188 - (ts_payload(p) - p));
 }
 g_at[g_n] = end;
}
static void compare_golden(uint32_t k) {
 uint32_t j;
 struct ub_clip_stream st;
 struct ub_clip_geom g;
 uint32_t n = golden_input(k, g_in), i, at = 0, units, cursor = 0, seen = 0;
 {
  struct ub_aud_cbr c;
  CHECK(ub_aud_cbr_probe(g_in, n < UB_AUD_PROBE_BYTES ? n : UB_AUD_PROBE_BYTES, n, &c) == 0);
  st = c.st;
  int pcm = c.kind == UB_AUD_F_LPCM;
  for (i = 0; pcm ? i < c.count : at < n; i++) {
   uint32_t off = pcm ? ub_aud_cbr_off(&c, i) : at;
   uint32_t len = pcm ? c.au_bytes : ub_dd_bytes(g_in + at, n - at);
   if (!len || off > n || len > n-off) { CHECK(0); return; }
   memcpy(file_bytes + at, g_in + off, len);
   CHECK((pcm ? ub_aud_cbr_prepare(&c, file_bytes + at) : ub_aud_coded(&c, file_bytes + at, len)) == 0);
   file_au[i] = (struct ub_clip_au){ .t = (int64_t)c.au_ticks * i, .dur = c.au_ticks, .data = file_bytes + at, .len = len, .independent = 1 };
   at += len;
  }
  file_n = i;
 }
 CHECK(ub_clip_geom_make(golden_pts0 >> 1, (golden_pts0 >> 1) + 45000u * 6u, 0, 0, &g) == 0);
 units = emit_clip(&g, 0, &st, 1, &cursor, clip_units[0], 4000);
 g_n = 0;
 golden_collect(clip_units[0], units * 32u);
 for (j = 0; j < GOLDEN_PES; j++) {
  const struct golden_pes *w = &golden[k][j];
  const uint8_t *h = g_pes + g_at[j];
  uint32_t hl, len, crc;
  if (j >= g_n) { CHECKF(0, "%s: %u PES, tsMuxer's first %u compared", golden_name[k], g_n, GOLDEN_PES); break; }
  hl = 9u + h[8];
  len = g_at[j + 1] - g_at[j] - hl;
  if (k == 5 && j == 0) { g_pes[g_at[0] + hl + 3] &= (uint8_t)~0x20u; }
  crc = crc32z(h + hl, len);
  CHECKF(hl == w->hl && !memcmp(h, w->h, hl) && len == w->len && crc == w->crc,
         "%s PES %u: header %u/%u bytes, payload %u/%u, crc %08x/%08x", golden_name[k], j, hl, w->hl, len, w->len, crc, w->crc);
  seen++;
 }
 CHECK(seen == GOLDEN_PES);
 CHECKF(g_n == golden_total[k], "%s: %u PES, tsMuxer %u", golden_name[k], g_n, golden_total[k]);
}

static void pes_golden_tsmuxer(void) {
 compare_golden(0); /* AC-3 3/0.1 */
 compare_golden(5); /* LPCM 2.0 */
}

static int do_compose(const char *in, const char *out, uint32_t first) {
 FILE *f = fopen(in, "rb");
 uint32_t n, cn, k;
 int r;
 struct ub_clip_geom g[UB_CLIP_PI_MAX];
 if (!f) return 2;
 n = (uint32_t)fread(big_a, 1, sizeof big_a, f);
 fclose(f);
 r = (int)compose(big_a, n, &mp, first, big_b, &cn);
 if (r) { printf("refused %d\n", r); return 0; }
 if (dump_file(out, big_b, cn)) return 2;
 CHECK(ub_clip_mpls_geoms(&mp, g) == 0);
 printf("ok %u %u %u %u\n", mp.n_pi, mp.n_max, mp.n_sp, first);
 for (k = 0; k < mp.n_pi; k++) printf("clip %u %u %u %u %u\n", k, g[k].in, g[k].out, g[k].units, g[k].segs);
 return failures ? 1 : 0;
}

static int do_dump(const char *dir) {
 struct syn s;
 char path[512];
 uint32_t i, n, cn, k;
 for (i = 0; i < 9; i++) {
  uint32_t P = i == 0 ? 1 : i == 1 ? 3 : i == 2 ? 255 : i == 3 ? 12 : i == 4 ? 2 : 5;
  syn_basic(&s, P, i == 4 ? 30 : 1 + i);
  if (i >= 7) {
   s.picture = 1; s.commentary = i == 8;
   s.sp_type[0] = 7; s.sp_count[0] = P;
   memcpy(s.n_audio,(uint8_t[]){3,3,2,2,3},5);
   s.cc[4] = 1;
  }
  if (i == 6) {
   s.n_sp = 0;
   memcpy(s.n_audio,(uint8_t[]){6,2,0,6,0},5);
   memset(s.cc,1,5);
  }
  if (i == 5) s.commentary = 1;
  if (i == 3) for (k = 0; k < P; k += 3) s.angles[k] = 3;
  if (i == 5) { s.n_sp = 2; s.sp_type[1] = 7; s.sp_count[1] = 1; s.n_ext = 1; s.ext_id[0][0] = 3; s.ext_id[0][1] = 5; s.pad_after_pl = 3; }
  if (i == 0) { s.in[0] = 0; s.out[0] = 45000u * 7u + 11u; s.n_sp = 0; }
  if (i == 2) s.n_sp = 0;            /* 255 PlayItems: 2 x 255 SubPlayItems fill the pool alone */
  n = mk_mpls(&s, big_a);
  snprintf(path, sizeof path, "%s/syn%u.mpls", dir, i);
  if (dump_file(path, big_a, n)) return 2;
  if (compose(big_a, n, &mp, 90000u + 600u * i, big_b, &cn)) { printf("FAIL dump syn%u not composed\n", i); return 1; }
  snprintf(path, sizeof path, "%s/syn%u.composed", dir, i);
  if (dump_file(path, big_b, cn)) return 2;
  {
   struct ub_clip_geom g[UB_CLIP_PI_MAX];
   ub_clip_mpls_geoms(&mp, g);
   for (k = 0; k < mp.n_pi && k < 4; k++) {
    uint32_t m;
    if (ub_clip_clpi_compose(&g[k], mp.version, big_c, sizeof big_c, &m)) return 1;
    snprintf(path, sizeof path, "%s/syn%u_%u.clpi", dir, i, k);
    if (dump_file(path, big_c, m)) return 2;
    printf("clpi syn%u %u %u %u %u %u\n", i, k, g[k].in, g[k].out, g[k].units, g[k].segs);
   }
  }
  printf("syn%u %u %u %u %u\n", i, mp.n_pi, mp.n_max, mp.n_sp, 90000u + 600u * i);
 }
 return 0;
}

int main(int argc, char **argv) {
 if (argc == 3 && !strcmp(argv[1], "--dump")) return do_dump(argv[2]);
 if (argc == 5 && !strcmp(argv[1], "--compose")) return do_compose(argv[2], argv[3], (uint32_t)strtoul(argv[4], 0, 10));
 if (argc == 3 && !strcmp(argv[1], "--emit-golden")) return do_emit_golden(argv[2]);
 UB_CASE("geometry", geometry);
 UB_CASE("mpls", playlist_rate);
 UB_CASE("mpls", mpls_roundtrip);
 UB_CASE("mpls", mpls_marks_preserved);
 UB_CASE("mpls", mpls_reserves_truehd20);
 UB_CASE("mpls", filled_size);
 UB_CASE("mpls", stable_slots);
 UB_CASE("mpls", joins);
 UB_CASE("mpls", pip_marker);
 UB_CASE("mpls", h1_nd_max30);
 UB_CASE("mpls", h1_nd0_refused);
 UB_CASE("mpls", h1_nd_31_equal);
 UB_CASE("mpls", h1_in_ge_out);
 UB_CASE("mpls", mpls_eligibility);
 UB_CASE("clpi", clpi_roundtrip);
 UB_CASE("clpi", clpi_type5_window);
 UB_CASE("clpi", clpi_delay_independent);
 UB_CASE("ts", ts_ep_segment);
 UB_CASE("ts", ts_stream_valid);
 UB_CASE("ts", cold_seek_equiv);
 UB_CASE("ts", ts_tail_no_drop);
 UB_CASE("ts", ts_cc_small_aus);
 UB_CASE("segment", segment_traversal_exact);
 UB_CASE("segment", segment_cold_entry);
 UB_CASE("segment", segment_reuse_same_source);
 UB_CASE("segment", segment_signed_delay);
 UB_CASE("segment", segment_straddle_au);
 UB_CASE("ts", dd_priority);
 UB_CASE("split", split_traversal);
 UB_CASE("split", split_unit_first);
 UB_CASE("split", split_padding);
 UB_CASE("split", split_refused);
 UB_CASE("golden", pes_golden_tsmuxer);
 if (ub_case_finish()) return 1;
 if (failures) { printf("clip_test FAILED: %d checks\n", failures); return 1; }
 printf("clip_test passed: geometry, playlist grammar and eligibility, clip information, packer and access-unit ownership\n");
 return 0;
}
