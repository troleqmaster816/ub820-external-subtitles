/* The exFAT directory update in libufs 1.82 and 1.85 (confirmed, 0x28383b10)
 * writes the original span at 0x28383cf0 on a shortening rename. Load that
 * span too, so no unrelated entry comes from an earlier use of the buffer.
 * Only our own private mapping, before UFS_Init and while single-threaded. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <link.h>
#include <sys/mman.h>
#include <unistd.h>
#include "platform/os/linux44.h"
#include "platform/os/sha256.h"
#include "platform/store/writer.h"

static int alone(void) {
 int fd = open("/proc/self/task", O_RDONLY | O_CLOEXEC | O_DIRECTORY);
 if (fd < 0) return 0;
 unsigned threads = 0;
 for (;;) {
  unsigned char buf[1024] __attribute__((aligned(8)));
  long n = ub_k_getdents64(fd, buf, sizeof buf);
  if (n < 0 && errno == EINTR) continue;
  if (!n) { close(fd); return threads == 1; }
  if (n < 0) break;
  for (long i = 0; i < n;) {
   if (n-i < 20) goto bad;
   unsigned len = buf[i+16] | (unsigned)buf[i+17] << 8;
   if (len < 20 || len > (unsigned)(n-i)) goto bad;
   if (buf[i+19] != '.' && ++threads > 1) goto bad;
   i += len;
  }
 }
bad:
 close(fd);
 return 0;
}
#define CODE_BYTES 614368u
struct mapping { unsigned count; uint8_t *base; };
static int find_library(struct dl_phdr_info *info, size_t size, void *ctx) {
 struct mapping *m = ctx;
 const char *path = info->dlpi_name;
 (void)size;
 if (!path) return 0;
 const char *last = strrchr(path, '/');
 if (strcmp(last ? last+1 : path, "libufs.so")) return 0;
 m->count++;
 for (unsigned i = 0; i < info->dlpi_phnum; i++) {
  const ElfW(Phdr) *ph = info->dlpi_phdr+i;
  if (ph->p_type == PT_LOAD && ph->p_flags == (PF_R|PF_X) && !ph->p_offset &&
      ph->p_filesz == CODE_BYTES && ph->p_memsz == CODE_BYTES)
   m->base = (uint8_t *)(info->dlpi_addr + ph->p_vaddr);
 }
 return 0;
}
/* At 0x28383bba r9 points to the original entry count. The byte is the
 * secondary count, and r1 is already the remainder modulo 512. The rest
 * of the expression and the writer use the same sector rounding. */
extern const unsigned char ub_span_start[], ub_span_end[];
__asm__(".pushsection .rodata\n.thumb\n.balign 2\nub_span_start:\n"
        "ldrb.w r0,[r9]\nmov r11,r1\nub_span_end:\n.popsection\n");
int ub_writer_prepare(void) {
 static const char digest[] = "98b08b16f657cc428c86d64cb12f1d6b4a0663aa5c581c1638525e1805245c39";
 static const uint8_t before[] = {0x60,0x78,0x1f,0xfa,0x81,0xfb};
 struct mapping m = {0};
 struct ub_sha256 sha;
 char hex[65];
 if (!alone() || dl_iterate_phdr(find_library,&m) || m.count != 1 || !m.base ||
     (uintptr_t)ub_span_end - (uintptr_t)ub_span_start != sizeof before) return UB_UNSUPPORTED;
 ub_sha256_init(&sha); ub_sha256_feed(&sha,m.base,CODE_BYTES); ub_sha256_end(&sha,hex);
 uint8_t *at = m.base + 0x53bba;
 if (strcmp(hex,digest) || memcmp(at,before,sizeof before)) return UB_UNSUPPORTED;
 void *page = (void *)((uintptr_t)at & ~(uintptr_t)4095);
 if (mprotect(page,4096,PROT_READ|PROT_WRITE)) return UB_UNSUPPORTED;
 memcpy(at,ub_span_start,sizeof before);
 if (mprotect(page,4096,PROT_READ|PROT_EXEC) ||
     syscall(0x0f0002,at,at+sizeof before,0) == -1 || memcmp(at,ub_span_start,sizeof before)) return UB_INDETERMINATE;
 return UB_APPLIED;
}
