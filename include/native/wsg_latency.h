#ifndef OPENWSG_LATENCY_H
#define OPENWSG_LATENCY_H
#include <stdint.h>
#include <string.h>

/* SDK authoring policy, not a host memory structure. Values are input samples.
   The host only receives the rounded count; the encoder can retain the exact
   fractional part. No claim that an LV1 route compensates any given count. */
typedef struct {
    uint32_t component,route,rate,main_inputs,side_inputs,outputs;
    const char* entry;
} WsgDelayConfig;
typedef struct {
    double samples;
    int32_t reported;
} WsgDelayPlan;

/* Fixed descriptors and runtime plans both validate [0, INT32_MAX] first.
 * Adding 0.5 before truncation would round the double just below 0.5 to 1. */
static inline
#ifdef __cplusplus
constexpr
#endif
int32_t wsg_round_delay_samples(double samples) {
    const int32_t whole = (int32_t)samples;
    return whole + (samples - whole >= 0.5);
}

static inline int wsg_make_delay_plan(double samples, WsgDelayPlan *dest) {
    uint64_t bits;
    memcpy(&bits, &samples, sizeof(bits));
    if (!dest || ((bits >> 52) & 0x7ffu) == 0x7ffu || samples < 0 || samples > INT32_MAX)
        return 0;
    dest->samples = samples;
    dest->reported = wsg_round_delay_samples(samples);
    return 1;
}
#endif
