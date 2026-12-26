#ifndef UB_FS_H
#define UB_FS_H
/* File-system helpers on fixed structures, without allocation (a directory read without opendir, a whole
 * small file without fopen, stat without glibc's stat symbols). They make the player's Linux 4.4 calls
 * themselves (linux44.h) and use nothing else: no 64-bit division helper, no time call. So they link into
 * engage (static glibc 2.39) and into a payload in a stock process (the player's glibc 2.20) alike; sys.h
 * declares them for engage's other code too. */
#include <stddef.h>
#include <sys/types.h>

struct ub_stat { unsigned long long dev,ino; long long size,mtime; unsigned mode,uid,gid; };
struct ub_dir { int fd,pos,len,err; char buf[4096] __attribute__((aligned(8))); };

int ub_stat(const char *path,struct ub_stat *s);
int ub_fstat(int fd,struct ub_stat *s);
/* Directory entries without opendir; names include "." and "..". */
int ub_dir_open(struct ub_dir *d,const char *path);
/* 1 and *name: the next entry; 0: the end of the directory; -1: it could not
 * be read completely (errno, also kept in d->err; every later call fails too).
 * An interrupted read is retried. Code that needs the whole list (a thread
 * scan) must treat -1 as an incomplete list. */
int ub_dir_read(struct ub_dir *d,const char **name);
/* The next name, or NULL at the end and after an error (then d->err != 0). */
const char *ub_dir_next(struct ub_dir *d);
void ub_dir_close(struct ub_dir *d);
/* Whole small file, NUL-terminated (instead of fopen); length or -1. */
ssize_t ub_read_file(const char *path,char *buf,size_t size);
#endif
