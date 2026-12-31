#pragma once
#include "control_registry.hpp"
#include <string_view>

namespace sfwp::controls {
struct LockPolicy {unsigned index; double value; bool initiallyLocked;};
constexpr unsigned parameterIndex(std::string_view id){
    for(unsigned i=0;i<std::size(parameters);++i)if(id==parameters[i].id)return i;
    return unsigned(-1);
}
}

#if __has_include("project_policy.hpp")
#include "project_policy.hpp"
#define SFWP_LOCK_POLICY
namespace sfwp::controls {
static_assert([]{
    for(unsigned i=0;i<std::size(projectLocks);++i){
        if(projectLocks[i].index>=std::size(parameters))return false;
        for(unsigned j=0;j<i;++j)if(projectLocks[j].index==projectLocks[i].index)return false;
    }
    return true;
}(),"Lock policies require distinct ParamXML IDs");
}
#endif

// Internal extension API. Call on the control thread under the slot guard.
// Locking never initiates a DSP edit: the caller must first commit the target.
extern "C" int sfwpSetParamLock(void*,unsigned,bool);
extern "C" double sfwpConstrained(void*,unsigned,double);
