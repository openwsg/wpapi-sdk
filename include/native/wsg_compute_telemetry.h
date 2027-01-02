#ifndef WSG_COMPUTE_TELEMETRY_H
#define WSG_COMPUTE_TELEMETRY_H

#include "wsg_meter.h"

enum {
    WSG_COMPUTE_MAGIC = 0x57534743u,
    WSG_COMPUTE_WORDS = 16, WSG_COMPUTE_VERSION = 1
};

typedef enum WsgComputeTopology {
    WSG_COMPUTE_TOPOLOGY_SAMPLE_BLOCK         = 1u,
    WSG_COMPUTE_TOPOLOGY_CAUSAL_WINDOW        = 2u,
    WSG_COMPUTE_TOPOLOGY_CROSS_INSTANCE_COEFF = 3u,
    WSG_COMPUTE_TOPOLOGY_WAVEFORM_STREAM      = 4u
} WsgComputeTopology;

typedef enum WsgComputeActiveBackend {
    WSG_COMPUTE_BACKEND_PREPARING    = 0u,
    WSG_COMPUTE_BACKEND_HOST_DIRECT  = 1u,
    WSG_COMPUTE_BACKEND_SIMD_POOL    = 2u,
    WSG_COMPUTE_BACKEND_ACCELD_CPU   = 3u,
    WSG_COMPUTE_BACKEND_ACCELD_GPU   = 4u,
    WSG_COMPUTE_BACKEND_FAULT_LOCKED = 5u
} WsgComputeActiveBackend;

typedef enum WsgComputeFaultPolicyCode {
    WSG_COMPUTE_POLICY_BYPASS_DRY       = 0u,
    WSG_COMPUTE_POLICY_HOLD_SAFE_COEFFS = 1u,
    WSG_COMPUTE_POLICY_MUTE_SMOOTH      = 2u
} WsgComputeFaultPolicyCode;

typedef enum WsgComputeSubcode {
    WSG_COMPUTE_SUB_OK          = 0u,
    WSG_COMPUTE_SUB_NO_QUOTA    = 1u,
    WSG_COMPUTE_SUB_NO_ACCELD   = 2u,
    WSG_COMPUTE_SUB_HOLD_ACTIVE = 3u,
    WSG_COMPUTE_SUB_FLAP_LOCKED = 4u,
    WSG_COMPUTE_SUB_SUSPENDED   = 5u
} WsgComputeSubcode;

/* §3.6, little-endian. Keep WSGT at its original state_words - 50. */
typedef struct WsgComputeTelemetryV1 {
    uint32_t magic, version, seq, epoch;
    uint8_t topology, active_backend, fault_policy, subcode;
    uint16_t pool_used_lanes, pool_capacity_lanes;
    uint16_t backend_load_permille, live_locked;
    uint32_t max_callback_cycles, budget_yield_count, fault_event_count;
    uint32_t reserved[5];
    uint32_t seq_commit;
} WsgComputeTelemetryV1;

WSG_STATIC_ASSERT(sizeof(WsgComputeTelemetryV1) == 64 &&
                  offsetof(WsgComputeTelemetryV1, topology) == 16 &&
                  offsetof(WsgComputeTelemetryV1, max_callback_cycles) == 28 &&
                  offsetof(WsgComputeTelemetryV1, seq_commit) == 60, "WSGC v1 layout");

static inline int32_t wsg_compute_offset_words(int32_t words) {
    return words < 66 ? -1 : words - 66;
}

/* One DSP producer. All cross-thread accesses, including the payload, are
 * aligned word operations. Never memcpy directly to or from the live frame. */
static inline void wsg_compute_publish(uint32_t *dst, const WsgComputeTelemetryV1 *data) {
    uint32_t words[WSG_COMPUTE_WORDS];
    uint32_t seq = wsg_telemetry_next_seq(wsg_telemetry_load_u32(dst + 2));
    memcpy(words, data, sizeof(words));
    words[0] = WSG_COMPUTE_MAGIC;
    words[1] = WSG_COMPUTE_VERSION;
    memset(words + 10, 0, 5 * sizeof(uint32_t));
    /* Invalidate both head and tail before mutating payload words (DMA anti-tear). */
    wsg_telemetry_store_u32(dst + 2, seq - 1);
    wsg_telemetry_store_u32(dst + 15, seq - 1);
    wsg_telemetry_barrier_release();
    for (unsigned i = 0; i < 15; ++i)
        if (i != 2) wsg_telemetry_store_u32(dst + i, words[i]);
    wsg_telemetry_barrier_release();
    wsg_telemetry_store_u32(dst + 15, seq);
    wsg_telemetry_barrier_release();
    wsg_telemetry_store_u32(dst + 2, seq);
}

static inline int wsg_compute_read(const uint32_t *src, size_t bytes, uint32_t epoch,
                                   uint32_t last, WsgComputeTelemetryV1 *out) {
    uint32_t words[WSG_COMPUTE_WORDS];
    WsgComputeTelemetryV1 snap;
    if (!src || !out || bytes < sizeof(snap)) return WSG_TELEM_ERR_NULL;
    words[2] = wsg_telemetry_load_u32(src + 2);
    if (!words[2] || (words[2] & 1u)) return WSG_TELEM_ERR_TORN;
    for (unsigned i = 0; i < WSG_COMPUTE_WORDS; ++i)
        if (i != 2) words[i] = wsg_telemetry_load_u32(src + i);
    if (words[15] != words[2] || wsg_telemetry_load_u32(src + 2) != words[2])
        return WSG_TELEM_ERR_TORN;
    memcpy(&snap, words, sizeof(snap));
    if (snap.magic != WSG_COMPUTE_MAGIC) return WSG_TELEM_ERR_MAGIC;
    if (snap.version != WSG_COMPUTE_VERSION) return WSG_TELEM_ERR_VERSION;
    if (epoch && snap.epoch != epoch) return WSG_TELEM_ERR_EPOCH;
    if (!wsg_telemetry_seq_is_newer(snap.seq, last)) return WSG_TELEM_ERR_STALE_SEQ;
    if (snap.topology < 1 || snap.topology > 4 || snap.active_backend > 5 ||
        snap.fault_policy > 2 || snap.subcode > 5 || snap.live_locked > 1 ||
        snap.pool_used_lanes > snap.pool_capacity_lanes || snap.backend_load_permille > 1000)
        return WSG_TELEM_ERR_RANGE;
    *out = snap;
    return WSG_TELEM_OK;
}
#endif
