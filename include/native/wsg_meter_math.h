#ifndef OPENWSG_WSG_METER_MATH_H
#define OPENWSG_WSG_METER_MATH_H

#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* Native meter data contract (§5.7) and scalar dB/sanitization math helpers.
   Plain C11 / C++17+ POD types with zero dependency on sfwp/ or host runtime
   internals. Suitable for processor-side telemetry snapshots and control-plane
   meter descriptors. */

#ifdef __cplusplus
extern "C" {
#endif

enum {
    WSG_METER_CONTRACT_VERSION = 1u,
    WSG_METER_MAX_CHANNELS     = 64u,
    WSG_METER_NAME_CAPACITY    = 32u
};

typedef enum WsgMeterType {
    WSG_METER_TYPE_PEAK        = 1,
    WSG_METER_TYPE_RMS         = 2,
    WSG_METER_TYPE_VU          = 3,
    WSG_METER_TYPE_GR          = 4,
    WSG_METER_TYPE_CORRELATION = 5,
    WSG_METER_TYPE_LUFS        = 6
} WsgMeterType;

typedef struct WsgMeterChannelInfo {
    uint32_t channel;
    uint32_t type;       /* WsgMeterType */
    uint32_t refresh_hz; /* Recommended UI polling rate (1..120 Hz) */
    float min_db;
    float max_db;
    char name[WSG_METER_NAME_CAPACITY];
} WsgMeterChannelInfo;

typedef struct WsgMeterSample {
    float peak_linear;
    float rms_linear;
    float hold_linear;
    float gr_db;         /* Non-positive gain reduction in dB (<= 0.0f) */
    uint32_t clipped;    /* 0 or 1 */
    uint32_t reserved;
    uint64_t sequence;
} WsgMeterSample;

typedef struct WsgMeterBlock {
    uint32_t version;
    uint32_t channel_count;
    uint32_t sample_rate;
    uint32_t refresh_hz;
    WsgMeterSample channels[WSG_METER_MAX_CHANNELS];
} WsgMeterBlock;

static inline void wsg_meter_init_block(WsgMeterBlock *block, uint32_t channel_count,
                                        uint32_t sample_rate, uint32_t refresh_hz) {
    if (!block) return;
    memset(block, 0, sizeof(*block));
    block->version = WSG_METER_CONTRACT_VERSION;
    block->channel_count = channel_count <= (uint32_t)WSG_METER_MAX_CHANNELS ? channel_count : (uint32_t)WSG_METER_MAX_CHANNELS;
    block->sample_rate = sample_rate;
    block->refresh_hz = refresh_hz;
}

static inline void wsg_meter_update_peak_rms(WsgMeterSample *sample, float peak_linear,
                                             float rms_linear, float gr_db) {
    if (!sample) return;
    const float p = (isfinite(peak_linear) && peak_linear >= 0.0f) ? peak_linear : 0.0f;
    const float r = (isfinite(rms_linear) && rms_linear >= 0.0f) ? rms_linear : 0.0f;
    const float g = (isfinite(gr_db) && gr_db <= 0.0f) ? gr_db : 0.0f;
    sample->peak_linear = p;
    sample->rms_linear = r;
    if (p > sample->hold_linear) sample->hold_linear = p;
    sample->gr_db = g;
    if (p >= 1.0f) sample->clipped = 1u;
    sample->sequence += 1u;
}

static inline void wsg_meter_reset_clip(WsgMeterSample *sample) {
    if (!sample) return;
    sample->clipped = 0u;
    sample->hold_linear = sample->peak_linear;
}

static inline float wsg_meter_linear_to_dbfs(float linear, float floor_db) {
    if (!isfinite(linear) || linear <= 0.0f) return floor_db;
    const float db = 20.0f * log10f(linear);
    return db < floor_db ? floor_db : db;
}

static inline float wsg_telemetry_sanitize_nonneg(float v) {
    return (isfinite(v) && v >= 0.0f) ? v : 0.0f;
}

static inline float wsg_telemetry_sanitize_gr(float v) {
    return (isfinite(v) && v <= 0.0f) ? v : 0.0f;
}

static inline float wsg_telemetry_sanitize_db(float v, float floor_db) {
    if (!isfinite(v)) return floor_db;
    if (v < floor_db) return floor_db;
    if (v > 24.0f) return 24.0f;
    return v;
}

#ifdef __cplusplus
}
#endif

#endif
