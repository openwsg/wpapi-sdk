#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <dlfcn.h>
#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>

static _Atomic int g_block_threads = 0;
static _Atomic uint64_t g_blocked_calls = 0;
static int (*real_pthread_create)(pthread_t *, const pthread_attr_t *, void *(*)(void *), void *) = NULL;

void sf_set_block_pthread(int enabled) {
    atomic_store_explicit(&g_block_threads, enabled ? 1 : 0, memory_order_release);
}

uint64_t sf_get_blocked_pthread_calls(void) {
    return atomic_load_explicit(&g_blocked_calls, memory_order_acquire);
}

int pthread_create(pthread_t *thread, const pthread_attr_t *attr,
                   void *(*start_routine)(void *), void *arg) {
    if (atomic_load_explicit(&g_block_threads, memory_order_acquire)) {
        atomic_fetch_add_explicit(&g_blocked_calls, 1u, memory_order_relaxed);
        return EAGAIN;
    }
    if (!real_pthread_create) {
        real_pthread_create = (int (*)(pthread_t *, const pthread_attr_t *, void *(*)(void *), void *))
            dlsym(RTLD_NEXT, "pthread_create");
    }
    if (!real_pthread_create) {
        return EAGAIN;
    }
    return real_pthread_create(thread, attr, start_routine, arg);
}
