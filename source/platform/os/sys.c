#define _GNU_SOURCE
#include "sys.h"
#include "linux44.h"
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <string.h>
#include <sys/syscall.h>
#include <unistd.h>
#include <signal.h>
#include <stdlib.h>
#include <sys/resource.h>

/* The 4.4 calls themselves (linux44.h): fixed structures, no allocation, the same
 * code in the helper and its ARM tests; the x86-64 host tests get the host's calls.
 * The file-system helpers are fs.c's (sys.h declares them through fs.h). */
void ub_now(struct timespec *t){
 struct ub_ktime32 k={0,0};
 ub_k_clock_gettime(CLOCK_MONOTONIC,&k);
 t->tv_sec=k.sec;t->tv_nsec=k.nsec;
}
void ub_sleep_ms(unsigned ms){
 struct ub_ktime32 k={(int32_t)(ms/1000),(int32_t)(ms%1000)*1000000},rest;
 while(ub_k_nanosleep(&k,&rest)&&errno==EINTR)k=rest;
}
unsigned long long ub_now_ms(void){struct timespec t;ub_now(&t);return (unsigned long long)t.tv_sec*1000+(unsigned long long)t.tv_nsec/1000000;}

int ub_child_wait_init(void){
 struct sigaction action;sigset_t child;
 memset(&action,0,sizeof action);action.sa_handler=SIG_DFL;sigemptyset(&action.sa_mask);
 sigemptyset(&child);sigaddset(&child,SIGCHLD);
 return sigaction(SIGCHLD,&action,0)||sigprocmask(SIG_UNBLOCK,&child,0)?-1:0;
}
int ub_close_inherited(void){
 struct ub_dir d;const char *name;int incomplete=1;
 if(!ub_dir_open(&d,"/proc/self/fd")){
  while((name=ub_dir_next(&d)))if(name[0]>='0'&&name[0]<='9'){
   int fd=atoi(name);if(fd>2&&fd!=d.fd)close(fd);
  }
  incomplete=d.err!=0;ub_dir_close(&d);
 }
 if(incomplete){
  struct rlimit lim;
  if(getrlimit(RLIMIT_NOFILE,&lim)||lim.rlim_max==RLIM_INFINITY||lim.rlim_max>1048576)return -1;
  for(rlim_t fd=3;fd<lim.rlim_max;fd++)close((int)fd);
 }
 return 0;
}
int ub_child_sanitize(unsigned keep_stdio){
 struct sigaction action;sigset_t none;int nul;
 memset(&action,0,sizeof action);action.sa_handler=SIG_DFL;sigemptyset(&action.sa_mask);
 for(int sig=1;sig<NSIG;sig++)sigaction(sig,&action,0);
 sigemptyset(&none);if(sigprocmask(SIG_SETMASK,&none,0)||ub_close_inherited())return -1;
 nul=open("/dev/null",O_RDWR);if(nul<0)return -1;
 for(int fd=0;fd<3;fd++)if(!(keep_stdio&(1u<<fd))||fcntl(fd,F_GETFD)<0){
  if(fd!=nul&&dup2(nul,fd)<0){if(nul>2)close(nul);return -1;}
 }
 if(nul>2)close(nul);
 return 0;
}
