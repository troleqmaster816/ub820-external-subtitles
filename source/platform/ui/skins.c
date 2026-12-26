/* Stock libctk 1.82 and 1.85, shape 6 only. Neither expose nor realize may see
 * a partial group. All fallible work precedes the GTK reparse. */
#include "platform/ui/theme.h"
#include "platform/os/sha256.h"
#include "platform/log/log.h"
#include "platform/os/linux44.h"
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#ifndef UB_PIXMAPS
#define UB_PIXMAPS "/usr/dtvrec/pixmaps"
#endif
#define FLAT_DIR UB_PIXMAPS "/ctk/png/"
#define BAR_DIR UB_PIXMAPS "/apl_dispsrv/png/"
enum { SURFACE, TILE, TAB };
static const char *const plates[] = {
 "btn_N_flat", "btn_D_flat", "smngbr_01_G", "smngbr_02_G", "smngbr_03_G", "smngbr_04_G",
 "smngbr_tab_nor_fcs", "smngbr_tab_bdv_fcs", "smngbr_tab_uhd_fcs", "smngbr_tab_nor_gry"
};
int ub_theme_picture(const char *name) {
 for (unsigned i = 2; i < sizeof plates / sizeof *plates; i++) {
  size_t n = strlen(plates[i]);
  if (!strncmp(name, plates[i], n) && !strcmp(name + n, ".png")) return 1;
 }
 return 0;
}
static uint32_t png_word(const unsigned char *p) {
 return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}
static uint32_t png_crc(const unsigned char *p, size_t n) {
 uint32_t c = ~0u;
 while (n--) {
  c ^= *p++;
  for (int i = 0; i < 8; i++) c = (c >> 1) ^ (0xedb88320u & (0u - (c & 1u)));
 }
 return ~c;
}
/* Only the stock indexed PNG grammar. Chunk lengths and CRCs include no native casts. */
#define PLATE_MAX 4096u
static int remap_png(unsigned char *p, size_t n, unsigned kind) {
 unsigned char *pal = 0;
 unsigned len = 0, colors = 0, data = 0, alpha = 0;
 if (n < 8 || n > PLATE_MAX || memcmp(p, "\211PNG\r\n\032\n", 8)) return -1;
 for (size_t at = 8; n - at >= 12; ) {
  unsigned size = png_word(p + at);
  unsigned char *tag = p + at + 4, *b = tag + 4;
  if (size > n - at - 12 || png_crc(tag, size + 4) != png_word(b + size)) return -1;
  if (at == 8) {
   if (memcmp(tag, "IHDR", 4) || size != 13 || b[9] != 3 || b[10] || b[11] || b[12] ||
       b[8] != (kind == SURFACE ? 1 : 8) || png_word(b) != (kind == SURFACE ? 60u : kind == TILE ? 162u : 152u) ||
       png_word(b + 4) != (kind == SURFACE ? 60u : kind == TILE ? 120u : 90u)) return -1;
   colors = 1u << b[8];
  } else if (!memcmp(tag, "PLTE", 4) && !pal && size && size <= colors * 3) {
   pal = b; len = size;
  } else if (!memcmp(tag, "tRNS", 4) && !alpha && !data && size && size <= len / 3) alpha = size;
  else if (!memcmp(tag, "IDAT", 4) && pal && size) data = 1;
  else if (!memcmp(tag, "IEND", 4) && data && !size && at + 12 == n) {
   for (unsigned i = 0; i < len; i += 3) {
    if (len - i < 3) return -1;
    unsigned char *q = pal + i;
    int r = q[0], g = q[1], blue = q[2], l = (r + g + blue) / 3;
    if (kind == TAB) { for (unsigned j = 0; j < 3; j++) q[j] = q[j] * 84 / 100; continue; }
    if (r-g > 8 || g-r > 8 || g-blue > 8 || blue-g > 8) continue;
    if (kind == TILE) {
     if (l < 0x5c || l > 0x96) continue;
     /* floor(x * 59/58) = x except at the last of the 59 levels. */
     l = 0x35 + (l - 0x5c) + (l == 0x96);
    } else if (l > 0x28) l = 0x28 + (l - 0x28) / 4;
    q[0] = q[1] = q[2] = (unsigned char)l;
   }
   uint32_t crc = png_crc(pal - 4, len + 4);
   for (unsigned i = 0; i < 4; i++) pal[len + i] = (unsigned char)(crc >> (24 - 8*i));
   return 0;
  } else return -1;
  at += size + 12;
 }
 return -1;
}
static int make_plates(const char *dir, int options) {
 char path[128];
 unsigned char buf[PLATE_MAX + 1];
 if (mkdir(dir, 0700) && errno != EEXIST) return -1;
 for (unsigned i = 0; i < (options ? sizeof plates / sizeof *plates : 2); i++) {
  unsigned kind = i < 2 ? SURFACE : i < 6 ? TILE : TAB;
  snprintf(path, sizeof path, "%s%s%s.png", i < 2 ? FLAT_DIR : BAR_DIR, plates[i], i < 2 ? "" : "_HD");
  int fd = open(path, O_RDONLY | O_CLOEXEC);
  if (fd < 0) return -1;
  ssize_t n = read(fd, buf, sizeof buf);
  if (close(fd) || n <= 0 || remap_png(buf, (size_t)n, kind)) return -1;
  for (int hd = 0; hd <= 1; hd++) {
   if (snprintf(path, sizeof path, "%s/%s%s.png", dir, plates[i], hd ? "_HD" : "") >= (int)sizeof path ||
       ub_theme_write(path, (char *)buf, (size_t)n)) return -1;
  }
 }
 return 0;
}

/* CTK_util_decode_png (0x29adba48) uses these GLL calls but continues on error.
 * The PNG description is 19 words (0x296ae5a0), width and height in words 2 and 3. */
extern void *GLL_System_Get(void), *GLL_System_CreateImageFromFile(void *, const char *);
extern int GLL_Image_GetSurfaceDescription(void *, uint32_t *), GLL_Object_Release(void *);
extern void *GLL_System_CreateSurface(void *, const uint32_t *);
extern int GLL_Image_RenderTo(void *, void *, const void *);
static void *flat_decode(const char *path, unsigned height) {
 uint32_t desc[19] = {0};
 void *sys = GLL_System_Get(), *image = sys ? GLL_System_CreateImageFromFile(sys, path) : 0, *surface = 0;
 if (!image) return 0;
 if (!GLL_Image_GetSurfaceDescription(image, desc) && desc[2] == 60 && desc[3] == height) {
  desc[0] |= 8; desc[18] = 1;
  surface = GLL_System_CreateSurface(sys, desc);
  if (surface && GLL_Image_RenderTo(image, surface, 0)) { GLL_Object_Release(surface); surface = 0; }
 }
 GLL_Object_Release(image);
 return surface;
}
#ifdef UB_HOST_TEST
extern void **ub_test_flat_slots(void);
#define flat_slots ub_test_flat_slots
#else
extern unsigned int CTK_button_get_type(void);
static void **flat_slots(void) {
 /* Thumb export, writer (0x29adcc46), reader (0x29add01a) and both PC-relative
  * slot-base literals. Compare their digest so no stock code is embedded. */
 uintptr_t base = (uintptr_t)CTK_button_get_type - 0x29adc745u;
 struct ub_sha256 sha; char hash[65];
 ub_sha256_init(&sha);
 ub_sha256_feed(&sha, (void *)(base + 0x29adcc46u), 96);
 ub_sha256_feed(&sha, (void *)(base + 0x29add01au), 96);
 ub_sha256_feed(&sha, (void *)(base + 0x29adcd00u), 4);
 ub_sha256_feed(&sha, (void *)(base + 0x29add8f4u), 4);
 ub_sha256_end(&sha, hash);
 return strcmp(hash, "0f0a32b6f8e2713b1df8b23eb986576eb4359254d85b136d1ce4c4ec3a4012cd") ? 0 : (void **)(base + 0x29b139d8u);
}
#endif
int ub_theme_switch(struct ub_theme *t, struct ub_skins *pool, const char *dir, const char *stock, int dark, int options) {
 void **s = flat_slots();
 struct ub_skins next = *pool;
 char path[128];
 struct ub_kstat64 st;
 if (!s) return -1;
 int empty = !s[2], first = !pool->stock[0];
 if (s[2] != s[9] || s[6] != s[7] || s[6] != s[11] ||
     (empty ? s[4] || s[6] || !first : !s[4] || !s[6])) return -1;
 if (first) {
  if (!dark || make_plates(dir, options)) return -1;
  if (empty) {
   next.stock[0] = flat_decode(FLAT_DIR "btn_N_flat.png", 60);
   if (!next.stock[0] || !(next.stock[1] = flat_decode(FLAT_DIR "btn_F_flat.png", 72)) ||
       !(next.stock[2] = flat_decode(FLAT_DIR "btn_D_flat.png", 60))) goto fail;
  } else { next.stock[0] = s[2]; next.stock[1] = s[4]; next.stock[2] = s[6]; }
  for (unsigned i = 0; i < 2; i++) {
   snprintf(path, sizeof path, "%s/%s.png", dir, plates[i]);
   if (!(next.dark[i] = flat_decode(path, 60))) goto fail;
  }
 } else if (s[2] != (t->dark ? pool->dark[0] : pool->stock[0]) || s[4] != pool->stock[1] ||
            s[6] != (t->dark ? pool->dark[1] : pool->stock[2])) return -1;
 if (ub_theme_apply(t, dir, stock, dark)) goto fail;
 *pool = next;
 s[2] = s[9] = dark ? next.dark[0] : next.stock[0];
 s[4] = next.stock[1];
 s[6] = s[7] = s[11] = dark ? next.dark[1] : next.stock[2];
 snprintf(path, sizeof path, "%s/active.rc", dir);
 ub_log_line(options ? "dispsrv" : "setting", "dark menus: %s->%s mtime=%u N=%p F=%p D=%p",
             empty ? "EMPTY" : dark ? "STOCK" : "DARK", dark ? "DARK" : "STOCK",
             ub_k_stat(path, &st) ? 0u : (unsigned)st.mtime, s[2], s[4], s[6]);
 return 0;
fail:
 if (first) {
  if (empty) for (unsigned i = 0; i < 3; i++) if (next.stock[i]) GLL_Object_Release(next.stock[i]);
  for (unsigned i = 0; i < 2; i++) if (next.dark[i]) GLL_Object_Release(next.dark[i]);
 }
 return -1;
}
