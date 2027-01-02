#ifndef WSG_RT_GUARD_H
#define WSG_RT_GUARD_H

#include "wsg_buffer_checks.h"
#include <string.h>
#include <xmmintrin.h>

/* x86-64. The host guarantees descriptor storage, actual capacities, and
 * exclusive ownership for the block. Never narrow signed ABI counts first. */
static inline int wsg_descriptor_span(const WsgAudioBuffer *a, int64_t n, int64_t frames) {
    return a && !((uintptr_t)a % sizeof(void *)) && n >= 1 && n <= 64 &&
           frames >= 1 && frames <= 65536 &&
           (size_t)n * sizeof(*a) <= UINTPTR_MAX - (uintptr_t)a;
}

/* Recovery is intentionally independent of wsg_check_audio: a bad sibling
 * or an alias violation must not suppress clearing a writable lane. */
static inline unsigned wsg_zero_outputs(WsgAudioBuffer *out, int64_t no, int64_t frames) {
    unsigned cleared = 0;
    if (!wsg_descriptor_span(out, no, frames)) return 0;
    for (int64_t c = 0; c < no; ++c) {
        const WsgAudioBuffer *a = out + c;
        if (!a->data || a->stride < 1 || a->stride > 65536 ||
            !(a->format == WSG_PCM16 || a->format == WSG_FLOAT32 ||
              (a->format == 1 && a->stride == 1))) continue;
        const size_t width = a->format == WSG_PCM16 ? sizeof(int16_t) : sizeof(float);
        const size_t step = (size_t)a->stride;
        if ((uintptr_t)a->data % width ||
            ((size_t)(frames - 1) * step + 1) * width > UINTPTR_MAX - (uintptr_t)a->data)
            continue;
        if (a->format == WSG_PCM16) {
            int16_t *p = (int16_t *)a->data;
            for (size_t i = 0; i < (size_t)frames; ++i) p[i * step] = 0;
        } else {
            float *p = (float *)a->data;
            for (size_t i = 0; i < (size_t)frames; ++i) p[i * step] = 0.f;
        }
        ++cleared;
    }
    return cleared;
}

static inline uint32_t wsg_fp_guard_enter(void) {
    const uint32_t saved = _mm_getcsr();
    /* Enable FTZ (0x8000) + DAZ (0x0040) and mask all 6 SIMD FP traps (0x1F80). */
    _mm_setcsr(saved | 0x9FC0u);
    return saved;
}
static inline void wsg_fp_guard_leave(uint32_t saved) { _mm_setcsr(saved); }

static inline uint32_t wsg_fp32_exp(float v) {
    uint32_t u;
    memcpy(&u, &v, sizeof(u));
    return (u >> 23) & 255u;
}
static inline float wsg_sanitize_float(float v) {
    uint32_t u;
    memcpy(&u, &v, sizeof(u));
    const uint32_t e = (u >> 23) & 255u;
    u &= 0u - (uint32_t)(e - 1u < 254u);
    memcpy(&v, &u, sizeof(v));
    return v;
}

typedef struct WsgCoefCache {
    uint32_t rate, byte_len;
    uint64_t fnv1a_64;
} WsgCoefCache;

static inline uint64_t wsg_fnv1a_64(const void *data, size_t bytes) {
    const unsigned char *p = (const unsigned char *)data;
    uint64_t h = UINT64_C(14695981039346656037);
    for (size_t i = 0; i < bytes; ++i) h = (h ^ p[i]) * UINT64_C(1099511628211);
    return h;
}

typedef struct WsgRtBlock {
    const WsgAudioBuffer *in;
    WsgAudioBuffer *out;
    int64_t ni, no, frames;
    uint32_t rate, byte_len;
    const float *coefs;
} WsgRtBlock;

/* One immutable policy per zero-initialized States cache. Range callback
 * sees finite values only. DSP returns 0 on failure (including non-finite
 * wet values BEFORE quantization to PCM16), and uses wsg_sanitize_float
 * on float input. Do not throw or retain any host pointers. */
typedef int (*WsgCheckCoef)(uint32_t index, float value, uint32_t rate);
typedef int (*WsgRtDsp)(const WsgRtBlock *b, void *context);
typedef struct WsgRtPolicy {
    uint32_t rate, coef_count, in_place_channels;
    WsgCheckCoef check;
    WsgRtDsp process;
} WsgRtPolicy;

/* NULL digest: hash the current bytes even on pointer reuse. For O(1)
 * hits ONLY a trusted publisher may supply a digest bound to this immutable
 * snapshot. Never take a digest from an unverified Coefs payload. */
static inline int wsg_validate_coefs(const WsgRtBlock *b, const WsgRtPolicy *p,
                                     WsgCoefCache *cache, const uint64_t *trusted_digest) {
    if (!cache || (uintptr_t)cache % sizeof(uint64_t) || !p->check ||
        (uintptr_t)trusted_digest % sizeof(uint64_t) ||
        !b->coefs || (uintptr_t)b->coefs % sizeof(float) ||
        !p->coef_count || b->byte_len != (size_t)p->coef_count * sizeof(float) ||
        b->byte_len > UINTPTR_MAX - (uintptr_t)b->coefs) return 0;
    const uint64_t h = trusted_digest ? *trusted_digest : wsg_fnv1a_64(b->coefs, b->byte_len);
    if (cache->rate == b->rate && cache->byte_len == b->byte_len && cache->fnv1a_64 == h)
        return 1;
    for (uint32_t i = 0; i < p->coef_count; ++i) {
        const float x = b->coefs[i];
        if (wsg_fp32_exp(x) == 255u || !p->check(i, x, b->rate)) return 0;
    }
    cache->rate = b->rate;
    cache->byte_len = b->byte_len;
    cache->fnv1a_64 = h;
    return 1;
}

static inline int wsg_outputs_finite(const WsgRtBlock *b) {
    for (int64_t c = 0; c < b->no; ++c) {
        const WsgAudioBuffer *a = b->out + c;
        if (a->format == WSG_PCM16) continue;
        float *data = (float *)a->data;
        for (size_t i = 0; i < (size_t)b->frames; ++i) {
            const float x = data[i * (size_t)a->stride];
            const uint32_t e = wsg_fp32_exp(x);
            if (e == 255u) return 0;
            if (e == 0u) data[i * (size_t)a->stride] = 0.f;
        }
    }
    return 1;
}

static inline int wsg_rt_guard(const WsgRtBlock *b, const WsgRtPolicy *p,
                              WsgCoefCache *cache, const uint64_t *trusted_digest,
                              void *context) {
    if (!b || !wsg_descriptor_span(b->out, b->no, b->frames)) return 0;
    const uint32_t saved = wsg_fp_guard_enter();
    const int ok = p && p->process && b->rate && b->rate == p->rate &&
        wsg_descriptor_span(b->in, b->ni, b->frames) &&
        wsg_check_audio(b->in, (unsigned)b->ni, b->out, (unsigned)b->no,
                        (uint32_t)b->frames, p->in_place_channels) &&
        wsg_validate_coefs(b, p, cache, trusted_digest) &&
        p->process(b, context) && wsg_outputs_finite(b);
    if (!ok) wsg_zero_outputs(b->out, b->no, b->frames);
    wsg_fp_guard_leave(saved);
    return ok;
}
#endif
