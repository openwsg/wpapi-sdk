#ifndef OPENWSG_WSG_TELEMETRY_WSGT_H
#define OPENWSG_WSG_TELEMETRY_WSGT_H

#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#ifdef _MSC_VER
#include <intrin.h>
#endif

#include "wsg_meter_math.h"

/* ==========================================================================
 * §5.3.3 (SG-06) Generic DSP -> UI Telemetry, Metering & RTA Readback Frame
 * ==========================================================================
 * Pure C11 / C++17 / C++20 POD layout (zero SDK wrapper dependency, zero
 * heap allocation, zero locks). Designed to live at the tail of the plugin's
 * WPAPI `States` buffer on both Win64 (`raPI`) and Linux `XLMC` (`nsPI`)
 * SoundGrid servers, read back via `WP_ReadMetersSend` (`space=0`, `access=1`
 * READ or `access=2` READ_AND_RESET) and `WP_ReadMetersReceive`.
 */

#ifdef __cplusplus
extern "C" {
#endif

#ifndef WSG_STATIC_ASSERT
#ifdef __cplusplus
#define WSG_STATIC_ASSERT static_assert
#else
#define WSG_STATIC_ASSERT _Static_assert
#endif
#endif

enum {
    WSG_TELEMETRY_MAGIC        = 0x57534754u, /* 'WSGT' */
    WSG_TELEMETRY_VERSION      = 1u,
    WSG_TELEMETRY_MAX_CHANNELS = 4u,
    WSG_TELEMETRY_RTA_BINS     = 32u,
    WSG_TELEMETRY_WORDS        = 50u,
    WSG_TELEMETRY_BYTES        = 200u,
    WSG_TELEMETRY_SEQ_RING     = 0x7fffffffu, /* 2,147,483,647 distinct non-zero even seqlock values */
    WSG_TELEMETRY_SEQ_HALF     = 0x40000000u  /* Forward window for wraparound-safe ordering */
};

/* Active binding epoch for control-plane coefficient encoding.
 * Inside the Windows control adapter (SFWP_PROXY), reads the active instance's
 * binding generation (>= 1). In standalone C/C++ or DSP-only builds, returns 1. */
#ifdef SFWP_PROXY
#ifdef __cplusplus
uint32_t sfwpCurrentBindingEpoch(void) noexcept;
#else
uint32_t sfwpCurrentBindingEpoch(void);
#endif
static inline uint32_t wsg_current_binding_epoch(void) {
    const uint32_t ep = sfwpCurrentBindingEpoch();
    return ep != 0u ? ep : 1u;
}
#else
static inline uint32_t wsg_current_binding_epoch(void) {
    return 1u;
}
#endif

static inline int wsg_telemetry_float_is_finite(float v) {
    uint32_t bits = 0u;
    memcpy(&bits, &v, sizeof(bits));
    return ((bits >> 23) & 0xFFu) != 0xFFu;
}

/* Map logical seq (1..0xfffffffe) onto the 31-bit non-zero even ring
 * {2, 4, 6, ..., 0xfffffffe} with exact period WSG_TELEMETRY_SEQ_RING (0x7fffffff)
 * using division-free Mersenne reduction. Both 0u and 0xffffffffu return 0u
 * (sentinel / skip), so a plain wrapping 32-bit `++seq` counter spans
 * 2 * 0x7fffffff = 0xfffffffe frames with zero duplicate even seqlock values. */
static inline uint32_t wsg_telemetry_encode_seq(uint32_t logical_seq) {
    uint32_t x, r;
    if (logical_seq == 0u || logical_seq == 0xffffffffu) return 0u;
    x = logical_seq - 1u;
    r = (x & 0x7fffffffu) + (x >> 31u);
    if (r >= 0x7fffffffu) r -= 0x7fffffffu;
    return (r + 1u) << 1u;
}

static inline uint32_t wsg_telemetry_step_logical_seq(uint32_t *counter) {
    uint32_t next;
    if (!counter) return 1u;
    next = *counter + 1u;
    if (next == 0u || next > (uint32_t)WSG_TELEMETRY_SEQ_RING) next = 1u;
    *counter = next;
    return next;
}

/* Advance an encoded committed even seqlock on {2, 4, ..., 0xfffffffe}, wrapping
 * 0xfffffffe -> 2 with zero duplicate values. Zero or odd inputs restart at 2. */
static inline uint32_t wsg_telemetry_next_seq(uint32_t prev_encoded) {
    if (prev_encoded < 2u || (prev_encoded & 1u) != 0u || prev_encoded >= 0xfffffffeu) {
        return 2u;
    }
    return prev_encoded + 2u;
}

/* Return non-zero iff committed even seqlock `cur_seq` is strictly ahead of
 * `last_seq` on the 31-bit non-zero even ring (handles wraparound cleanly). */
static inline int wsg_telemetry_seq_is_newer(uint32_t cur_seq, uint32_t last_seq) {
    uint32_t cur_idx;
    uint32_t prev_idx;
    uint32_t delta;
    if (cur_seq == 0u || (cur_seq & 1u) != 0u) return 0;
    if (last_seq == 0u) return 1;
    if ((last_seq & 1u) != 0u) return 0;
    cur_idx = (cur_seq >> 1u) - 1u;
    prev_idx = (last_seq >> 1u) - 1u;
    delta = (cur_idx >= prev_idx)
                ? (cur_idx - prev_idx)
                : ((uint32_t)WSG_TELEMETRY_SEQ_RING - prev_idx + cur_idx);
    return (delta != 0u && delta < (uint32_t)WSG_TELEMETRY_SEQ_HALF) ? 1 : 0;
}

typedef enum WsgTelemetryFlags {
    WSG_TELEM_FLAG_PEAK          = 1u << 0,
    WSG_TELEM_FLAG_RMS           = 1u << 1,
    WSG_TELEM_FLAG_CLIP          = 1u << 2,
    WSG_TELEM_FLAG_GR            = 1u << 3,
    WSG_TELEM_FLAG_RTA           = 1u << 4,
    WSG_TELEM_FLAG_RESET_ON_READ = 1u << 5,
    WSG_TELEM_FLAG_BYPASS_STATE  = 1u << 6  /* Bits 8..9 = WsgBypassReason, bits 16..31 = saturating auto_bypass_blocks */
} WsgTelemetryFlags;

static inline uint32_t wsg_telemetry_pack_bypass_flags(uint32_t base_flags,
                                                       uint32_t bypass_reason,
                                                       uint32_t auto_bypass_blocks) {
    const uint32_t sat_auto = (auto_bypass_blocks > 0xFFFFu) ? 0xFFFFu : auto_bypass_blocks;
    return (base_flags & 0x7Fu) |
           (uint32_t)WSG_TELEM_FLAG_BYPASS_STATE |
           ((bypass_reason & 0x3u) << 8u) |
           (sat_auto << 16u);
}

static inline int wsg_telemetry_has_bypass_state(uint32_t flags) {
    return (flags & (uint32_t)WSG_TELEM_FLAG_BYPASS_STATE) != 0u ? 1 : 0;
}

static inline uint32_t wsg_telemetry_unpack_bypass_reason(uint32_t flags) {
    return (flags >> 8u) & 0x3u;
}

static inline uint32_t wsg_telemetry_unpack_auto_bypass_blocks(uint32_t flags) {
    return (flags >> 16u) & 0xFFFFu;
}

typedef enum WsgTelemetryStatus {
    WSG_TELEM_OK            =  0,
    WSG_TELEM_ERR_NULL      = -1,
    WSG_TELEM_ERR_MAGIC     = -2,
    WSG_TELEM_ERR_VERSION   = -3,
    WSG_TELEM_ERR_TORN      = -4,
    WSG_TELEM_ERR_EPOCH     = -5,
    WSG_TELEM_ERR_STALE_SEQ = -6,
    WSG_TELEM_ERR_RANGE     = -7,
    WSG_TELEM_ERR_NONFINITE = -8
} WsgTelemetryStatus;

typedef struct WsgTelemetryFrame {
    uint32_t magic;                            /* WSG_TELEMETRY_MAGIC */
    uint32_t version;                          /* WSG_TELEMETRY_VERSION */
    uint32_t seq;                              /* Strictly monotonic sequence (> 0) */
    uint32_t epoch;                            /* Binding / configuration epoch */
    uint32_t flags;                            /* WsgTelemetryFlags bitmask */
    uint32_t channels;                         /* Active channels (0..4) */
    float    peak[WSG_TELEMETRY_MAX_CHANNELS]; /* Linear peak amplitude >= 0.0f */
    float    rms[WSG_TELEMETRY_MAX_CHANNELS];  /* Linear RMS amplitude  >= 0.0f */
    uint32_t clip_mask;                        /* Bit c set if channel c clipped */
    float    gr_db;                            /* Gain reduction in dB (<= 0.0f) */
    uint32_t rta_count;                        /* Active RTA bins (0..32) */
    float    rta_db[WSG_TELEMETRY_RTA_BINS];   /* Per-bin RTA level in dBFS */
    uint32_t seq_commit;                       /* Torn-read guard: must equal seq */
} WsgTelemetryFrame;

WSG_STATIC_ASSERT(sizeof(WsgTelemetryFrame) == WSG_TELEMETRY_BYTES &&
                  sizeof(WsgTelemetryFrame) == WSG_TELEMETRY_WORDS * 4u,
                  "WsgTelemetryFrame must be exactly 50 uint32 words (200 bytes)");
WSG_STATIC_ASSERT(offsetof(WsgTelemetryFrame, seq) == 8u &&
                  offsetof(WsgTelemetryFrame, epoch) == 12u &&
                  offsetof(WsgTelemetryFrame, peak) == 24u &&
                  offsetof(WsgTelemetryFrame, rms) == 40u &&
                  offsetof(WsgTelemetryFrame, clip_mask) == 56u &&
                  offsetof(WsgTelemetryFrame, gr_db) == 60u &&
                  offsetof(WsgTelemetryFrame, rta_count) == 64u &&
                  offsetof(WsgTelemetryFrame, rta_db) == 68u &&
                  offsetof(WsgTelemetryFrame, seq_commit) == 196u,
                  "WsgTelemetryFrame field offsets must remain 32-bit word aligned");

static inline int32_t wsg_telemetry_tail_offset_words(int32_t state_words) {
    return state_words >= (int32_t)WSG_TELEMETRY_WORDS
               ? (state_words - (int32_t)WSG_TELEMETRY_WORDS)
               : -1;
}

static inline void wsg_telemetry_barrier_release(void) {
#if defined(__GNUC__) || defined(__clang__)
    __atomic_thread_fence(__ATOMIC_RELEASE);
#elif defined(_MSC_VER)
    volatile long fence_dummy = 0;
    (void)_InterlockedExchange(&fence_dummy, 0);
#endif
}

static inline void wsg_telemetry_barrier_acquire(void) {
#if defined(__GNUC__) || defined(__clang__)
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
#elif defined(_MSC_VER)
    volatile long fence_dummy = 0;
    (void)_InterlockedExchange(&fence_dummy, 0);
#endif
}

static inline uint32_t wsg_telemetry_load_u32(const void *addr) {
    uint32_t v = 0u;
#if defined(__GNUC__) || defined(__clang__)
    if ((((uintptr_t)addr) & 3u) == 0u) {
        __atomic_load((const uint32_t *)addr, &v, __ATOMIC_ACQUIRE);
        return v;
    }
#elif defined(_MSC_VER)
    if ((((uintptr_t)addr) & 3u) == 0u) {
        v = (uint32_t)_InterlockedCompareExchange((volatile long *)addr, 0, 0);
        wsg_telemetry_barrier_acquire();
        return v;
    }
#endif
    memcpy(&v, addr, sizeof(v));
    wsg_telemetry_barrier_acquire();
    return v;
}

static inline void wsg_telemetry_store_u32(void *addr, uint32_t v) {
#if defined(__GNUC__) || defined(__clang__)
    if ((((uintptr_t)addr) & 3u) == 0u) {
        __atomic_store((uint32_t *)addr, &v, __ATOMIC_RELEASE);
        return;
    }
#elif defined(_MSC_VER)
    if ((((uintptr_t)addr) & 3u) == 0u) {
        wsg_telemetry_barrier_release();
        (void)_InterlockedExchange((volatile long *)addr, (long)v);
        return;
    }
#endif
    wsg_telemetry_barrier_release();
    memcpy(addr, &v, sizeof(v));
}

/* WSGT: one producer, with 4-byte aligned storage for concurrent access.
 * Sequence loads/stores and the surrounding fences order these payload words.
 * Unaligned storage uses the memcpy fallback and requires external exclusion. */
static inline uint32_t wsg_telemetry_load_relaxed(const void *addr) {
#if defined(__GNUC__) || defined(__clang__)
    if (((uintptr_t)addr & 3u) == 0u)
        return __atomic_load_n((const uint32_t *)addr, __ATOMIC_RELAXED);
#endif
    return wsg_telemetry_load_u32(addr);
}

static inline void wsg_telemetry_store_relaxed(void *addr, uint32_t v) {
#if defined(__GNUC__) || defined(__clang__)
    if (((uintptr_t)addr & 3u) == 0u) {
        __atomic_store_n((uint32_t *)addr, v, __ATOMIC_RELAXED);
        return;
    }
#endif
    wsg_telemetry_store_u32(addr, v);
}

/* DSP-side writer: zero allocations, zero locks, branch-minimal sanitization.
 * Seqlock protocol: marks seq odd in-flight -> barrier -> writes payload &
 * even seq_commit -> barrier -> commits even seq == seq_commit -> barrier.
 * Logical seq (1, 2, 3, ...) maps to committed even seqlock (2, 4, 6, ...). */
static inline void wsg_telemetry_write(void *dst_states_tail,
                                       uint32_t seq,
                                       uint32_t epoch,
                                       uint32_t flags,
                                       uint32_t channels,
                                       const float *peak,
                                       const float *rms,
                                       uint32_t clip_mask,
                                       float gr_db,
                                       uint32_t rta_count,
                                       const float *rta_db) {
    WsgTelemetryFrame frame;
    uint32_t i;
    uint32_t ch;
    uint32_t bins;
    uint32_t seq_even;
    uint32_t seq_begin;
    unsigned char *dst_bytes;
    if (!dst_states_tail || seq == 0u) return;
    seq_even = wsg_telemetry_encode_seq(seq);
    if (seq_even == 0u) return;
    seq_begin = seq_even - 1u; /* odd: write in progress (invalidate both head and tail for DMA anti-tear) */
    dst_bytes = (unsigned char *)dst_states_tail;
    wsg_telemetry_store_u32(dst_bytes + offsetof(WsgTelemetryFrame, seq), seq_begin);
    wsg_telemetry_store_u32(dst_bytes + offsetof(WsgTelemetryFrame, seq_commit), seq_begin);
    wsg_telemetry_barrier_release();

    memset(&frame, 0, sizeof(frame));
    ch = channels <= (uint32_t)WSG_TELEMETRY_MAX_CHANNELS
             ? channels
             : (uint32_t)WSG_TELEMETRY_MAX_CHANNELS;
    bins = rta_count <= (uint32_t)WSG_TELEMETRY_RTA_BINS
               ? rta_count
               : (uint32_t)WSG_TELEMETRY_RTA_BINS;
    frame.magic = (uint32_t)WSG_TELEMETRY_MAGIC;
    frame.version = (uint32_t)WSG_TELEMETRY_VERSION;
    frame.epoch = epoch;
    frame.flags = flags;
    frame.channels = ch;
    frame.clip_mask = clip_mask & ((1u << (uint32_t)WSG_TELEMETRY_MAX_CHANNELS) - 1u);
    for (i = 0u; i < ch; ++i) {
        const float p = peak ? wsg_telemetry_sanitize_nonneg(peak[i]) : 0.0f;
        const float r = rms ? wsg_telemetry_sanitize_nonneg(rms[i]) : 0.0f;
        frame.peak[i] = p;
        frame.rms[i] = r;
        if (p >= 1.0f) frame.clip_mask |= (1u << i);
    }
    frame.gr_db = wsg_telemetry_sanitize_gr(gr_db);
    frame.rta_count = bins;
    for (i = 0u; i < (uint32_t)WSG_TELEMETRY_RTA_BINS; ++i) {
        frame.rta_db[i] = (i < bins && rta_db)
                              ? wsg_telemetry_sanitize_db(rta_db[i], -120.0f)
                              : -120.0f;
    }
    frame.seq_commit = seq_even;
    for (i = 0u; i < sizeof(frame); i += sizeof(uint32_t)) {
        uint32_t word;
        if (i == offsetof(WsgTelemetryFrame, seq) ||
            i == offsetof(WsgTelemetryFrame, seq_commit)) continue;
        memcpy(&word, (const unsigned char *)&frame + i, sizeof(word));
        wsg_telemetry_store_relaxed(dst_bytes + i, word);
    }
    wsg_telemetry_barrier_release();
    wsg_telemetry_store_u32(dst_bytes + offsetof(WsgTelemetryFrame, seq_commit), seq_even);
    wsg_telemetry_barrier_release();
    wsg_telemetry_store_u32(dst_bytes + offsetof(WsgTelemetryFrame, seq), seq_even);
    wsg_telemetry_barrier_release();
}

/* Host/UI-side validated reader: rejects invalid magic/version, odd/torn frames,
 * mismatched epochs, non-monotonic (stale/duplicate) seq, out-of-range counts,
 * and NaN/Inf/out-of-domain floats without modifying *out on failure. */
static inline int wsg_telemetry_read_checked(const void *src,
                                             size_t src_bytes,
                                             uint32_t expected_epoch,
                                             uint32_t last_seq,
                                             WsgTelemetryFrame *out) {
    WsgTelemetryFrame tmp;
    const unsigned char *in_bytes;
    uint32_t seq1;
    uint32_t seq2;
    uint32_t i;
    if (!src || !out || src_bytes < sizeof(WsgTelemetryFrame)) {
        return (int)WSG_TELEM_ERR_NULL;
    }
    in_bytes = (const unsigned char *)src;
    seq1 = wsg_telemetry_load_u32(in_bytes + offsetof(WsgTelemetryFrame, seq));
    if (seq1 == 0u || (seq1 & 1u) != 0u) {
        return (int)WSG_TELEM_ERR_TORN;
    }
    for (i = 0u; i < sizeof(tmp); i += sizeof(uint32_t)) {
        const uint32_t word = wsg_telemetry_load_relaxed(in_bytes + i);
        memcpy((unsigned char *)&tmp + i, &word, sizeof(word));
    }
    wsg_telemetry_barrier_acquire();
    seq2 = wsg_telemetry_load_u32(in_bytes + offsetof(WsgTelemetryFrame, seq));
    if (seq2 != seq1 || tmp.seq != seq1 || tmp.seq_commit != seq1) {
        return (int)WSG_TELEM_ERR_TORN;
    }
    if (tmp.magic != (uint32_t)WSG_TELEMETRY_MAGIC) {
        return (int)WSG_TELEM_ERR_MAGIC;
    }
    if (tmp.version != (uint32_t)WSG_TELEMETRY_VERSION) {
        return (int)WSG_TELEM_ERR_VERSION;
    }
    if (expected_epoch != 0u && tmp.epoch != expected_epoch) {
        return (int)WSG_TELEM_ERR_EPOCH;
    }
    if (!wsg_telemetry_seq_is_newer(tmp.seq, last_seq)) {
        return (int)WSG_TELEM_ERR_STALE_SEQ;
    }
    if (tmp.channels > (uint32_t)WSG_TELEMETRY_MAX_CHANNELS ||
        tmp.rta_count > (uint32_t)WSG_TELEMETRY_RTA_BINS) {
        return (int)WSG_TELEM_ERR_RANGE;
    }
    for (i = 0u; i < (uint32_t)WSG_TELEMETRY_MAX_CHANNELS; ++i) {
        if (!wsg_telemetry_float_is_finite(tmp.peak[i]) || tmp.peak[i] < 0.0f ||
            !wsg_telemetry_float_is_finite(tmp.rms[i]) || tmp.rms[i] < 0.0f) {
            return (int)WSG_TELEM_ERR_NONFINITE;
        }
    }
    if (!wsg_telemetry_float_is_finite(tmp.gr_db) || tmp.gr_db > 0.0f) {
        return (int)WSG_TELEM_ERR_NONFINITE;
    }
    for (i = 0u; i < tmp.rta_count; ++i) {
        if (!wsg_telemetry_float_is_finite(tmp.rta_db[i])) {
            return (int)WSG_TELEM_ERR_NONFINITE;
        }
    }
    *out = tmp;
    return (int)WSG_TELEM_OK;
}

static inline int wsg_telemetry_rta_peak_bin(const WsgTelemetryFrame *frame, float *out_db) {
    uint32_t i;
    int best = -1;
    float best_db = -1e30f;
    if (!frame || frame->rta_count == 0u) return -1;
    const uint32_t count = frame->rta_count <= (uint32_t)WSG_TELEMETRY_RTA_BINS
                               ? frame->rta_count
                               : (uint32_t)WSG_TELEMETRY_RTA_BINS;
    for (i = 0u; i < count; ++i) {
        const float v = frame->rta_db[i];
        if (isfinite(v) && (best < 0 || v > best_db)) {
            best = (int)i;
            best_db = v;
        }
    }
    if (best >= 0 && out_db) *out_db = best_db;
    return best;
}

#ifdef __cplusplus
}
#endif

#endif
