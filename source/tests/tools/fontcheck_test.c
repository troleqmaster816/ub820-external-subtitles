/* The font checker (tools/fontcheck/fontcheck.c) on the host, the library linked in (FreeType included,
 * ASan/UBSan/alignment), every OS call through a fake table that logs it and can fail it.
 *
 *   fontcheck_test <f015003t.ttf> <CFF .otf> [<large CJK font> | -] [<variable font> | -]
 *
 * order   checks the sandbox calls in order, from not dumpable to
 *         the record's one write; each call of setup and of the sandbox failing on its own ends with 71 and no
 *         record; a library whose bytes differ from argv's SHA-256 is never dlopen'ed; a fatal signal is 70.
 * fonts   verdicts and records for real fonts (TrueType, CFF, a large CJK font, a variable font), a truncated
 *         font, random bytes, the 120 corrupted copies of subtext_api_test; every check draws twelve styles
 *         (two sizes, regular / bold / oblique, two hintings), each parsed and laid out; TEXT's limits. The
 *         numbers (FreeType's memory after the renders, the engine heap's peak, the time) are printed. */
#define UB_FONTCHECK_TEST 1
#include "tools/fontcheck/fontcheck.c"
#include <setjmp.h>
#include <stdio.h>
#include <time.h>

static int fails;
#define CHECK(c) do { if (!(c)) { fails++; printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); } } while (0)

/* ---- the fake OS --------------------------------------------------------------------------------------------- */
#define LOG_MAX 64
static const char *logv[LOG_MAX];
static unsigned logn, fail_at, calls;      /* fail_at: the 1-based call that fails (0: none) */
static jmp_buf exit_jmp;
static int exit_code;
static const uint8_t *lib_bytes, *font_bytes;
static uint32_t lib_n, font_n, lib_pos, uid = 0, gid = 0, wrote_n;
static uint8_t wrote[512];
static int dumpable = 1, nnp;
static void *lib_handle;
static int fail(const char *name) {
 if (logn < LOG_MAX) logv[logn++] = name;
 return ++calls == fail_at;
}
static int f_prctl(int o, unsigned long a, unsigned long b) {
 (void)b;
 if (o == PR_SET_DUMPABLE) { if (fail(a ? "prctl dumpable 1" : "prctl dumpable 0")) return -1; dumpable = (int)a; return 0; }
 if (o == PR_SET_NO_NEW_PRIVS) { if (fail("prctl no_new_privs")) return -1; nnp = 1; return 0; }
 if (o == PR_GET_DUMPABLE) { if (fail("prctl get_dumpable")) return 1; return dumpable; }
 fail("prctl ?"); return -1;
}
static int f_setrlimit(int r, unsigned long v) { (void)v; return fail(r == RLIMIT_CORE ? "rlimit core" : r == RLIMIT_AS ? "rlimit as" : "rlimit ?") ? -1 : 0; }
static int f_sigaltstack(void *p, size_t n) { (void)p; (void)n; return fail("sigaltstack") ? -1 : 0; }
static int f_sigaction(int s, void (*h)(int)) { (void)s; (void)h; return fail("sigaction") ? -1 : 0; }
static int f_open_ro(const char *p) { (void)p; lib_pos = 0; return fail("open library") ? -1 : 9; }
static long f_read(int fd, void *b, size_t n) {
 uint32_t k = lib_n - lib_pos;
 if (fd != 9 || fail("read library")) { errno = EIO; return -1; }
 if (k > n) k = (uint32_t)n;
 memcpy(b, lib_bytes + lib_pos, k); lib_pos += k;
 return (long)k;
}
static int f_close(int fd) { (void)fd; return fail("close library") ? -1 : 0; }
static void *f_dlopen(const char *p) { CHECK(!strcmp(p, "/proc/self/fd/9")); return fail("dlopen") ? 0 : (lib_handle = &lib_handle); }
static void *f_dlsym(void *h, const char *n) {
 if (fail("dlsym") || h != lib_handle || strcmp(n, "ub_subtext_get_api")) return 0;
 return (void *)(uintptr_t)&ub_subtext_get_api;
}
static unsigned f_alarm(unsigned s) { CHECK(s == UB_UF_CHECK_MS / 1000u); fail("alarm"); return 0; }
static int f_chroot(const char *p) { CHECK(!strcmp(p, "/tmp/.ub820_fonts/jail")); return fail("chroot") ? -1 : 0; }
static int f_chdir(const char *p) { CHECK(!strcmp(p, "/")); return fail("chdir") ? -1 : 0; }
static int f_setgroups0(void) { return fail("setgroups") ? -1 : 0; }
static int f_setresgid(unsigned g) { if (fail("setresgid")) return -1; gid = g; return 0; }
static int f_setresuid(unsigned u) { if (fail("setresuid")) return -1; uid = u; dumpable = 1; return 0; }   /* a credential change: dumpable again */
static int f_getresuid(unsigned *r, unsigned *e, unsigned *s) { if (fail("getresuid")) return -1; *r = *e = *s = uid; return 0; }
static int f_getresgid(unsigned *r, unsigned *e, unsigned *s) { if (fail("getresgid")) return -1; *r = *e = *s = gid; return 0; }
static int f_fstat(int fd, struct fc_stat *st) {
 if (fd != 0 || fail("fstat")) return -1;
 st->size = font_n; st->ino = 0x123456789ull; st->dev = 0x80000801ull; st->regular = 1;
 return 0;
}
static void *f_map(int fd, size_t n) { return fd != 0 || n != font_n || fail("mmap") ? 0 : (void *)(uintptr_t)font_bytes; }
static long f_write(int fd, const void *b, size_t n) {
 if (fd != 1 || fail("write record")) return -1;
 if (n <= sizeof wrote) { memcpy(wrote, b, n); wrote_n = (uint32_t)n; }
 return (long)n;
}
static void f_exit(int code) { exit_code = code; longjmp(exit_jmp, 1); }
static const struct fc_os fake = {f_prctl, f_setrlimit, f_sigaltstack, f_sigaction, f_open_ro, f_read, f_close, f_dlopen, f_dlsym,
                                  f_alarm, f_chroot, f_chdir, f_setgroups0, f_setresgid, f_setresuid, f_getresuid, f_getresgid,
                                  f_fstat, f_map, f_write, f_exit};

/* the designed order, from start to the record */
static const char *const want_order[] = {
 "prctl dumpable 0", "rlimit core", "sigaltstack", "sigaction", "sigaction", "sigaction", "sigaction", "sigaction", "sigaction",
 "open library", "read library", "read library", "dlopen", "dlsym", "close library",
 "alarm", "rlimit as", "chroot", "chdir", "setgroups", "setresgid", "setresuid",
 "prctl no_new_privs", "prctl dumpable 0", "prctl get_dumpable", "getresuid", "getresgid",
 "fstat", "mmap", "write record"};
#define WANT_N (sizeof want_order / sizeof want_order[0])

static char sha_hex[65];
static int run(const char *sha, unsigned fail_call) {
 char *argv[] = {"fontcheck", "v1", "/tmp/.ub820_text/lib.so", (char *)sha, "7", "3", 0};
 logn = 0; calls = 0; fail_at = fail_call; exit_code = -1; wrote_n = 0; uid = gid = 0; dumpable = 1; nnp = 0; lib_handle = 0;
 OS = &fake;
 if (!setjmp(exit_jmp)) { fc_main(6, argv); exit_code = -2; }
 return exit_code;
}

static uint8_t *slurp(const char *path, uint32_t *n) {
 FILE *f = fopen(path, "rb");
 uint8_t *b;
 long len;
 if (!f) return 0;
 fseek(f, 0, SEEK_END); len = ftell(f); fseek(f, 0, SEEK_SET);
 if (len < 0 || len > (64L << 20)) { fclose(f); return 0; }
 b = malloc((size_t)len + 1u);
 if (fread(b, 1, (size_t)len, f) != (size_t)len) { free(b); fclose(f); return 0; }
 fclose(f);
 *n = (uint32_t)len;
 return b;
}
static void sha_of(const uint8_t *b, uint32_t n, uint8_t out[32]) { struct ub_sha256 s; ub_sha256_init(&s); ub_sha256_feed(&s, b, n); fc_sha_end(&s, out); }

/* the order test: whole run, then each call failing alone */
static void order(const uint8_t *ttf, uint32_t ttf_n) {
 static const uint8_t lib[] = "libubsubtext stands in here: only its bytes are hashed";
 struct ub_fc_record rec;
 uint8_t sha[32];
 unsigned i;
 lib_bytes = lib; lib_n = sizeof lib; font_bytes = ttf; font_n = ttf_n;
 sha_of(lib, lib_n, sha);
 for (i = 0; i < 32; i++) { sha_hex[2 * i] = "0123456789abcdef"[sha[i] >> 4]; sha_hex[2 * i + 1] = "0123456789abcdef"[sha[i] & 15]; }
 sha_hex[64] = 0;
 CHECK(run(sha_hex, 0) == 0);
 CHECK(logn == WANT_N);
 for (i = 0; i < logn && i < WANT_N; i++) if (strcmp(logv[i], want_order[i])) { printf("order: call %u is %s, want %s\n", i + 1, logv[i], want_order[i]); fails++; break; }
 CHECK(uid == UB_UF_CHECK_UID && gid == UB_UF_CHECK_UID && !dumpable && nnp);
 CHECK(wrote_n == UB_FC_RECORD_BYTES && ub_fc_record_get(wrote, wrote_n, 7, 3, &rec) == 0 && rec.verdict == UB_FC_OK);
 CHECK(rec.bytes == ttf_n && rec.ino_lo == 0x23456789u && rec.dev_lo == 0x80000801u && !strcmp(rec.family, "F015T"));
 sha_of(ttf, ttf_n, sha); CHECK(!memcmp(rec.sha256, sha, 32));
 CHECK(ub_fc_record_get(wrote, wrote_n, 8, 3, &rec) == -1 && ub_fc_record_get(wrote, wrote_n, 7, 4, &rec) == -1);
 /* every call up to the font's mapping failing alone: 71 and no record (the mapping: a RESOURCE record) */
 for (i = 1; i <= WANT_N; i++) {
  int rc = run(sha_hex, i);
  const char *what = want_order[i - 1];
  if (!strcmp(what, "alarm")) { CHECK(rc == 0); continue; }                     /* alarm cannot fail */
  if (!strcmp(what, "mmap")) {
   CHECK(rc == 0 && ub_fc_record_get(wrote, wrote_n, 7, 3, &rec) == 0 && rec.verdict == UB_FC_RESOURCE);
   continue;
  }
  if (rc != UB_UF_CHECK_EXIT_SETUP || wrote_n) { printf("order: call %u (%s) failing gave exit %d, %u bytes\n", i, what, rc, wrote_n); fails++; }
 }
 /* a library that is not the one named: never loaded */
 {
  char bad[65];
  memcpy(bad, sha_hex, 65); bad[0] = bad[0] == '0' ? '1' : '0';
  CHECK(run(bad, 0) == UB_UF_CHECK_EXIT_SETUP && !wrote_n);
  for (i = 0; i < logn; i++) CHECK(strcmp(logv[i], "dlopen"));
 }
 /* the font's size outside 1..UB_UF_FILE_MAX: no check */
 font_n = 0; CHECK(run(sha_hex, 0) == UB_UF_CHECK_EXIT_SETUP && !wrote_n);
 font_n = UB_UF_FILE_MAX + 1u; CHECK(run(sha_hex, 0) == UB_UF_CHECK_EXIT_SETUP && !wrote_n);
 font_n = ttf_n;
 /* a fatal signal: the handler's exit */
 OS = &fake; exit_code = -1;
 if (!setjmp(exit_jmp)) fc_fatal(SIGSEGV);
 CHECK(exit_code == UB_UF_CHECK_EXIT_SIGNAL);
 /* argv: v1 and exactly five arguments, a 64-hex digest, decimal seq and k */
 {
  struct fc_args a;
  char *ok[] = {"fontcheck", "v1", "/x", sha_hex, "4294967295", "255", 0};
  char *k256[] = {"fontcheck", "v1", "/x", sha_hex, "1", "256", 0};
  char *rel[] = {"fontcheck", "v1", "x", sha_hex, "1", "2", 0};
  char *v2[] = {"fontcheck", "v2", "/x", sha_hex, "1", "2", 0};
  char *lead[] = {"fontcheck", "v1", "/x", sha_hex, "01", "2", 0};
  CHECK(fc_args(6, ok, &a) == 0 && a.seq == 0xffffffffu && a.k == 255);
  CHECK(fc_args(6, k256, &a) == -1 && fc_args(6, rel, &a) == -1 && fc_args(6, v2, &a) == -1 && fc_args(6, lead, &a) == -1);
  CHECK(fc_args(5, ok, &a) == -1);
 }
}

/* a wrapped table: every style the check parses and every layout it makes */
static const struct ub_subtext_api *real;
static struct ub_subtext_api wrapped;
static unsigned parsed, laid, parsed_mask;
static int w_parse(struct ub_st_engine *e, const char *text, uint32_t n, struct ub_st_style_doc **d, struct ub_st_diag *g) {
 unsigned size = strstr(text, "font.size = 63px") ? 0 : strstr(text, "font.size = 120px") ? 1 : 9;
 unsigned face = strstr(text, "font.weight = 700") ? 1 : strstr(text, "font.italic = on") ? 2 : 0;
 unsigned hint = strstr(text, "render.hinting = native") ? 0 : strstr(text, "render.hinting = light") ? 1 : 9;
 parsed++;
 if (size < 2 && hint < 2 && strstr(text, "font.family = user:") && strstr(text, "render.backend = ft213"))
  parsed_mask |= 1u << (size * 6 + face * 2 + hint);
 return real->style_doc_parse(e, text, n, d, g);
}
static int w_layout(struct ub_st_engine *e, const struct ub_st_style *s, const char *t, struct ub_st_layout **l) {
 laid++;
 return real->text_layout(e, s, t, l);
}
/* blank_from: renders from this style on (1-based count of parsed styles) come out without a visible pixel; a
 * nonzero render_rc makes every render fail with it */
static unsigned blank_from;
static int render_rc;
static int w_render(struct ub_st_engine *e, const struct ub_st_layout *l, struct ub_st_surface *s, const struct ub_st_render_opts *o,
                    struct ub_st_rect *reg, uint32_t cap, uint32_t *n) {
 int rc = real->frame_render(e, l, s, o, reg, cap, n);
 if (render_rc) return render_rc;
 if (!rc && blank_from && parsed >= blank_from)
  for (int32_t y = 0; y < s->height; y++) memset(s->pixels + (size_t)y * (size_t)s->stride, 0, (size_t)s->width * 4u);
 return rc;
}

struct verdict { uint8_t verdict; uint16_t detail; uint32_t ft_used, heap_peak; double ms; char family[64]; };
static struct verdict check_bytes(const uint8_t *b, uint32_t n) {
 struct fc_result r;
 struct verdict v;
 uint8_t sha[32];
 struct timespec t0, t1;
 int rc;
 sha_of(b, n, sha);
 parsed = laid = parsed_mask = 0;
 clock_gettime(CLOCK_MONOTONIC, &t0);
 rc = fc_check(&wrapped, b, n, sha, &r);
 clock_gettime(CLOCK_MONOTONIC, &t1);
 CHECK(rc == 0);
 memset(&v, 0, sizeof v);
 v.verdict = rc ? 0 : r.verdict; v.detail = r.detail; v.ft_used = r.ft_used; v.heap_peak = r.heap_peak; memcpy(v.family, r.family, sizeof v.family);
 v.ms = (double)(t1.tv_sec - t0.tv_sec) * 1e3 + (double)(t1.tv_nsec - t0.tv_nsec) / 1e6;
 return v;
}
static const char *vname(uint8_t v) { return v == UB_FC_OK ? "OK" : v == UB_FC_NOT_FONT ? "NOT_FONT" : v == UB_FC_RESOURCE ? "RESOURCE" : "?"; }
static void font_ok(const char *label, const uint8_t *b, uint32_t n) {
 struct verdict v = check_bytes(b, n);
 CHECK(v.verdict == UB_FC_OK);
 CHECK(parsed == 12 && parsed_mask == 0xfffu && laid == 12u * FC_LINES);   /* every style, every line */
 CHECK(v.ft_used <= (2u << 20));
 printf("fontcheck_test %s: %s (step %u, code %u), %u bytes, family \"%s\", FreeType %u bytes after the renders, heap peak %u bytes, %.0f ms\n",
        label, vname(v.verdict), v.detail >> 8, v.detail & 255u, n, v.family, v.ft_used, v.heap_peak, v.ms);
}

int main(int argc, char **argv) {
 uint8_t *ttf, *otf, *big = 0, *var = 0, *m;
 uint32_t ttf_n = 0, otf_n = 0, big_n = 0, var_n = 0, seed = 12345, it, ok = 0;
 struct verdict v;
 if (argc < 3) { printf("usage: fontcheck_test <ttf> <otf> [<big cjk>|-] [<variable>|-]\n"); return 2; }
 real = ub_subtext_get_api(UB_SUBTEXT_ABI);
 wrapped = *real; wrapped.style_doc_parse = w_parse; wrapped.text_layout = w_layout; wrapped.frame_render = w_render;
 ttf = slurp(argv[1], &ttf_n); otf = slurp(argv[2], &otf_n);
 if (argc > 3 && strcmp(argv[3], "-")) { big = slurp(argv[3], &big_n); CHECK(big && big_n >= (10u << 20) && big_n <= UB_UF_FILE_MAX); }
 if (argc > 4 && strcmp(argv[4], "-")) { var = slurp(argv[4], &var_n); CHECK(var != 0); }
 CHECK(ttf && otf);
 if (!ttf || !otf) return 1;
 order(ttf, ttf_n);
 printf("fontcheck_test order: %u calls in the designed order; each setup and sandbox call failing alone ends with 71 and no record; a wrong library digest is never loaded; a fatal signal ends with 70\n", (unsigned)WANT_N);
 font_ok("TrueType", ttf, ttf_n);
 font_ok("CFF OpenType", otf, otf_n);
 if (big) font_ok("large CJK", big, big_n); else printf("fontcheck_test large CJK: SKIPPED (no font given)\n");
 if (var) font_ok("variable", var, var_n); else printf("fontcheck_test variable: SKIPPED (no font given)\n");
 /* truncated and random bytes: not a font */
 v = check_bytes(ttf, ttf_n / 3); CHECK(v.verdict == UB_FC_NOT_FONT);
 m = malloc(65536);
 for (it = 0; it < 65536; it++) { seed = seed * 1103515245u + 12345u; m[it] = (uint8_t)(seed >> 16); }
 v = check_bytes(m, 65536); CHECK(v.verdict == UB_FC_NOT_FONT);
 free(m);
 /* a style whose every line draws nothing (the 12th: 120 px, oblique, light): NOT_FONT; a render the library
  * refuses for memory: RESOURCE, any other refusal: NOT_FONT */
 blank_from = 12; v = check_bytes(ttf, ttf_n); blank_from = 0;
 CHECK(v.verdict == UB_FC_NOT_FONT && v.detail >> 8 == UB_FC_D_BLANK && parsed == 12);
 render_rc = UB_ST_ENOMEM; v = check_bytes(ttf, ttf_n); CHECK(v.verdict == UB_FC_RESOURCE && v.detail >> 8 == UB_FC_D_RENDER);
 render_rc = UB_ST_EINVAL; v = check_bytes(ttf, ttf_n); CHECK(v.verdict == UB_FC_NOT_FONT && v.detail >> 8 == UB_FC_D_RENDER);
 render_rc = 0;
 /* the corrupted copies: every one a verdict, never a crash */
 m = malloc(ttf_n);
 seed = 12345;
 for (it = 0; it < 120; it++) {
  uint32_t len = ttf_n, flips = 1 + it % 24, f;
  memcpy(m, ttf, ttf_n);
  for (f = 0; f < flips; f++) { seed = seed * 1103515245u + 12345u; m[(seed >> 8) % ttf_n] ^= (uint8_t)(seed >> 3 | 1); }
  if (it % 5 == 4) len = 12 + (seed >> 4) % (ttf_n - 12);
  v = check_bytes(m, len);
  CHECK(v.verdict == UB_FC_OK || v.verdict == UB_FC_NOT_FONT || v.verdict == UB_FC_RESOURCE);
  ok += v.verdict == UB_FC_OK;
 }
 free(m);
 printf("fontcheck_test fonts: truncated and random bytes NOT_FONT; a style drawing nothing NOT_FONT; a render refused for memory RESOURCE, otherwise NOT_FONT; %u of 120 corrupted copies passed, none crashed\n", ok);
 free(ttf); free(otf); free(big); free(var);
 printf(fails ? "fontcheck_test FAILED (%d)\n" : "fontcheck_test passed%.0d\n", fails);
 return fails != 0;
}
