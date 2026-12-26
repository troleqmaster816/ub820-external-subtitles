/* LD_PRELOAD shim for the qemu run: logs every ioctl and answers those the vendor RTSC driver would
 * answer for /dev/dtvrec/rtsc/uma (a regular file here). Unknown requests on uma: logged, answered 0. */
#define _GNU_SOURCE
#define _LARGEFILE64_SOURCE
#include <dlfcn.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/ipc.h>
#include <sys/shm.h>
static int is_uma(int fd) {
 char p[64], t[256]; ssize_t n;
 snprintf(p, sizeof p, "/proc/self/fd/%d", fd);
 n = readlink(p, t, sizeof t - 1);
 if (n < 0) return 0;
 t[n] = 0;
 return strstr(t, "rtsc/uma") != 0;
}
int ioctl(int fd, unsigned long req, ...) {
 static int (*real)(int, unsigned long, void *);
 va_list ap; void *arg;
 va_start(ap, req); arg = va_arg(ap, void *); va_end(ap);
 if (!real) real = (int (*)(int, unsigned long, void *))dlsym(RTLD_NEXT, "ioctl");
 if (is_uma(fd)) {
  /* libc 2.20 exports __fxstat64, not fstat; the 64-bit form, or an image over 2 GiB has a wrong size */
  struct stat64 st; extern int __fxstat64(int, int, struct stat64 *);
  if (__fxstat64(3, fd, &st)) return -1;
  fprintf(stderr, "[shim] ioctl uma req=%#lx arg=%p\n", req, arg);
  if (req == 0x8068d10au) {                     /* RTSC "get media info" (libsdl Sdl2IoctlGetMediaInfo 0x282eacc0) */
   uint8_t *b = arg; uint64_t last = (uint64_t)(st.st_size >> 9) - 1;
   memset(b, 0, 0x68);
   *(uint32_t *)(b + 0x00) = 0x20000000u;      /* raw media kind -> SDL 0x10000 (libsdl table 0x2830d8e0) */
   memcpy(b + 0x18, &last, 8);                 /* last LBA (libsdl: param_2[6..7] = last + 1) */
   *(uint32_t *)(b + 0x38) = 512;              /* -> param_2[8] (taken as the sector size) */
   return 0;
  }
  if (req == 0x80081272u) { *(uint64_t *)arg = (uint64_t)st.st_size; return 0; }         /* BLKGETSIZE64 */
  if (req == 0x1260u) { *(unsigned long *)arg = (unsigned long)(st.st_size >> 9); return 0; } /* BLKGETSIZE */
  if (req == 0x1268u) { *(int *)arg = 512; return 0; }                                    /* BLKSSZGET */
  return 0;
 }
 return real(fd, req, arg);
}
/* The player runs libufs as root; DFAT creates its shared segment with mode 0 (shmget flags 0x600).
 * As a normal user that segment could not be attached, so the permission bits gain 0600 here. */
int shmget(key_t key, size_t size, int flags) {
 static int (*real)(key_t, size_t, int);
 if (!real) real = (int (*)(key_t, size_t, int))dlsym(RTLD_NEXT, "shmget");
 return real(key, size, flags | 0600);
}
