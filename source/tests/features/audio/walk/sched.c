/* Virtual time for the whole chain: every thread and process of a walk is a fiber of one thread; a fiber runs until it waits. Time
 * moves only when all wait. Which of several ready fibers goes on is drawn from the walk's seed, so an order can be repeated exactly. */
#define _GNU_SOURCE
#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <time.h>
#include <ucontext.h>
#include <unistd.h>
#define N 256
enum { FREE, READY, WAIT, DONE };
struct fib {
 ucontext_t c;
 int st, rt, joined, paused, pid, status, reaped, blocking, killed;
 const char *name;
 void *(*f)(void *);
 void *arg;
 struct pollfd *p;
 unsigned n;
 uint64_t due, hold;
 pthread_mutex_t *m;
 unsigned calls;
 uint64_t sec;
 void *stack;
 int fd;
};
static struct fib F[N];
static struct fib *cur;
static ucontext_t home;
static uint64_t V = 1000000000ull;
static unsigned rnd = 1;
static int nextpid = 70001;
#define STACK (1u << 20)
extern int __real_poll(struct pollfd *, nfds_t, int);
extern ssize_t __real_recvmsg(int, struct msghdr *, int);
extern int __real_kill(pid_t, int);
extern pid_t __real_waitpid(pid_t, int *, int);

static unsigned draw(void) {
 rnd = rnd * 1103515245u + 12345u;
 return rnd >> 16;
}
/* WALK_BUSY: one CPU with other work: every eighth time a thread of ordinary priority may go on, it waits up to so many ms more */
static unsigned busy;
void fib_rt(void) {
 if (cur) cur->rt = 1;
}
void fib_seed(unsigned s) {
 rnd = s * 2654435761u + 1;
 busy = getenv("WALK_BUSY") ? atoi(getenv("WALK_BUSY")) : 0;
}
static void fail(const char *w, const char *n) {
 printf("%8.3f WALK FAIL %s %s\n", V / 1e9 - 1, w, n);
 fflush(stdout);
 _exit(7);
}
static void tick(void) {
 struct fib *f = cur;
 if (!f) return;
 uint64_t s = V / 1000000000ull;
 if (f->sec != s) {
  f->sec = s;
  f->calls = 0;
 }
 if (++f->calls > 60000) fail("SPIN", f->name);
}
static void entry(unsigned i) {
 struct fib *f = F + i;
 f->f(f->arg);
 f->st = DONE;
 swapcontext(&f->c, &home);
}
int fib_start(const char *name, void *(*f)(void *), void *arg, size_t stack) {
 for (int i = 0; i < N; i++)
  if (F[i].st == FREE || (F[i].st == DONE && !F[i].pid && F[i].joined)) {
   struct fib *b = F + i;
   void *old = b->stack;
   memset(b, 0, sizeof *b);
   (void)old;
   if (!stack) stack = STACK;
   b->stack = mmap(0, stack, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
   getcontext(&b->c);
   b->c.uc_stack.ss_sp = b->stack;
   b->c.uc_stack.ss_size = stack;
   b->name = name;
   b->f = f;
   b->arg = arg;
   b->st = READY;
   b->fd = -1;
   b->joined = 1;
   makecontext(&b->c, (void (*)(void))entry, 1, i);
   return i;
  }
 fail("no fiber", name);
 return -1;
}
static int may(struct fib *f) {
 if (f->paused || f->killed) return 0;
 if (f->st == READY) return 1;
 if (f->st != WAIT) return 0;
 if (f->m) return 1;
 if (f->due <= V) return 1;
 return f->n && __real_poll(f->p, f->n, 0) > 0;
}
static int ready(struct fib *f) {
 if (!may(f)) {
  f->hold = 0;
  return 0;
 }
 if (!busy || f->rt || f->st == READY) return 1;
 if (!f->hold) f->hold = V + (draw() % 8 ? 0 : (draw() % busy) * 1000000ull);
 return f->hold <= V;
}
void fib_run(void) {
 for (;;) {
  int r[N], n = 0;
  for (int i = 0; i < N; i++)
   if (F[i].st && ready(F + i)) r[n++] = i;
  if (!n) {
   uint64_t d = UINT64_MAX;
   for (int i = 0; i < N; i++)
    if (F[i].st == WAIT && !F[i].paused && !F[i].killed) {
     uint64_t t = F[i].hold ? F[i].hold : F[i].due;
     if (t < d) d = t;
    }
   if (d == UINT64_MAX) fail("DEADLOCK", "");
   V = d;
   continue;
  }
  struct fib *f = F + r[draw() % n];
  cur = f;
  f->st = READY;
  f->hold = 0;
  int e = errno;
  swapcontext(&home, &f->c);
  errno = e;
  cur = 0;
 }
}
static void wait_(uint64_t due, struct pollfd *p, unsigned n) {
 struct fib *f = cur;
 if (!f) return;
 f->due = due;
 f->p = p;
 f->n = n;
 f->st = WAIT;
 int e = errno;
 swapcontext(&f->c, &home);
 errno = e;
 f->n = 0;
 f->m = 0;
}
double fib_now(void) { return V / 1e9; }
void fib_pause(int i, int on) { F[i].paused = on; }
int __wrap_clock_gettime(clockid_t c, struct timespec *t) {
 (void)c;
 tick();
 V += 200;
 t->tv_sec = V / 1000000000ull;
 t->tv_nsec = V % 1000000000ull;
 return 0;
}
int __wrap_nanosleep(const struct timespec *a, struct timespec *b) {
 (void)b;
 tick();
 wait_(V + (uint64_t)a->tv_sec * 1000000000ull + a->tv_nsec, 0, 0);
 return 0;
}
int __wrap_poll(struct pollfd *p, nfds_t n, int ms) {
 tick();
 int r = __real_poll(p, n, 0);
 if (r || !ms) {
  if (!(draw() & 7)) wait_(V, 0, 0);
  return r ? r : __real_poll(p, n, 0);
 }
 wait_(ms < 0 ? UINT64_MAX - 1 : V + (uint64_t)ms * 1000000ull, p, n);
 return __real_poll(p, n, 0);
}
ssize_t __wrap_recvmsg(int fd, struct msghdr *m, int fl) {
 if (!cur || !cur->blocking) return __real_recvmsg(fd, m, fl);
 for (;;) {
  struct msghdr k = *m;
  ssize_t n = __real_recvmsg(fd, &k, fl | MSG_DONTWAIT);
  if (n >= 0 || (errno != EAGAIN && errno != EWOULDBLOCK)) {
   *m = k;
   return n;
  }
  struct pollfd p = {fd, POLLIN, 0};
  wait_(UINT64_MAX - 1, &p, 1);
 }
}
int __wrap_pthread_mutex_lock(pthread_mutex_t *m) {
 while (pthread_mutex_trylock(m)) {
  if (!cur) abort();
  wait_(V + 500000, 0, 0);
 }
 return 0;
}
int __wrap_pthread_create(pthread_t *t, const pthread_attr_t *a, void *(*f)(void *), void *x) {
 (void)a;
 int i = fib_start("thread", f, x, 0);
 F[i].joined = 0;
 *t = (pthread_t)(i + 1);
 return 0;
}
int __wrap_pthread_detach(pthread_t t) {
 F[(int)t - 1].joined = 1;
 return 0;
}
int __wrap_pthread_join(pthread_t t, void **r) {
 (void)r;
 struct fib *f = F + (int)t - 1;
 while (f->st != DONE) {
  tick();
  wait_(V + 1000000, 0, 0);
 }
 f->joined = 1;
 return 0;
}
/* ---- decoder processes */
extern int walk_source(int fd);
static void *source(void *x) {
 int fd = (int)(intptr_t)x;
 struct fib *f = cur;
 f->blocking = 1;
 int rc = walk_source(fd);
 if (!f->killed) {
  close(fd);
  f->fd = -1;
  f->status = rc << 8;
 }
 return 0;
}
pid_t ub_flac_start(int fd, uint32_t peer) {
 (void)peer;
 int i = fib_start("decoder", source, (void *)(intptr_t)fd, 24u << 20);
 F[i].pid = nextpid++;
 F[i].fd = fd;
 return F[i].pid;
}
static struct fib *child(int pid) {
 for (int i = 0; i < N; i++)
  if (F[i].pid == pid && F[i].st) return F + i;
 return 0;
}
int __wrap_kill(pid_t p, int s) {
 if (p < 70000) return __real_kill(p, s);
 struct fib *f = child(p);
 if (!f || f->reaped) {
  errno = ESRCH;
  return -1;
 }
 if (s == SIGKILL && f->st != DONE) {
  if (f->fd >= 0) close(f->fd);
  f->fd = -1;
  f->killed = 1;
  f->st = DONE;
  f->status = SIGKILL;
 }
 return 0;
}
pid_t __wrap_waitpid(pid_t p, int *st, int o) {
 if (p < 70000) return __real_waitpid(p, st, o);
 struct fib *f = child(p);
 if (!f) {
  errno = ECHILD;
  return -1;
 }
 if (f->st != DONE) return 0;
 *st = f->status;
 f->reaped = 1;
 f->pid = 0;
 return p;
}
/* the next so many large blocks are refused, within 5 s */
static int fib_nomem;
static uint64_t nomem_to;
void fib_refuse(int n) {
 fib_nomem = n;
 nomem_to = V + 5000000000ull;
}
extern void *__real_malloc(size_t);
void *__wrap_malloc(size_t n) {
 if (n > 8000000 && fib_nomem && V < nomem_to) {
  fib_nomem--;
  printf("%8.3f NOMEM\n", V / 1e9 - 1);
  return 0;
 }
 return __real_malloc(n);
}
int fib_children(int *pids, int max, int *zombies) {
 int n = 0;
 *zombies = 0;
 for (int i = 0; i < N; i++)
  if (F[i].pid) {
   if (F[i].st == DONE) ++*zombies;
   else if (n < max) pids[n++] = F[i].pid;
  }
 return n;
}
void fib_hang(int pid, int on) {
 struct fib *f = child(pid);
 if (f) f->paused = on;
}
/* the page is a process of its own to the bus, which knows its peers by it: one that only connects */
#include <sys/prctl.h>
extern int __real_connect(int, const struct sockaddr *, socklen_t);
int __wrap_connect(int fd, const struct sockaddr *a, socklen_t n) {
 static pid_t page;
 if (!cur || strcmp(cur->name, "page")) return __real_connect(fd, a, n);
 int p[2];
 if (pipe(p)) return -1;
 if (page) {
  __real_kill(page, SIGKILL);
  __real_waitpid(page, 0, 0);
 }
 page = fork();
 if (!page) {
  prctl(PR_SET_PDEATHSIG, SIGKILL);
  int r = __real_connect(fd, a, n) ? errno : 0;
  if (write(p[1], &r, sizeof r) < 0) _exit(1);
  close(fd);
  for (;;) pause();
 }
 int r = EIO;
 if (read(p[0], &r, sizeof r) < 0) r = EIO;
 close(p[0]);
 close(p[1]);
 errno = r;
 return r ? -1 : 0;
}
