#define _GNU_SOURCE
#include "fs.h"
#include "linux44.h"
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>

/* The 4.4 calls themselves (linux44.h): fixed structures, no allocation, the same code in the helper, its
 * ARM tests and a payload; the x86-64 host tests get the host's calls. */
static int stat_fill(int rc,const struct ub_kstat64 *k,struct ub_stat *s){
 if(rc)return -1;
 s->dev=k->dev;s->ino=k->ino;s->size=k->size;s->mtime=k->mtime;s->mode=k->mode;s->uid=k->uid;s->gid=k->gid;
 return 0;
}
int ub_stat(const char *path,struct ub_stat *s){struct ub_kstat64 k;return stat_fill(ub_k_stat(path,&k),&k,s);}
int ub_fstat(int fd,struct ub_stat *s){struct ub_kstat64 k;return stat_fill(ub_k_fstat(fd,&k),&k,s);}
static long dents(int fd,char *buf,size_t size){return ub_k_getdents64(fd,buf,size);}

#ifdef UB_HOST_TEST
/* Tests: replaces the getdents64 results (interrupted and failed reads). */
long (*ub_dir_test_dents)(int,char *,size_t);
#define DENTS(f,b,n) (ub_dir_test_dents?ub_dir_test_dents(f,b,n):dents(f,b,n))
#else
#define DENTS dents
#endif
/* linux_dirent64: d_ino 8, d_off 8, d_reclen 2, d_type 1, d_name */
int ub_dir_open(struct ub_dir *d,const char *path){d->pos=d->len=d->err=0;d->fd=open(path,O_RDONLY|O_DIRECTORY|O_CLOEXEC);if(d->fd<0){d->err=errno;return -1;}return 0;}
/* 1 and *name, 0 at the end of data, -1 on a failed read or a malformed record (an error,
 * never the end), so a scan cut short never passes for a complete one. */
int ub_dir_read(struct ub_dir *d,const char **name){
 *name=0;
 if(d->err){errno=d->err;return -1;}
 for(;;){
  if(d->pos>=d->len){
   long n=DENTS(d->fd,d->buf,sizeof d->buf);
   if(n<0&&errno==EINTR)continue;
   if(n<0){d->err=errno?errno:EIO;errno=d->err;return -1;}
   if(!n)return 0;
   d->len=(int)n;d->pos=0;
  }
  {
   char *e=d->buf+d->pos;unsigned short reclen;
   /* the header before its length, the name terminated within the record */
   if(d->len-d->pos<20){d->pos=d->len;d->err=errno=EIO;return -1;}
   memcpy(&reclen,e+16,2);
   if(reclen<20||d->pos+reclen>d->len||!memchr(e+19,0,(size_t)reclen-19)){d->pos=d->len;d->err=errno=EIO;return -1;}
   d->pos+=reclen;
   *name=e+19;return 1;
  }
 }
}
const char *ub_dir_next(struct ub_dir *d){const char *name;return ub_dir_read(d,&name)>0?name:0;}
void ub_dir_close(struct ub_dir *d){if(d->fd>=0)close(d->fd);d->fd=-1;}

ssize_t ub_read_file(const char *path,char *buf,size_t size){
 int fd=open(path,O_RDONLY|O_CLOEXEC);ssize_t n,got=0;
 if(fd<0||!size){if(fd>=0)close(fd);return -1;}
 /* A failed read is not the end of the file: a truncated /proc/modules or
  * maps would read as "absent". Interrupted reads are repeated. */
 while((size_t)got<size-1){
  n=read(fd,buf+got,size-1-(size_t)got);
  if(n<0&&errno==EINTR)continue;
  if(n<0){int saved=errno;close(fd);buf[0]=0;errno=saved;return -1;}
  if(!n)break;
  got+=n;
 }
 close(fd);buf[got]=0;return got;
}
