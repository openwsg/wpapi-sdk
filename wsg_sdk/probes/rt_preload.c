#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
#include <dlfcn.h>
#include <fcntl.h>
#include <malloc.h>
#include <poll.h>
#include <pthread.h>
#include <sched.h>
#include <semaphore.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/epoll.h>
#include <sys/mman.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

/* Counter ABI: same order as admit.RT_HOOK_NAMES (37 hooks). libstdc++ is optional. */
#define LIBC_HOOKS(X) \
    X(malloc) X(calloc) X(realloc) X(free) OTHER_HOOKS(X)
#define OTHER_HOOKS(X) \
    X(pthread_mutex_lock) \
    X(pthread_rwlock_rdlock) X(pthread_rwlock_wrlock) X(pthread_cond_wait) \
    X(pthread_cond_timedwait) X(sem_wait) X(sched_yield) \
    X(open) X(openat) X(fopen) X(read) X(write) X(poll) X(epoll_wait) \
    X(socket) X(connect) X(mmap) X(munmap) X(sleep) X(usleep) X(nanosleep) \
    X(aligned_alloc) X(posix_memalign) X(memalign) X(valloc) X(pvalloc) \
    X(clock_nanosleep) X(pthread_spin_lock) X(pthread_mutex_timedlock) \
    X(sem_timedwait) X(pselect) X(ppoll)
#define SLOT(name) IDX_##name,
enum { LIBC_HOOKS(SLOT) IDX_THROW, IDX_COUNT, PHASE_COUNT = 5 };
#undef SLOT

/* Replay and collection are on the same thread. Do not count worker activity. */
static _Thread_local int t_armed, t_phase = 1, t_resolving;
static _Thread_local uint64_t counts[PHASE_COUNT][IDX_COUNT];

void sf_rt_reset(void) {
    memset(counts, 0, sizeof counts);
    t_armed = 0;
    t_phase = 1;
}
void sf_rt_set_phase(int phase) {
    if ((unsigned)phase < PHASE_COUNT) t_phase = phase;
}
void sf_rt_arm(int enabled) { t_armed = enabled; }
void sf_rt_get_phase_counts(int phase, uint64_t *out, size_t n) {
    if (!out || (unsigned)phase >= PHASE_COUNT) return;
    for (size_t i = 0; i < n; ++i) out[i] = i < IDX_COUNT ? counts[phase][i] : 0;
}
static inline void record_if_armed(int idx) {
    if (t_armed && !t_resolving) ++counts[t_phase][idx];
}

#include "rt_timer.h"

/* On the glibc replay host, use libc directly for the four core allocator hooks:
 * dlsym itself may allocate even before our constructor runs. */
#define ALLOC(ret, name, params, args) \
    extern ret __libc_##name params; \
    ret name params { record_if_armed(IDX_##name); return __libc_##name args; }
ALLOC(void *, malloc, (size_t n), (n))
ALLOC(void *, calloc, (size_t n, size_t size), (n, size))
ALLOC(void *, realloc, (void *p, size_t n), (p, n))
ALLOC(void, free, (void *p), (p))

/* Resolve the other functions before timing; handle calls from earlier constructors too. */
#define DECLARE(name) static __typeof__(name) *real_##name;
OTHER_HOOKS(DECLARE)
__attribute__((constructor)) static void resolve_symbols(void) {
    t_resolving = 1;
#define RESOLVE(name) if (!(real_##name = dlsym(RTLD_NEXT, #name))) _exit(127);
    OTHER_HOOKS(RESOLVE)
#undef RESOLVE
    t_resolving = 0;
}
#define ENTER(name) do { \
    if (!real_##name) resolve_symbols(); \
    record_if_armed(IDX_##name); \
} while (0)

static mode_t open_mode(int flags, va_list ap) {
    if ((flags & O_CREAT) || (flags & O_TMPFILE) == O_TMPFILE) return va_arg(ap, mode_t);
    return 0;
}

int open(const char *path, int flags, ...) {
    ENTER(open);
    va_list ap;
    va_start(ap, flags);
    mode_t mode = open_mode(flags, ap);
    va_end(ap);
    return real_open(path, flags, mode);
}

int openat(int dirfd, const char *path, int flags, ...) {
    ENTER(openat);
    va_list ap;
    va_start(ap, flags);
    mode_t mode = open_mode(flags, ap);
    va_end(ap);
    return real_openat(dirfd, path, flags, mode);
}

#define FORWARD(ret, name, params, args) \
    ret name params { ENTER(name); return real_##name args; }
FORWARD(int, pthread_mutex_lock, (pthread_mutex_t *m), (m))
FORWARD(int, pthread_rwlock_rdlock, (pthread_rwlock_t *rw), (rw))
FORWARD(int, pthread_rwlock_wrlock, (pthread_rwlock_t *rw), (rw))
FORWARD(int, pthread_cond_wait, (pthread_cond_t *c, pthread_mutex_t *m), (c, m))
FORWARD(int, pthread_cond_timedwait,
        (pthread_cond_t *c, pthread_mutex_t *m, const struct timespec *t), (c, m, t))
FORWARD(int, sem_wait, (sem_t *s), (s))
FORWARD(int, sched_yield, (void), ())
FORWARD(FILE *, fopen, (const char *p, const char *mode), (p, mode))
FORWARD(ssize_t, read, (int fd, void *buf, size_t n), (fd, buf, n))
FORWARD(ssize_t, write, (int fd, const void *buf, size_t n), (fd, buf, n))
FORWARD(int, poll, (struct pollfd *fds, nfds_t n, int ms), (fds, n, ms))
FORWARD(int, epoll_wait, (int fd, struct epoll_event *events, int n, int ms), (fd, events, n, ms))
FORWARD(int, socket, (int domain, int type, int protocol), (domain, type, protocol))
FORWARD(int, connect, (int fd, const struct sockaddr *addr, socklen_t n), (fd, addr, n))
FORWARD(void *, mmap, (void *addr, size_t n, int prot, int flags, int fd, off_t off),
        (addr, n, prot, flags, fd, off))
FORWARD(int, munmap, (void *addr, size_t n), (addr, n))
FORWARD(unsigned, sleep, (unsigned secs), (secs))
FORWARD(int, usleep, (useconds_t us), (us))
FORWARD(int, nanosleep, (const struct timespec *req, struct timespec *rem), (req, rem))
FORWARD(void *, aligned_alloc, (size_t alignment, size_t n), (alignment, n))
FORWARD(int, posix_memalign, (void **memptr, size_t alignment, size_t n), (memptr, alignment, n))
FORWARD(void *, memalign, (size_t alignment, size_t n), (alignment, n))
FORWARD(void *, valloc, (size_t n), (n))
FORWARD(void *, pvalloc, (size_t n), (n))
FORWARD(int, clock_nanosleep,
        (clockid_t clk, int flags, const struct timespec *req, struct timespec *rem),
        (clk, flags, req, rem))
FORWARD(int, pthread_spin_lock, (pthread_spinlock_t *lock), (lock))
FORWARD(int, pthread_mutex_timedlock, (pthread_mutex_t *m, const struct timespec *t), (m, t))
FORWARD(int, sem_timedwait, (sem_t *s, const struct timespec *t), (s, t))
FORWARD(int, pselect,
        (int nfds, fd_set *r, fd_set *w, fd_set *e, const struct timespec *t, const sigset_t *m),
        (nfds, r, w, e, t, m))
FORWARD(int, ppoll,
        (struct pollfd *fds, nfds_t n, const struct timespec *t, const sigset_t *m),
        (fds, n, t, m))

/* The C++ runtime may arrive with an RTLD_LOCAL plugin after Python startup. */
_Noreturn void __cxa_throw(void *ex, void *type, void (*destroy)(void *)) {
    record_if_armed(IDX_THROW);
    __typeof__(__cxa_throw) *next = dlsym(RTLD_NEXT, "__cxa_throw");
    if (!next) {
        void *lib = dlopen("libstdc++.so.6", RTLD_LAZY | RTLD_NOLOAD);
        if (lib) {
            next = dlsym(lib, "__cxa_throw");
            dlclose(lib);
        }
    }
    if (!next) abort();
    next(ex, type, destroy);
    __builtin_unreachable();
}
