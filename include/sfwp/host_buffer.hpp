#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <type_traits>

namespace sfwp::host {
// Opaque host objects and wire records can start at any byte offset.
inline bool validBytes(const void *p, size_t bytes) noexcept {
    return p && bytes<=UINTPTR_MAX-reinterpret_cast<uintptr_t>(p);
}

// The host owns the storage and its capacity. Reject malformed typed spans
// before forming references or doing pointer arithmetic on them.
template<class T>
inline bool valid(const T *p, size_t count=1) noexcept {
    const auto address=reinterpret_cast<uintptr_t>(p);
    return p && address%alignof(T)==0 && count<=(UINTPTR_MAX-address)/sizeof(T);
}

// Wire data need not be aligned. Check the envelope length before decoding.
template<class T>
inline T load(const void *p) noexcept {
    static_assert(std::is_trivially_copyable_v<T>);
    T value;
    std::memcpy(&value,p,sizeof(value));
    return value;
}
template<class T>
inline void store(void *p,const T &value) noexcept {
    static_assert(std::is_trivially_copyable_v<T>);
    std::memcpy(p,&value,sizeof(value));
}
}
