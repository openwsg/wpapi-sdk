/* One-word mock Coefs: low 24 bits = Hz, high byte selects an intentional fault. */
#define _POSIX_C_SOURCE 200809L
#include <time.h>
#include "native/wsg_process.h"
#include <sched.h>
#include <string.h>
#include <x86intrin.h>

static void burn(uint64_t ticks) {
    uint64_t start = __rdtsc();
    while (__rdtsc() - start < ticks) _mm_pause();
}

static uint64_t now_ns(clockid_t clock) {
    struct timespec t;
    if (clock_gettime(clock, &t)) __builtin_trap();
    return (uint64_t)t.tv_sec * 1000000000u + t.tv_nsec;
}

WSG_PUBLIC WsgProcess Run;
void Run(const WsgAudioBuffer *in, int64_t ni, int64_t frames, WsgAudioBuffer *out,
         int64_t no, WsgLinuxEnvironment *env, const char *coefs, char *states,
         WsgExternal *external, const WsgLinuxTime *timing) {
    (void)ni;
    (void)no;
    (void)env;
    (void)external;
    (void)timing;
    uint32_t word, bits;
    memcpy(&word, coefs, sizeof word);
    unsigned rate = word & 0xffffffu;
    unsigned fault = word >> 24;
    if (!rate) {
        /* Leave only one poisoned sample, and only for the selected poison. */
        memcpy(&bits, out->data, sizeof bits);
        int nan = (bits & 0x7fffffffu) > 0x7f800000u;
        if ((fault == 'N' && nan) || (fault == 'F' && !nan))
            --frames;
    }
    memset(out->data, 0, (size_t)frames * sizeof(float));
    if (!rate) return;

    memcpy(&bits, in->data, sizeof bits);
    bits &= 0x7fffffffu;
    int subnormal = bits && bits < 0x00800000u && !(_mm_getcsr() & 0x8040u);
    if (fault == 'Y') sched_yield();
    if (fault == 'M' && subnormal) _mm_setcsr(_mm_getcsr() | 0x8040u);
    if (fault == 'D' && subnormal) burn(30000);
    if (fault == 'P') burn(300000);
    /* Only one slow callback per stress state; a percentile cannot catch it. */
    if (fault == 'S' && !states[0]) {
        states[0] = 1;
        /* The probe charges the smaller of thread time and the elapsed TSC
         * bracket. A VM can advance either clock faster than the other. */
        const uint64_t duration = rate == 48000 ? 238000u : 3600000u;
        const uint64_t cpu_end = now_ns(CLOCK_THREAD_CPUTIME_ID) + duration;
        const uint64_t wall_end = now_ns(CLOCK_MONOTONIC) + duration;
        while (now_ns(CLOCK_THREAD_CPUTIME_ID) < cpu_end || now_ns(CLOCK_MONOTONIC) < wall_end)
            _mm_pause();
    }
    burn(1500);  /* Keep the two subnormal trial medians above timer noise. */
}
