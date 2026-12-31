#pragma once
#include "block.hpp"
#include "../native/wsg_rt_guard.h"
namespace sfwp::block {
// The state in slot 8 is a relocatable wire record; algorithm classes need not
// be relocatable. This adapter only admits kernels with no runtime allocation.
template<class State>
Result invoke(const SfChannel* in,int64_t ni,int64_t frames,SfChannel* out,int64_t no,
              const SfParams* p,void* state,uint32_t main,uint32_t side,uint32_t outputs,
              Origin origin,void* env,void* ext,const void* timing,uint32_t maxRate) noexcept {
    static_assert(std::is_trivial_v<State> && std::is_standard_layout_v<State> && alignof(State)<=4);
    if(!host::valid(p) || !host::valid(static_cast<State*>(state)) ||
       frames<0 || frames>65536 || main>64 || side>64-main || outputs>64 ||
       no!=outputs || (ni!=main+side && ni!=main) ||
       p->count>SFWP_PARAMS || p->count!=State::descriptor.count || p->rate<8000 || p->rate>maxRate ||
       p->bypassed>1 || p->muted>1)return Result::invalid;
    // Validate the entire input span before splitting off the sidechain.
    if(ni>main && in && !host::valid(in,ni))return Result::invalid;
    Block b{};
    b.caps=Capabilities(origin);
    for(auto f:{Feature::audio,Feature::history,Feature::coefficients})b.caps[f]=Result::ok;
    b.caps[Feature::side]=!side?Result::unavailable:ni==main?Result::disconnected:Result::ok;
    b.main={in,main};b.side={in && ni>main?in+main:nullptr,uint32_t(ni-main)};
    b.out={out,outputs};b.frames=uint32_t(frames);b.rate=p->rate;
    b.coefficients={p->values,p->count};b.bypass=p->bypassed;b.mute=p->muted;
    b.opaque={uintptr_t(env),uintptr_t(ext),uintptr_t(timing)};
    const Plan plan{p->rate,65536,main,side,outputs,p->count,State::latency};
    auto rc=validate(plan,b);
    if(rc!=Result::ok || !frames)return rc;
    for(unsigned i=0;i<p->count;i++){
        const auto &spec=State::descriptor.params[i];
        const float val=p->values[i];
        if(!(val>=float(spec.minimum) && val<=float(spec.maximum)))return Result::invalid;
    }
    static_assert(noexcept(static_cast<State*>(state)->process(b)));
    return static_cast<State*>(state)->process(b);
}
}
#define SF_BLOCK_KERNEL(NAME,MAIN,SIDE,OUT,RATE) \
extern "C" SFWP_EXPORT void NAME(const SfChannel *in,int64_t ni,int64_t n,SfChannel *out,int64_t no, \
    void *env,const void *coefs,void *state,void *ext,const void *timing){ \
    const uint32_t saved=wsg_fp_guard_enter(); \
    auto rc=sfwp::block::Result::invalid; \
    if((ni==MAIN || ni==MAIN+SIDE) && no==OUT && state && sfwp::host::validBytes(coefs,sizeof(SfParams)) && \
       wsg_descriptor_span(in,ni,n) && wsg_descriptor_span(out,no,n)){ \
        SfParams copy; \
        if(uintptr_t(coefs)%alignof(SfParams)){std::memcpy(&copy,coefs,sizeof(copy));coefs=&copy;} \
        SfChannel src[MAIN+SIDE],dst[OUT]; \
        for(int i=0;i<ni;++i)src[i]=sfwp::childLane(in[i]); \
        for(int i=0;i<no;++i)dst[i]=sfwp::childLane(out[i]); \
        rc=sfwp::block::invoke<Effect>(src,ni,n,dst,no,static_cast<const SfParams*>(coefs),state,MAIN,SIDE,OUT, \
           sfwp::block::Origin::linuxChild,env,ext,timing,RATE); \
    } \
    if(rc!=sfwp::block::Result::ok)wsg_zero_outputs(out,no,n); \
    wsg_fp_guard_leave(saved); \
}
