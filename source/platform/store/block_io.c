/* libufs 1.82/1.85, confirmed: 0x283893fc accepts short reads into shared
 * FAT and bitmap windows, 0x2838a220 accepts short writes. Keep partial
 * reads private. Ordinary pipes and RAM files retain POSIX semantics. */
#define _GNU_SOURCE
#include <errno.h>
#include <string.h>
#include <sys/syscall.h>
#include <sys/stat.h>
#include <unistd.h>
#include "platform/os/linux44.h"
#include "platform/store/writer.h"

static int block(int fd) {
 struct ub_kstat64 st;
 if (ub_k_fstat(fd,&st)) return -1;
 return S_ISBLK(st.mode);
}
static ssize_t failed(void) {
 ub_writer_io()->failed = 1;
 errno = EIO;
 return -1;
}
ssize_t read(int fd, void *buf, size_t n) {
 int kind = block(fd);
 if (!kind) return syscall(SYS_read,fd,buf,n);
 if (kind < 0) return failed();
 struct ub_block_io *io = ub_writer_io();
 for (size_t at=0; at<n;) {
  size_t part = n-at < sizeof io->bytes ? n-at : sizeof io->bytes;
  if (syscall(SYS_read,fd,io->bytes,part) != (long)part) return failed();
  memcpy((uint8_t *)buf+at,io->bytes,part);
  at += part;
 }
 return (ssize_t)n;
}
ssize_t write(int fd, const void *buf, size_t n) {
 int kind = block(fd);
 if (kind < 0) return failed();
 long done = syscall(SYS_write,fd,buf,n);
 if (kind && done != (long)n) return failed();
 return done;
}
int fsync(int fd) {
 int kind = block(fd);
 if (kind < 0) return (int)failed();
 int rc = (int)syscall(SYS_fsync,fd);
 return kind && rc ? (int)failed() : rc;
}
