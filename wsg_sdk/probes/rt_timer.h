/* Native timing brackets for the LD_PRELOAD replay thread. Only the DSP call
 * is armed; retain every observation, including preemption in the TSC trace. */
#include <errno.h>
#include <time.h>
#include <x86intrin.h>

typedef void (*sf_linux_process_fn)(
    const void *in, int64_t ni, int64_t frames,
    void *out, int64_t no, void *env,
    const void *coefs, void *states, void *ext, const void *timing);

static inline uint64_t read_tsc(void) {
    _mm_lfence();
    uint64_t t = __rdtsc();
    _mm_lfence();
    return t;
}

/* Use the tightest bracket to limit skew from clock_gettime or preemption. */
static uint64_t sample_clock(struct timespec *stamp) {
    uint64_t best = UINT64_MAX, ticks = 0;
    for (int i = 0; i < 5; ++i) {
        struct timespec now;
        uint64_t start = read_tsc();
        if (clock_gettime(CLOCK_MONOTONIC, &now)) return 0;
        uint64_t end = read_tsc();
        if (end > start && end - start < best) {
            best = end - start;
            ticks = start + best / 2;
            *stamp = now;
        }
    }
    return ticks;
}

static uint64_t g_tsc_khz;

uint64_t sf_rt_tsc_khz(void) {
    struct timespec a = {0}, b = {0}, delay = {0, 20000000};
    uint64_t start = sample_clock(&a);
    int rc;
    do {
        rc = clock_nanosleep(CLOCK_MONOTONIC, 0, &delay, &delay);
    } while (rc == EINTR);
    uint64_t end = sample_clock(&b);
    if (rc || !start || end <= start) return 0;
    int64_t ns = (b.tv_sec - a.tv_sec) * INT64_C(1000000000) + b.tv_nsec - a.tv_nsec;
    if (ns <= 0) return 0;
    g_tsc_khz = ((__uint128_t)(end - start) * 1000000 + ns / 2) / ns;
    return g_tsc_khz;
}

/* Pass mxcsr_delta for paired normal/subnormal runs with FTZ and DAZ off.
 * Capture any plugin leak before restoring the worker's original environment. */
uint64_t sf_rt_call_process_timed(
    sf_linux_process_fn fn,
    const void *in, int64_t ni, int64_t frames,
    void *out, int64_t no, void *env,
    const void *coefs, void *states, void *ext, const void *timing,
    uint32_t *mxcsr_delta, uint64_t *cpu_cycles_3ghz) {
    struct timespec before, after;
    uint32_t saved = _mm_getcsr();
    uint32_t expected = mxcsr_delta ? saved & ~0x8040u : saved;
    _mm_setcsr(expected);
    if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &before)) {
        _mm_setcsr(saved);
        return 0;
    }
    t_armed = 1;
    uint64_t start = read_tsc();
    fn(in, ni, frames, out, no, env, coefs, states, ext, timing);
    uint64_t end = read_tsc();
    t_armed = 0;
    int rc = clock_gettime(CLOCK_THREAD_CPUTIME_ID, &after);
    uint32_t observed = _mm_getcsr();
    _mm_setcsr(saved);
    if (mxcsr_delta) *mxcsr_delta = observed ^ expected;
    if (rc || end <= start) return 0;
    int64_t ns = (after.tv_sec - before.tv_sec) * INT64_C(1000000000) + after.tv_nsec - before.tv_nsec;
    if (ns <= 0) return 0;
    uint64_t elapsed = end - start, cpu_ns = (uint64_t)ns;
    if (g_tsc_khz) {
        uint64_t wall_ns = ((__uint128_t)elapsed * 1000000 + g_tsc_khz - 1) / g_tsc_khz;
        if (!wall_ns) wall_ns = 1;
        if (cpu_ns > wall_ns) cpu_ns = wall_ns;
    }
    *cpu_cycles_3ghz = cpu_ns * 3;
    return elapsed;
}
