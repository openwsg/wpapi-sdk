#ifndef NATIVE_GAIN_LAYOUT_H
#define NATIVE_GAIN_LAYOUT_H
#define PROJECT_LATENCY 0
#include <math.h>
#include <stdint.h>
#include "parameter_ids.h"

/* This project owns every byte of its processor records. */
typedef struct {float amplitude;uint32_t rate,mode;} ProjectCoefficients;
typedef struct {float current,target,increment;uint32_t left,initialized;} ProjectHistory;
#define PROJECT_ACCEPTS(entry,main,side,out,rate) \
    ((main)==(out) && (main)>=1 && (main)<=2 && (side)==0 && (rate)<=96000)

static inline int project_encode(ProjectCoefficients* p,uint32_t rate,const double* values,
                                 uint32_t count,int muted,int bypassed){
    if(count!=PROJECT_PARAMETER_COUNT || !(values[PARAM_GAIN_DB]>=-60 && values[PARAM_GAIN_DB]<=12))return 0;
    p->amplitude=powf(10.f,(float)values[PARAM_GAIN_DB]/20.f);
    p->rate=rate;
    p->mode=muted?2u:bypassed?1u:0u;
    return 1;
}
#endif
