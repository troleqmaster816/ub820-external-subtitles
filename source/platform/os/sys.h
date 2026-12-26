#ifndef UB_SYS_H
#define UB_SYS_H
/* Small system helpers on fixed structures, without allocation: the monotonic clock and
 * children here, the file-system ones in fs.h (a directory read without opendir, a whole
 * small file without fopen; sys.c's own code uses them, so a link of sys.c needs fs.c).
 * They make the player's Linux 4.4 calls themselves (linux44.h). The helper's other libc calls are safe on that kernel
 * too: platform/os/linux44.c gives glibc 2.39 the 4.4 stat and clock calls and turns rseq off,
 * and build.py's linked-syscall check (linux44_check.py) fails on any other call the
 * 4.4 kernel lacks. */
#include <stddef.h>
#include <sys/types.h>
#include <time.h>
#include "fs.h"   /* ub_stat, ub_dir_*, ub_read_file: fs.c */

/* CLOCK_MONOTONIC */
void ub_now(struct timespec *t);
unsigned long long ub_now_ms(void);
void ub_sleep_ms(unsigned ms);
/* Helper owns child exit statuses, regardless of its launcher's disposition. */
int ub_child_wait_init(void);
/* Forked children must release locks even after a partial /proc/fd scan. */
int ub_close_inherited(void);
/* keep_stdio: bit 0/1/2 preserves an open stdin/stdout/stderr; others use null. */
int ub_child_sanitize(unsigned keep_stdio);
#endif
