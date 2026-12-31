#ifndef REF_STREAM_LAYOUT_H
#define REF_STREAM_LAYOUT_H
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include "native/wsg_meter.h"
#include "parameter_ids.h"

#define PROJECT_LATENCY 512
#define PROJECT_ACCEPTS(entry,main,side,out,rate) \
    ((main)==(out) && ((main)==1 || (main)==2) && (side)==0 && (rate)==96000)
#define PROJECT_STAMP_HISTORY(p,g) ((p)->epoch = (uint32_t)(g))
#define PROJECT_SET_TEST_RATE(p,fs) ((p)->rate = (fs))

typedef struct {
    float wet_trim;
    uint32_t rate, mode, epoch, binding_epoch;
} ProjectCoefficients;

/* V17 States are 32-bit words. The Linux-only transport handles live in a
   word buffer, not in pointers or structures requiring 8-byte alignment. */
typedef struct {
    uint32_t control[96];
    float dry[2][2 * PROJECT_LATENCY];
    float tail[2][64];
    uint32_t compute[16], meters[50];
} ProjectHistory;
#define PROJECT_TELEMETRY_SEGMENTS { \
    {0,0,offsetof(ProjectHistory,meters)/4,50}, \
    {0,0,offsetof(ProjectHistory,compute)/4,16} }

static inline int stream_rate(uint32_t rate) {
    return rate == 44100 || rate == 48000 || rate == 88200 || rate == 96000;
}
static inline int project_encode(ProjectCoefficients *p, uint32_t rate,
                                 const double *values, uint32_t count,
                                 int muted, int bypassed) {
    if (!p || !values || count != PROJECT_PARAMETER_COUNT || !stream_rate(rate) ||
        !(values[PARAM_GAIN_DB] >= -60 && values[PARAM_GAIN_DB] <= 12)) return 0;
    p->wet_trim = powf(10.f, (float)values[PARAM_GAIN_DB] / 20.f);
    p->mode = muted ? 2u : bypassed ? 1u : 0u;
    p->rate = rate;
    p->epoch = 1;
    /* Rebinding or recalling a setup need not discard the DSP delay line. */
    p->binding_epoch = wsg_current_binding_epoch();
    return 1;
}
#endif
