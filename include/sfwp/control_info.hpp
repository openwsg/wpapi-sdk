#pragma once
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string_view>

// The V17 x64 proxy's GetAutomatableControlsList queries aCon, then caui
// once per control. It supplies the requested version and index *in* the
// output record. The fourth argument of GetPluginInfo_struct is not the index.
// The observed stride is the same in 17.1.42, 17.2.149 and 17.3.50.
namespace sfwp::control_info {
inline constexpr std::size_t bytes=0x138;
inline constexpr std::uint32_t version=11;
static_assert(sizeof(double)==8);

// The host API does not carry a byte count. Use this only for a valid caui
// object. Callers with their own storage should pass its actual capacity.
inline int index(const void *record,std::size_t count,std::size_t capacity=bytes) noexcept {
    if(!record || capacity<bytes || !count)return -1;
    std::int32_t input[2];
    std::memcpy(input,record,sizeof(input));
    if(input[0]!=static_cast<std::int32_t>(version) || input[1]<0 ||
       static_cast<std::size_t>(input[1])>=count)return -1;
    return input[1];
}

namespace detail {
template<std::size_t offset,class T>
inline void field(unsigned char *out,T value) noexcept {
    static_assert(offset+sizeof(T)<=bytes);
    std::memcpy(out+offset,&value,sizeof(value));
}

template<std::size_t offset,std::size_t length>
inline void label(unsigned char *out,std::string_view value) noexcept {
    static_assert(length>0 && offset+length<=bytes);
    std::size_t n=value.size();
    if(n>=length){
        n=length-1;
        // Do not partially copy a multibyte UTF-8 code point.
        while(n && (static_cast<unsigned char>(value[n])&0xc0)==0x80)--n;
    }
    if(n)std::memcpy(out+offset,value.data(),n);
    std::memset(out+offset+n,0,length-n);
}
} // namespace detail

// OpenWSG continuous parameters have a one-to-one control/parameter map.
// Use the currently selected bank, and echo only the host's real refCons.
// The initial state is stored separately from the active setup's value.
inline bool write(void *record,std::size_t count,int control,std::string_view name,
                  std::string_view unit,std::string_view display,double state,
                  double realWorld,std::int64_t ref1,std::int64_t ref2,double initialState,
                  std::size_t capacity=bytes,std::uint32_t choices=0) noexcept {
    if(control<0 || index(record,count,capacity)!=control ||
       !(state>=0. && state<=1000.) || !(initialState>=0. && initialState<=1000.) ||
       choices>1001 || choices==1 ||
       (choices && (state>=choices || initialState>=choices || state!=std::floor(state) ||
                    initialState!=std::floor(initialState))) || !std::isfinite(realWorld) ||
       name.empty() || name.find('\0')!=name.npos || unit.find('\0')!=unit.npos ||
       display.find('\0')!=display.npos)return false;
    auto *out=static_cast<unsigned char*>(record);
    detail::field<0x08>(out,std::uint32_t{1001});
    detail::field<0x10>(out,choices);
    detail::field<0x18>(out,ref1);
    detail::field<0x20>(out,ref2);
    detail::label<0x28,32>(out,name);
    detail::label<0x48,32>(out,unit);
    detail::label<0x68,32>(out,display);
    detail::field<0x88>(out,std::uint8_t{1});
    detail::field<0x89>(out,std::uint8_t{0});
    detail::field<0x90>(out,initialState);
    detail::field<0x98>(out,state);
    detail::field<0xa0>(out,realWorld);
    detail::field<0xa8>(out,static_cast<std::uint64_t>(control));
    detail::label<0xb1,128>(out,name);
    return true;
}
} // namespace sfwp::control_info
