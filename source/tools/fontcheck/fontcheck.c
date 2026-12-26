/* fontcheck: one user font from the stick proven in a sandbox before any stock process maps it. Engage's user-font
 * owner (features/subtitles/helper/user_fonts.h) runs one per font.
 *
 *   fontcheck v1 <library path> <library sha256: 64 lower-case hex> <seq> <k>
 *   fd 0: the font (a regular file, read-only); fd 1: the report; no other descriptor is used.
 *   exit 0: one 192-byte record written to fd 1 (features/subtitles/model/font_index.h), its verdict OK, NOT_FONT or
 *           RESOURCE; 70 (UB_UF_CHECK_EXIT_SIGNAL): a fatal signal, handled (no core, no "unhandled signal" line);
 *           71 (UB_UF_CHECK_EXIT_SETUP): a setup or sandbox step failed, no record. Any other end (the alarm, a
 *           kill, a limit) has no record either. The owner reads the record only after it reaped this process
 *           with exit 0, and only for (seq, k) and the staged file's inode, device and size.
 *
 * Order (fail closed: every step that fails ends with 71, nothing runs unsandboxed):
 *   1. not dumpable, RLIMIT_CORE 0, the fatal-signal handlers on their own stack;
 *   2. the library: the file at the path, its SHA-256 over the descriptor equal to argv (the very bytes TEXT maps),
 *      dlopen of /proc/self/fd/<n> (TEXT's method), ub_subtext_get_api, then the descriptor closed;
 *   3. alarm (a bound that holds after engage died), RLIMIT_AS;
 *   4. chroot into the empty UB_UF_JAIL_DIR, chdir /, setgroups(0), setresgid and setresuid to UB_UF_CHECK_UID,
 *      no new privileges, not dumpable again (a credential change resets it), each read back;
 *   5. only now the font: fstat of fd 0 (a regular file of 1..UB_UF_FILE_MAX bytes), mapped read-only, its SHA-256,
 *      registered exactly as TEXT registers it (borrowed, family user:<id>) in an engine with TEXT's limits
 *      (engines/text_limits.h), laid out and drawn on the preview's canvas at 63 and 120 px, in regular,
 *      synthetic bold and oblique, with native and light hinting, over TEXT's warm set plus Latin-1, Greek and
 *      Cyrillic; each drawing must put visible pixels in its box. ENOMEM/ELIMIT from the library: RESOURCE; any
 *      other refusal: NOT_FONT.
 * After its chroot it opens nothing; it never touches the stick, the bus or libufs.
 *
 * Builds (tools/fontcheck/fontcheck_build.py): the ARM program against the player's ld, libc and libdl 2.20 with
 * its own _start through __libc_start_main (stdio, malloc and dlopen need an initialised libc), BIND_NOW (every
 * symbol bound before the chroot). Test builds only: UB_FONTCHECK_TEST (the host: every OS call through the test's
 * table, the library linked in), UB_FONTCHECK_TEST_NODROP (ARM under qemu as an unprivileged user: chroot,
 * setgroups, setres*id and RLIMIT_AS skipped, everything else as in production; argv[6] "crash" faults after the
 * handlers are in place). The production program has neither: no flag, no environment variable changes it. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE   /* setresuid, getresuid, struct stat64 */
#endif
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <stdlib.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <unistd.h>
#include <dlfcn.h>
#include <grp.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/types.h>
#include "lib/subtext/include/ub_subtext.h"
#include "features/subtitles/model/font_index.h"
#include "features/subtitles/engines/text_limits.h"
#include "platform/os/sha256.h"

#if defined(UB_FONTCHECK_TEST) && defined(UB_FONTCHECK_TEST_NODROP)
#error "one test build at a time"
#endif

/* ---- the OS calls, one table (the host test replaces it) ------------------------------------------------------ */
struct fc_stat { uint64_t size, ino, dev; int regular; };
struct fc_os {
 int (*prctl)(int option, unsigned long a, unsigned long b);
 int (*setrlimit)(int resource, unsigned long value);
 int (*sigaltstack)(void *stack, size_t bytes);
 int (*sigaction)(int sig, void (*handler)(int));
 int (*open_ro)(const char *path);
 long (*read)(int fd, void *buf, size_t n);
 int (*close)(int fd);
 void *(*dlopen)(const char *path);
 void *(*dlsym)(void *h, const char *name);
 unsigned (*alarm)(unsigned s);
 int (*chroot)(const char *path);
 int (*chdir)(const char *path);
 int (*setgroups0)(void);
 int (*setresgid)(unsigned g);
 int (*setresuid)(unsigned u);
 int (*getresuid)(unsigned *r, unsigned *e, unsigned *s);
 int (*getresgid)(unsigned *r, unsigned *e, unsigned *s);
 int (*fstat)(int fd, struct fc_stat *st);
 void *(*map)(int fd, size_t n);
 long (*write)(int fd, const void *b, size_t n);
 void (*exit_)(int code);
};

#ifndef UB_FONTCHECK_TEST
/* the player's libc 2.20 exports the 64-bit fstat as __fxstat64 (no fstat symbol) */
extern int __fxstat64(int ver, int fd, struct stat64 *st);
static int os_prctl(int o, unsigned long a, unsigned long b) { return prctl(o, a, b, 0ul, 0ul); }
static int os_setrlimit(int r, unsigned long v) { struct rlimit l; l.rlim_cur = l.rlim_max = v; return setrlimit(r, &l); }
static int os_sigaltstack(void *p, size_t n) { stack_t s; memset(&s, 0, sizeof s); s.ss_sp = p; s.ss_size = n; return sigaltstack(&s, 0); }
static int os_sigaction(int sig, void (*h)(int)) {
 struct sigaction a; memset(&a, 0, sizeof a); a.sa_handler = h; a.sa_flags = SA_ONSTACK | SA_RESETHAND; sigfillset(&a.sa_mask);
 return sigaction(sig, &a, 0);
}
static int os_open_ro(const char *p) { return open(p, O_RDONLY | O_CLOEXEC | O_NOFOLLOW); }
static long os_read(int fd, void *b, size_t n) { return (long)read(fd, b, n); }
static void *os_dlopen(const char *p) { return dlopen(p, RTLD_NOW | RTLD_LOCAL); }
static int os_setgroups0(void) { return setgroups(0, 0); }
static int os_setresgid(unsigned g) { return setresgid(g, g, g); }
static int os_setresuid(unsigned u) { return setresuid(u, u, u); }
static int os_getresuid(unsigned *r, unsigned *e, unsigned *s) { uid_t a, b, c; int rc = getresuid(&a, &b, &c); *r = a; *e = b; *s = c; return rc; }
static int os_getresgid(unsigned *r, unsigned *e, unsigned *s) { gid_t a, b, c; int rc = getresgid(&a, &b, &c); *r = a; *e = b; *s = c; return rc; }
static int os_fstat(int fd, struct fc_stat *st) {
 struct stat64 s;
 if (__fxstat64(3 /* _STAT_VER_LINUX */, fd, &s)) return -1;
 st->size = (uint64_t)s.st_size; st->ino = (uint64_t)s.st_ino; st->dev = (uint64_t)s.st_dev; st->regular = S_ISREG(s.st_mode);
 return 0;
}
static void *os_map(int fd, size_t n) { void *m = mmap(0, n, PROT_READ, MAP_PRIVATE, fd, 0); return m == MAP_FAILED ? 0 : m; }
static long os_write(int fd, const void *b, size_t n) { return (long)write(fd, b, n); }
static void os_exit(int code) { _exit(code); }
static const struct fc_os fc_os_real = {
 os_prctl, os_setrlimit, os_sigaltstack, os_sigaction, os_open_ro, os_read, close, os_dlopen, dlsym, alarm, chroot, chdir,
 os_setgroups0, os_setresgid, os_setresuid, os_getresuid, os_getresgid, os_fstat, os_map, os_write, os_exit
};
static const struct fc_os *OS = &fc_os_real;
#else
static const struct fc_os *OS;   /* the test's */
#endif

/* ---- fatal signals: one async-signal-safe exit, on its own stack ---------------------------------------------- */
static void fc_fatal(int sig) { (void)sig; OS->exit_(UB_UF_CHECK_EXIT_SIGNAL); }
static const int fc_fatal_signals[] = {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT, SIGSYS};
static uint8_t fc_altstack[16384];
static int fc_handlers(void) {
 if (OS->sigaltstack(fc_altstack, sizeof fc_altstack)) return -1;
 for (size_t i = 0; i < sizeof fc_fatal_signals / sizeof fc_fatal_signals[0]; i++)
  if (OS->sigaction(fc_fatal_signals[i], fc_fatal)) return -1;
 return 0;
}

/* ---- arguments ------------------------------------------------------------------------------------------------ */
struct fc_args { const char *lib; uint8_t sha[32]; uint32_t seq; uint8_t k; };
static int fc_hexval(char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1; }
static int fc_u32(const char *s, uint32_t max, uint32_t *out) {
 uint64_t v = 0;
 if (!s || !*s || (s[0] == '0' && s[1])) return -1;
 for (; *s; s++) { if (*s < '0' || *s > '9') return -1; v = v * 10u + (uint64_t)(*s - '0'); if (v > max) return -1; }
 *out = (uint32_t)v;
 return 0;
}
static int fc_args(int argc, char **argv, struct fc_args *a) {
 uint32_t k;
#ifdef UB_FONTCHECK_TEST_NODROP
 if (argc != 6 && !(argc == 7 && !strcmp(argv[6], "crash"))) return -1;
#else
 if (argc != 6) return -1;
#endif
 if (strcmp(argv[1], "v1") || argv[2][0] != '/' || strlen(argv[3]) != 64u) return -1;
 for (unsigned i = 0; i < 32; i++) {
  int h = fc_hexval(argv[3][2 * i]), l = fc_hexval(argv[3][2 * i + 1]);
  if (h < 0 || l < 0) return -1;
  a->sha[i] = (uint8_t)(h << 4 | l);
 }
 if (fc_u32(argv[4], 0xffffffffu, &a->seq) || fc_u32(argv[5], 255u, &k)) return -1;
 a->lib = argv[2]; a->k = (uint8_t)k;
 return 0;
}

/* ---- SHA-256 to bytes ------------------------------------------------------------------------------------------- */
static void fc_sha_end(struct ub_sha256 *s, uint8_t out[32]) {
 char hex[65];
 ub_sha256_end(s, hex);
 for (unsigned i = 0; i < 32; i++) out[i] = (uint8_t)(fc_hexval(hex[2 * i]) << 4 | fc_hexval(hex[2 * i + 1]));
}

/* ---- the library: the file's bytes, then dlopen through the descriptor ----------------------------------------- */
static uint8_t fc_buf[65536];
static const struct ub_subtext_api *fc_library(const struct fc_args *a) {
 const struct ub_subtext_api *(*get)(uint32_t) = 0;
 const struct ub_subtext_api *api = 0;
 struct ub_sha256 s;
 uint8_t got[32];
 char path[32];
 void *h;
 long n;
 int fd = OS->open_ro(a->lib), i;
 if (fd < 0) return 0;
 ub_sha256_init(&s);
 while ((n = OS->read(fd, fc_buf, sizeof fc_buf)) != 0) {
  if (n < 0) { if (errno == EINTR) continue; OS->close(fd); return 0; }
  ub_sha256_feed(&s, fc_buf, (size_t)n);
 }
 fc_sha_end(&s, got);
 if (memcmp(got, a->sha, 32)) { OS->close(fd); return 0; }
 /* "/proc/self/fd/<n>" without printf */
 memcpy(path, "/proc/self/fd/", 14);
 {
  char d[12]; int m = 0; unsigned v = (unsigned)fd;
  do { d[m++] = (char)('0' + v % 10u); v /= 10u; } while (v);
  for (i = 0; i < m; i++) path[14 + i] = d[m - 1 - i];
  path[14 + m] = 0;
 }
 h = OS->dlopen(path);
 if (h) {
  *(void **)(void *)&get = OS->dlsym(h, "ub_subtext_get_api");
  if (get && (api = get(UB_SUBTEXT_ABI)) &&
      api->size < offsetof(struct ub_subtext_api, text_layout_ex) + sizeof api->text_layout_ex) api = 0;
 }
 if (OS->close(fd)) return 0;
 return api;
}

/* ---- the check proper (also run alone by the host test) -------------------------------------------------------- */
/* TEXT's warm set (text_mode.h), then Latin-1, Greek and Cyrillic letters; one layout per line */
static const char *const fc_lines[] = {
 "ABCDEFGHIJKLMNOPQRSTUVWXYZ abcdefghijklmnopqrstuvwxyz 0123456789",
 "\xc4\x84\xc4\x86\xc4\x98\xc5\x81\xc5\x83\xc3\x93\xc5\x9a\xc5\xb9\xc5\xbb \xc4\x85\xc4\x87\xc4\x99\xc5\x82\xc5\x84\xc3\xb3\xc5\x9b\xc5\xba\xc5\xbc"
 " .,;:!?'\"-()[]%&/\xe2\x80\x93\xe2\x80\x94\xe2\x80\xa6\xe2\x80\x9e\xe2\x80\x9d",
 "<i>ABCDEFGHIJKLMNOPQRSTUVWXYZ abcdefghijklmnopqrstuvwxyz 0123456789 "
 "\xc4\x85\xc4\x87\xc4\x99\xc5\x82\xc5\x84\xc3\xb3\xc5\x9b\xc5\xba\xc5\xbc .,;:!?-</i>",
 "\xc3\x80\xc3\x81\xc3\x82\xc3\x83\xc3\x84\xc3\x85\xc3\x86\xc3\x87\xc3\x88\xc3\x89\xc3\x8a\xc3\x8b\xc3\x8c\xc3\x8d\xc3\x8e\xc3\x8f"
 "\xc3\x91\xc3\x92\xc3\x94\xc3\x95\xc3\x96\xc3\x98\xc3\x99\xc3\x9a\xc3\x9b\xc3\x9c\xc3\x9d\xc3\x9f "
 "\xc3\xa0\xc3\xa1\xc3\xa2\xc3\xa3\xc3\xa4\xc3\xa5\xc3\xa6\xc3\xa7\xc3\xa8\xc3\xa9\xc3\xaa\xc3\xab\xc3\xb1\xc3\xb6\xc3\xb8\xc3\xbc\xc3\xbf",
 "\xce\x91\xce\x92\xce\x93\xce\x94\xce\x95\xce\x96\xce\x97\xce\x98\xce\x9b\xce\x9e\xce\xa0\xce\xa3\xce\xa6\xce\xa8\xce\xa9 "
 "\xce\xb1\xce\xb2\xce\xb3\xce\xb4\xce\xb5\xce\xb6\xce\xb7\xce\xb8\xce\xbb\xce\xbe\xcf\x80\xcf\x83\xcf\x82\xcf\x86\xcf\x88\xcf\x89",
 "\xd0\x90\xd0\x91\xd0\x92\xd0\x93\xd0\x94\xd0\x95\xd0\x96\xd0\x97\xd0\x98\xd0\x99\xd0\x9b\xd0\x9f\xd0\xa4\xd0\xa6\xd0\xa8\xd0\xa9\xd0\xaf "
 "\xd0\xb0\xd0\xb1\xd0\xb2\xd0\xb3\xd0\xb4\xd0\xb5\xd0\xb6\xd0\xb7\xd0\xb8\xd0\xb9\xd0\xbb\xd0\xbf\xd1\x84\xd1\x86\xd1\x88\xd1\x89\xd1\x8f",
};
#define FC_LINES (sizeof fc_lines / sizeof fc_lines[0])
/* the drawings: size x face x hinting */
static const unsigned fc_sizes[] = {63u, 120u};
static const char *const fc_faces[] = {"", "font.weight = 700\n", "font.italic = on\n"};
static const char *const fc_hinting[] = {"native", "light"};
#define FC_CANVAS_W 1920
#define FC_CANVAS_H 1080

struct fc_result { uint8_t verdict; uint16_t detail; uint32_t ft_used, heap_peak; char family[UB_FC_FAMILY_BYTES], style[UB_FC_STYLE_BYTES]; };
static uint8_t fc_class(int rc) { return rc == UB_ST_ENOMEM || rc == UB_ST_ELIMIT ? UB_FC_RESOURCE : UB_FC_NOT_FONT; }
static int fc_verdict(struct fc_result *r, uint8_t verdict, unsigned step, int rc) {
 r->verdict = verdict; r->detail = (uint16_t)(step << 8 | ((unsigned)(rc < 0 ? -rc : rc) & 0xffu));
 return 0;
}
static size_t fc_cat(char *o, size_t at, size_t cap, const char *s) { while (*s && at + 1u < cap) o[at++] = *s++; o[at] = 0; return at; }
static int fc_style(const struct ub_subtext_api *A, struct ub_st_engine *e, const char *family, unsigned size, unsigned face,
                    unsigned hint, struct ub_st_style **out) {
 static const struct ub_st_native_attrs native = {sizeof native, 0, 0, 122, 0, 255, 0};
 char cfg[512], num[12];
 struct ub_st_style_doc *doc = 0;
 size_t n = 0;
 int m = 0, rc;
 unsigned v = size;
 do { num[m++] = (char)('0' + v % 10u); v /= 10u; } while (v);
 n = fc_cat(cfg, n, sizeof cfg, "[style]\nrender.backend = ft213\nlayout.geometry = canvas\nfont.size_mode = fixed\nfont.size = ");
 while (m) { char c[2] = {num[--m], 0}; n = fc_cat(cfg, n, sizeof cfg, c); }
 n = fc_cat(cfg, n, sizeof cfg, "px\nfont.family = ");
 n = fc_cat(cfg, n, sizeof cfg, family);
 n = fc_cat(cfg, n, sizeof cfg, "\nrender.hinting = ");
 n = fc_cat(cfg, n, sizeof cfg, fc_hinting[hint]);
 n = fc_cat(cfg, n, sizeof cfg, "\n");
 n = fc_cat(cfg, n, sizeof cfg, fc_faces[face]);
 if ((rc = A->style_doc_parse(e, cfg, (uint32_t)n, &doc, 0))) return rc;
 rc = A->style_resolve(e, doc, UB_ST_PROFILE_SDR, &native, out);
 A->style_doc_free(doc);
 return rc;
}
/* One drawing, as the preview draws (text_mode.h's preview): the layout's regions joined, clipped to the canvas,
 * rendered cleared at their origin. 1 visible pixels drawn; 0 nothing visible (a line of a script the font lacks
 * draws its empty boxes: no region, or no visible pixel); -1 a refusal, the step's verdict set. */
static int fc_draw(const struct ub_subtext_api *A, struct ub_st_engine *e, const struct ub_st_style *s, const char *text,
                   struct fc_result *r) {
 struct ub_st_layout *l = 0;
 struct ub_st_rect reg[UB_ST_MAX_REGIONS], box, out[UB_ST_MAX_REGIONS];
 uint32_t nreg = 0, nout = 0, k;
 uint8_t *pix = 0;
 int rc = A->text_layout(e, s, text, &l), seen = 0;
 if (rc) {
  /* on the screen's canvas a failing styled layout is retried as Classic, which this engine has no font for: the
   * styled path's own answer on a canvas without that retry (4K at half scale: the same pixel sizes) */
  struct ub_st_layout_opts o;
  struct ub_st_layout *l2 = 0;
  memset(&o, 0, sizeof o); o.size = sizeof o; o.canvas_w = 2 * FC_CANVAS_W; o.canvas_h = 2 * FC_CANVAS_H; o.scale_q16 = 32768u;
  int rc2 = A->text_layout_ex(e, s, text, &o, &l2);
  if (!rc2) A->layout_free(l2);
  return fc_verdict(r, fc_class(rc2 ? rc2 : rc), UB_FC_D_LAYOUT, rc2 ? rc2 : rc), -1;
 }
 memset(&box, 0, sizeof box);
 if (!A->layout_regions(l, reg, UB_ST_MAX_REGIONS, &nreg) && nreg) {
  box = reg[0];
  for (k = 1; k < nreg; k++) {
   int32_t x1 = box.x + box.w > reg[k].x + reg[k].w ? box.x + box.w : reg[k].x + reg[k].w;
   int32_t y1 = box.y + box.h > reg[k].y + reg[k].h ? box.y + box.h : reg[k].y + reg[k].h;
   if (reg[k].x < box.x) box.x = reg[k].x;
   if (reg[k].y < box.y) box.y = reg[k].y;
   box.w = x1 - box.x; box.h = y1 - box.y;
  }
  if (box.x < 0) { box.w += box.x; box.x = 0; }
  if (box.y < 0) { box.h += box.y; box.y = 0; }
  if (box.x + box.w > FC_CANVAS_W) box.w = FC_CANVAS_W - box.x;
  if (box.y + box.h > FC_CANVAS_H) box.h = FC_CANVAS_H - box.y;
 }
 if (box.w <= 0 || box.h <= 0) { A->layout_free(l); return 0; }
 {
  uint32_t stride = (uint32_t)box.w * 4u;
  struct ub_st_surface surf;
  struct ub_st_render_opts ro;
  if (!(pix = malloc((size_t)stride * (uint32_t)box.h))) { A->layout_free(l); return fc_verdict(r, UB_FC_RESOURCE, UB_FC_D_RENDER, UB_ST_ENOMEM), -1; }
  surf.size = sizeof surf; surf.pixels = pix; surf.stride = (int32_t)stride; surf.width = box.w; surf.height = box.h; surf.format = UB_ST_FORMAT_ARGB32;
  ro.size = sizeof ro; ro.dst_origin_x = box.x; ro.dst_origin_y = box.y; ro.flags = UB_ST_RENDER_CLEAR;
  rc = A->frame_render(e, l, &surf, &ro, out, UB_ST_MAX_REGIONS, &nout);
  if (!rc) for (size_t i = 3; i < (size_t)stride * (uint32_t)box.h; i += 4) seen |= pix[i];   /* alpha of 0xAARRGGBB LE */
  free(pix);
 }
 A->layout_free(l);
 if (rc) return fc_verdict(r, fc_class(rc), UB_FC_D_RENDER, rc), -1;
 return seen != 0;
}
/* The font data[0..n) (its id from sha) in a fresh engine with TEXT's limits. 0 with r's verdict set; -1 a setup
 * failure of this program (no verdict: exit 71). */
static int fc_check(const struct ub_subtext_api *A, const uint8_t *data, uint32_t n, const uint8_t sha[32], struct fc_result *r) {
 struct ub_st_host host;
 struct ub_st_limits lim;
 struct ub_st_engine *e = 0;
 struct ub_st_font_opts fo;
 struct ub_st_font_info fi;
 struct ub_st_stats st;
 char id[UB_FONT_ID_HEX + 1], family[UB_FONT_FAMILY_BYTES];
 uint32_t font = 0;
 int rc, failed = 0;
 memset(r, 0, sizeof *r);
 memset(&host, 0, sizeof host); host.size = sizeof host;   /* no resolver: the player's FreeType is not used here */
 ub_text_limits(&lim);
 if ((rc = A->engine_create(&host, &lim, &e))) return rc == UB_ST_ENOMEM ? fc_verdict(r, UB_FC_RESOURCE, UB_FC_D_ENGINE, rc) : -1;
 ub_font_id_of(id, sha);
 ub_font_family_put(family, id);
 memset(&fo, 0, sizeof fo); fo.size = sizeof fo; fo.backend = UB_ST_BACKEND_FT213; fo.flags = UB_ST_FONT_BORROW; fo.family = family;
 if ((rc = A->font_add_memory(e, data, n, &fo, &font))) { fc_verdict(r, fc_class(rc), UB_FC_D_ADD, rc); A->engine_destroy(e); return 0; }
 memset(&fi, 0, sizeof fi); fi.size = sizeof fi;
 if ((rc = A->font_query_info(e, font, &fi))) { fc_verdict(r, UB_FC_NOT_FONT, UB_FC_D_INFO, rc); failed = 1; }
 for (unsigned z = 0; !failed && z < sizeof fc_sizes / sizeof fc_sizes[0]; z++)
  for (unsigned f = 0; !failed && f < sizeof fc_faces / sizeof fc_faces[0]; f++)
   for (unsigned h = 0; !failed && h < sizeof fc_hinting / sizeof fc_hinting[0]; h++) {
    struct ub_st_style *s = 0;
    if ((rc = fc_style(A, e, family, fc_sizes[z], f, h, &s))) { if (s) A->style_free(s); A->font_remove(e, font); A->engine_destroy(e); return -1; }
    int drawn = 0, d = 0;
    for (unsigned i = 0; d >= 0 && i < FC_LINES; i++) if ((d = fc_draw(A, e, s, fc_lines[i], r)) > 0) drawn = 1;
    A->style_free(s);
    /* every style must put visible pixels on the canvas: a font that draws nothing at all is no font */
    if (d < 0) failed = 1;
    else if (!drawn) { fc_verdict(r, UB_FC_NOT_FONT, UB_FC_D_BLANK, 0); failed = 1; }
   }
 memset(&st, 0, sizeof st); st.size = sizeof st;
 if (!A->engine_stats(e, &st)) { r->ft_used = st.freetype_used; r->heap_peak = st.heap_peak; }
 if (!failed) {
  fc_verdict(r, UB_FC_OK, UB_FC_D_NONE, 0);
  ub_font_ascii_put(r->family, sizeof r->family, fi.family);
  ub_font_ascii_put(r->style, sizeof r->style, fi.style);
 }
 rc = A->font_remove(e, font);   /* every layout was freed: 0, else this program is wrong */
 A->engine_destroy(e);
 return rc ? -1 : 0;
}

/* ---- the program ------------------------------------------------------------------------------------------------ */
static void fc_setup_failed(void) { OS->exit_(UB_UF_CHECK_EXIT_SETUP); }
#ifdef UB_FONTCHECK_TEST
int fc_main(int argc, char **argv);
#else
static
#endif
int fc_main(int argc, char **argv) {
 struct fc_args a;
 struct fc_stat st;
 struct fc_result res;
 struct ub_fc_record rec;
 struct ub_sha256 s;
 uint8_t out[UB_FC_RECORD_BYTES], sha[32];
 const struct ub_subtext_api *api;
 const uint8_t *map;
 /* 1 */
 if (OS->prctl(PR_SET_DUMPABLE, 0, 0) || OS->setrlimit(RLIMIT_CORE, 0) || fc_handlers()) fc_setup_failed();
 if (fc_args(argc, argv, &a)) fc_setup_failed();
#ifdef UB_FONTCHECK_TEST_NODROP
 if (argc == 7) { volatile int *nul = 0; *nul = 1; }   /* the test's fault: the handler ends it with 70 */
#endif
 /* 2 */
 if (!(api = fc_library(&a))) fc_setup_failed();
 /* 3 */
 (void)OS->alarm(UB_UF_CHECK_MS / 1000u);
#ifndef UB_FONTCHECK_TEST_NODROP
 if (OS->setrlimit(RLIMIT_AS, UB_UF_CHECK_AS)) fc_setup_failed();
 /* 4 */
 if (ub_child_enter_jail(OS->chroot,OS->chdir) || OS->setgroups0() || OS->setresgid(UB_UF_CHECK_UID) ||
     OS->setresuid(UB_UF_CHECK_UID)) fc_setup_failed();
#endif
 if (OS->prctl(PR_SET_NO_NEW_PRIVS, 1, 0) || OS->prctl(PR_SET_DUMPABLE, 0, 0) || OS->prctl(PR_GET_DUMPABLE, 0, 0) != 0) fc_setup_failed();
#ifndef UB_FONTCHECK_TEST_NODROP
 {
  unsigned r[6] = {0, 0, 0, 0, 0, 0};
  if (OS->getresuid(&r[0], &r[1], &r[2]) || OS->getresgid(&r[3], &r[4], &r[5])) fc_setup_failed();
  for (unsigned i = 0; i < 6; i++) if (r[i] != UB_UF_CHECK_UID) fc_setup_failed();
 }
#endif
 /* 5 */
 if (OS->fstat(0, &st) || !st.regular || !st.size || st.size > UB_UF_FILE_MAX) fc_setup_failed();
 memset(&rec, 0, sizeof rec);
 rec.k = a.k; rec.seq = a.seq; rec.bytes = (uint32_t)st.size; rec.ino_lo = (uint32_t)st.ino; rec.dev_lo = (uint32_t)st.dev;
 if (!(map = OS->map(0, (size_t)st.size))) {
  rec.verdict = UB_FC_RESOURCE; rec.detail = UB_FC_D_MAP << 8;
 } else {
  ub_sha256_init(&s); ub_sha256_feed(&s, map, (size_t)st.size); fc_sha_end(&s, sha);
  memcpy(rec.sha256, sha, sizeof sha);
  if (fc_check(api, map, (uint32_t)st.size, sha, &res)) fc_setup_failed();
  rec.verdict = res.verdict; rec.detail = res.detail; rec.ft_used = res.ft_used;
  memcpy(rec.family, res.family, sizeof rec.family); memcpy(rec.style, res.style, sizeof rec.style);
 }
 ub_fc_record_put(out, &rec);
 if (OS->write(1, out, sizeof out) != (long)sizeof out) fc_setup_failed();
 OS->exit_(0);
 return 0;
}

#ifndef UB_FONTCHECK_TEST
/* Entry: the C runtime through the player's own __libc_start_main (no start files of the build machine's libc). */
extern int __libc_start_main(int (*main)(int, char **, char **), int argc, char **argv, void (*init)(void), void (*fini)(void),
                             void (*rtld_fini)(void), void *stack_end);
int fc_entry(int argc, char **argv, char **envp);
int fc_entry(int argc, char **argv, char **envp) { (void)envp; return fc_main(argc, argv); }
__asm__(
 ".text\n.arm\n.align 2\n.global _start\n.type _start,%function\n"
 "_start:\n"
 " mov fp, #0\n"
 " mov lr, #0\n"
 " pop {r1}\n"            /* argc */
 " mov r2, sp\n"          /* argv */
 " push {r2}\n"           /* stack_end */
 " push {r0}\n"           /* rtld_fini from ld.so */
 " mov r3, #0\n"
 " push {r3}\n"           /* fini */
 " ldr r0, =fc_entry\n"   /* main; init in r3: none */
 " bl __libc_start_main\n"
 " udf #0\n"
 ".ltorg\n"
);
#endif
