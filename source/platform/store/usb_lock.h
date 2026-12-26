/* The boot's one USB lock inode holds two bytes: F (offset 0), a change failed, and P (offset 1), a change is in progress.
 * Only the LOCK_EX owner that set P clears it. F may be set without LOCK_EX and is never cleared, so write one byte at a time. */
#ifndef UB_USB_LOCK_H
#define UB_USB_LOCK_H
#include <stddef.h>
#include <stdint.h>
#include <errno.h>
#include <sys/types.h>
extern ssize_t ub_mark_read(int, void *, size_t, long long) __asm__("pread64");
extern ssize_t ub_mark_write(int, const void *, size_t, long long) __asm__("pwrite64");
enum ub_usb_mark { UB_USB_ERROR = -1, UB_USB_CLEAN, UB_USB_FAILED, UB_USB_PENDING, UB_USB_VIRGIN };
static inline int ub_usb_mark(int fd) {
 uint8_t b[3];
 long n;
 do { n = ub_mark_read(fd, b, sizeof b, 0); } while (n < 0 && errno == EINTR);
 if (!n) return UB_USB_VIRGIN;
 if (n != 2 || b[0] > 1 || b[1] > 1) return UB_USB_ERROR;
 return b[0] ? UB_USB_FAILED : b[1] ? UB_USB_PENDING : UB_USB_CLEAN;
}
static inline int ub_usb_clear(int fd) {
 int m = ub_usb_mark(fd);
 return m == UB_USB_CLEAN || m == UB_USB_VIRGIN;
}
static inline int ub_usb_byte(int fd, int offset, uint8_t value) {
 long n;
 do { n = ub_mark_write(fd, &value, 1, offset); } while (n < 0 && errno == EINTR);
 return n == 1 ? 0 : -1;
}
static inline int ub_usb_pending(int fd, int on) { return ub_usb_byte(fd, 1, (uint8_t)on); }
static inline int ub_usb_failed(int fd) { return ub_usb_byte(fd, 0, 1); }
static inline int ub_usb_ready(int fd) { /* LOCK_EX held, before any writable SFTP handle */
 int m = ub_usb_mark(fd);
 if (m == UB_USB_VIRGIN && !ub_usb_pending(fd, 0)) m = ub_usb_mark(fd);
 return m == UB_USB_CLEAN;
}
#endif
