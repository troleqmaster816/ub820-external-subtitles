/* The process side of a Helper server that runs Dropbear in engage ([ssh] features/ssh/module.c,
 * [sftp] features/sftp/module.c): one definition of how its programs are written to RAM, started,
 * reaped and recognised. Engage's one thread; nothing here waits (children are reaped with WNOHANG).
 * Included by the module source after platform/supervisor/ub.h. */
#ifndef UB_PLATFORM_SSH_PROC_H
#define UB_PLATFORM_SSH_PROC_H
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <unistd.h>

static inline void ub_ssh_wipe(void *data,size_t size){volatile unsigned char *p=data;while(size--)*p++=0;}
/* Child side of every program started here. The helper is started from inside a player process: its
 * signal mask and ignored signals came from there and survive exec, and it holds files such as its
 * single-instance lock. None of that may reach dropbear and, through it, every session. */
__attribute__((noreturn)) static inline void ub_ssh_clean_exec(char *const argv[],int keep_stderr){
 if(ub_child_sanitize(keep_stderr?4u:0u))_exit(126);
 umask(022); /* Normal session default. */
 execv(argv[0],argv);_exit(127);
}
/* A child ended without waiting: reaped by pid with WNOHANG; a pid that is not our child (ECHILD)
 * is dropped, never signalled. 1 gone (*pid = 0, *status its status or -1), 0 still running. */
static inline int ub_ssh_child_gone(pid_t *pid,int *status){
 pid_t r;int st=0;
 if(*pid<=0){*pid=0;return 1;}
 do{r=waitpid(*pid,&st,WNOHANG);}while(r<0&&errno==EINTR);
 if(r==*pid||(r<0&&errno==ECHILD)){if(status)*status=r==*pid?st:-1;*pid=0;return 1;}
 return 0;
}
/* Replaces path with data as one complete file (path.new, then rename): an old session may still
 * have the old executable mapped. The parents are private managed directories. 0 done. */
static inline int ub_ssh_write_blob(const char *path,const unsigned char *data,size_t size,int mode){
 char temp[160];int fd,rc=0;size_t done=0;ssize_t n;
 if(snprintf(temp,sizeof temp,"%s.new",path)>=(int)sizeof temp)return -1;
 unlink(temp);fd=open(temp,O_WRONLY|O_CREAT|O_EXCL|O_NOFOLLOW|O_CLOEXEC,mode);
 if(fd<0)return -1;
 while(done<size){n=write(fd,data+done,size-done);if(n<0&&errno==EINTR)continue;if(n<=0){rc=-1;break;}done+=(size_t)n;}
 if(fchmod(fd,(mode_t)mode))rc=-1;
 if(close(fd))rc=-1;
 if(rc||rename(temp,path)){unlink(temp);return -1;}
 return 0;
}
/* Forks argv with ub_ssh_clean_exec; the pid, or -1. */
static inline pid_t ub_ssh_spawn(char *const argv[],int keep_stderr){
 pid_t pid=fork();
 if(!pid)ub_ssh_clean_exec(argv,keep_stderr);
 return pid;
}
/* The LAN IPv4 address the kernel's own route choice gives (no packet is sent): 0 and a[4] in
 * display order, -1 none (no route, no interface). */
static inline int ub_ssh_local_ipv4(unsigned char a[4]){
 int s=socket(AF_INET,SOCK_DGRAM|SOCK_CLOEXEC,0),rc=-1;struct sockaddr_in sa;socklen_t al=sizeof sa;
 if(s<0)return -1;
 memset(&sa,0,sizeof sa);sa.sin_family=AF_INET;sa.sin_port=htons(53);sa.sin_addr.s_addr=inet_addr("8.8.8.8");
 if(connect(s,(struct sockaddr *)&sa,sizeof sa)==0&&getsockname(s,(struct sockaddr *)&sa,&al)==0&&sa.sin_addr.s_addr){
  uint32_t v=ntohl(sa.sin_addr.s_addr);a[0]=(unsigned char)(v>>24);a[1]=(unsigned char)(v>>16);a[2]=(unsigned char)(v>>8);a[3]=(unsigned char)v;rc=0;
 }
 close(s);
 return rc;
}
/* A pid is trusted only while it still runs the given binary: after a server ends, its number may
 * belong to a player process, which must never be signalled. */
static inline int ub_ssh_runs(pid_t pid,const char *bin){
 char path[40],exe[96];ssize_t n;size_t k=strlen(bin);
 snprintf(path,sizeof path,"/proc/%d/exe",(int)pid);
 n=readlink(path,exe,sizeof exe-1);if(n<=0)return 0;
 exe[n]=0;return !strncmp(exe,bin,k)&&(!exe[k]||exe[k]==' ');
}
/* The tracked server, without waiting: UB_SSH_ENDED it ended and is reaped (and logged); UB_SSH_LOST
 * it is not this helper's child (tracking dropped); UB_SSH_PENDING still our child, running or
 * exiting (only waitpid says it ended; an unreaped child's pid is never reused). */
enum { UB_SSH_ENDED, UB_SSH_LOST, UB_SSH_PENDING };
static inline int ub_ssh_server_poll(pid_t *pid,const char *id,const char *pidfile){
 int status;pid_t r;
 if(*pid<=0)return UB_SSH_LOST;
 do{r=waitpid(*pid,&status,WNOHANG);}while(r<0&&errno==EINTR);
 if(r<0&&errno==ECHILD){*pid=0;return UB_SSH_LOST;}
 if(r!=*pid||!(WIFEXITED(status)||WIFSIGNALED(status)))return UB_SSH_PENDING;
 if(WIFSIGNALED(status))ub_log(id,UB_ALWAYS,"dropbear PID%d ended by signal %d",(int)*pid,WTERMSIG(status));
 else ub_log(id,UB_ALWAYS,"dropbear PID%d ended with exit code %d",(int)*pid,WEXITSTATUS(status));
 *pid=0;unlink(pidfile);return UB_SSH_ENDED;
}
#endif
