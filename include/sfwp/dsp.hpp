#pragma once
#include "api.h"
#include "../native/wsg_buffer_checks.h"
#include <algorithm>
#include <cmath>

namespace sfwp {
inline SfChannel childLane(SfChannel lane) noexcept {return wsg_normalized_lane(lane);}
inline bool valid(const SfChannel& b){return wsg_lane_valid(&b,1)!=0;}
inline float sample(const SfChannel& b,int64_t j){
    j*=b.stride;
    return wsg_is_float32(&b)?static_cast<float*>(b.data)[j]:static_cast<int16_t*>(b.data)[j]/32768.f;
}
inline void put(SfChannel &b,int64_t j,float x){
    j*=b.stride;
    if(!std::isfinite(x)) x=0;
    if(wsg_is_float32(&b)) static_cast<float*>(b.data)[j]=x;
    else static_cast<int16_t*>(b.data)[j]=static_cast<int16_t>(std::lround(
        std::clamp(x*32768.f,-32768.f,32767.f)));
}
struct Ramp {
    float gain,goal,delta;
    uint32_t left,ready;
    void set(float target,uint32_t rate) noexcept {
        if(!ready){gain=goal=target;ready=1;left=0;}
        else if(target!=goal){goal=target;left=std::max(1u,rate/200);delta=(goal-gain)/left;}
    }
    float take() noexcept {
        if(left){gain+=delta;if(!--left)gain=goal;}
        return gain;
    }
};
}
