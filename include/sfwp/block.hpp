#pragma once
// Pure Linux SoundGrid Block DSP Views (`include/sfwp/block.hpp`).
#include "dsp.hpp"
#include "host_buffer.hpp"
#include <cstddef>
#include <cstdint>

namespace sfwp::block {
constexpr uint32_t version=0x20000;
enum class Result : uint32_t {
    ok, unavailable, disconnected, insufficient, unverified, unsupported,
    invalid, badVersion, badModel, overlap, wrongPhase, cancelled
};
enum class Origin { local=0, linuxChild=2, container=3 }; // retired value 1
enum class Feature { audio, side, coefficients, history, count };
struct Capabilities {
    Origin origin=Origin::local;
    Result fields[unsigned(Feature::count)];
    explicit constexpr Capabilities(Origin from=Origin::local): origin(from),fields{} {
        for(auto &field:fields)field=Result::unverified;
    }
    constexpr Result& operator[](Feature id) {return fields[unsigned(id)];}
    constexpr Result operator[](Feature id)const {return fields[unsigned(id)];}
};
template<class T> struct Span {
    T *data=nullptr;
    size_t size=0;
    constexpr T& operator[](size_t i) const noexcept {return data[i];}
    constexpr bool valid()const noexcept {return !size || data;}
};
struct Plan {
    uint32_t rate,maxFrames,inputs,side,outputs;
    size_t coefficients;
    uint32_t latency;
    uint32_t abi=version;
};
struct Inputs {
    const SfChannel* channels=nullptr;
    uint32_t size=0;
    float read(uint32_t channel,uint32_t frame)const noexcept {
        float x=sample(channels[channel],frame);
        return std::isfinite(x) && std::abs(x)>=1.e-30f?x:0.f;
    }
};
struct Outputs {
    SfChannel* channels=nullptr;
    uint32_t size=0;
    void write(uint32_t channel,uint32_t frame,float x)const noexcept {
        put(channels[channel],frame,x);
    }
};
struct Block {
    Inputs main{},side{};
    Outputs out{};
    uint32_t frames=0,rate=0;
    Span<const float> coefficients{};
    uint32_t coefficientVersion=version;
    bool bypass=false,mute=false;
    Capabilities caps{};
    struct {uintptr_t environment=0,external=0,timing=0;} opaque;
};
inline bool aligned(uintptr_t p,size_t n) noexcept {return p && n && !(n&(n-1)) && !(p&(n-1));}
inline Result validate(const Plan& p,const Block& b) noexcept {
    if(p.abi!=version || b.coefficientVersion!=version)return Result::badVersion;
    if(b.frames>p.maxFrames || b.coefficients.size!=p.coefficients)return Result::insufficient;
    if(b.rate!=p.rate || b.main.size!=p.inputs || b.out.size!=p.outputs ||
       (b.coefficients.size && !host::valid(b.coefficients.data,b.coefficients.size)))
        return Result::invalid;
    auto side=b.caps[Feature::side];
    if(b.side.size && side!=Result::ok)return side;
    if(b.side.size!=(side==Result::ok?p.side:0))return Result::invalid;
    if(p.side && side!=Result::ok && side!=Result::disconnected)return side;
    for(size_t i=0;i<b.coefficients.size;i++)if(!std::isfinite(b.coefficients[i]))return Result::invalid;
    if(!b.frames)return Result::ok;
    for(auto bus:{b.main,b.side}){
        if(bus.size && !bus.channels)return Result::disconnected;
        if(bus.size && !host::valid(bus.channels,bus.size))return Result::invalid;
        for(uint32_t i=0;i<bus.size;i++)if(!wsg_lane_valid(bus.channels+i,b.frames))return Result::invalid;
    }
    if(!b.out.channels)return Result::disconnected;
    if(!host::valid(b.out.channels,b.out.size))return Result::invalid;
    for(uint32_t i=0;i<b.out.size;i++){
        const auto& out=b.out.channels[i];
        if(!wsg_lane_valid(&out,b.frames))return Result::invalid;
        for(uint32_t j=0;j<i;j++)if(!wsg_disjoint(&out,b.out.channels+j,b.frames,false))return Result::overlap;
        for(uint32_t j=0;j<b.main.size;j++)if(!wsg_disjoint(&out,b.main.channels+j,b.frames,i==j))return Result::overlap;
        for(uint32_t j=0;j<b.side.size;j++)if(!wsg_disjoint(&out,b.side.channels+j,b.frames,false))return Result::overlap;
    }
    return Result::ok;
}
} // namespace sfwp::block
