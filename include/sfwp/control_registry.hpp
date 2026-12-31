#pragma once
#include "api.h"
#include <algorithm>
#include <cmath>
#include <iterator>

// Shared by the control runtime and the V17 adapter only. The DSP layout,
// SF_Query descriptor and historical builds remain independent of GUIXML.
namespace sfwp::controls {
enum class Scale { linear, logarithmic, toggle, bipolar, frequency };
enum class Action : unsigned char { absolute,press,release,horizontal,vertical };
struct Parameter {
    const char *id; Scale scale; unsigned choices; double reset;
    const char *const *captions; int precision;
    bool ignoreOnPresetLoad=false;
    uint32_t linkGroupMask=0;
};
struct Binding { const char *name; int parameter,vertical,page; SfRect rect; bool readOnly; Action action; };
struct Change {
    int index; double value; double before=0; bool active=false;
    uint64_t revision=0;
};
#include "registry.inc"
inline bool logarithmic(unsigned i) noexcept {
    return parameters[i].scale==Scale::logarithmic || parameters[i].scale==Scale::frequency;
}
inline bool bipolar(unsigned i) noexcept { return parameters[i].scale==Scale::bipolar; }
inline bool ignoreOnPresetLoad(unsigned i) noexcept { return parameters[i].ignoreOnPresetLoad; }
inline uint32_t linkGroupMask(unsigned i) noexcept { return parameters[i].linkGroupMask; }
inline bool readOnly(const SfDraw &d) noexcept { return d.readOnly; }
inline int vertical(const SfDraw &d) noexcept { return d.vertical; }
inline Action action(const SfDraw &d) noexcept { return Action(d.action); }
inline unsigned choices(unsigned i) noexcept { return parameters[i].choices; }
inline double reset(const SfParam &,unsigned i) noexcept { return parameters[i].reset; }
inline int precision(unsigned i) noexcept {return parameters[i].precision;}
inline const char *caption(unsigned i,unsigned n) noexcept {
    const auto &p=parameters[i];
    return p.captions && n<p.choices?p.captions[n]:nullptr;
}
inline bool validState(unsigned i,double x) noexcept {
    if(i>=std::size(parameters) || !std::isfinite(x))return false;
    const unsigned n=choices(i);
    return x>=0. && (n ? x<n && x==std::floor(x) : x<=1000.);
}
inline bool validPhysical(const SfParam &p,unsigned i,double x) noexcept {
    return i<std::size(parameters) && std::isfinite(x) && x>=p.minimum && x<=p.maximum &&
           (!choices(i) || validState(i,x));
}
inline double limit(unsigned i) noexcept {return choices(i)?double(choices(i)-1):1000.;}
inline double state(const SfParam &p,unsigned i,double value) noexcept {
    if(choices(i))return value;
    if(value<=p.minimum)return 0.;
    if(value>=p.maximum)return 1000.;
    if(logarithmic(i))
        return std::clamp(1000.*std::log(value/p.minimum)/std::log(p.maximum/p.minimum),0.,1000.);
    if(bipolar(i) && p.minimum<0. && p.maximum>0.){
        if(value<0.)return std::clamp(500.*(1.-value/p.minimum),0.,500.);
        return std::clamp(500.*(1.+value/p.maximum),500.,1000.);
    }
    return std::clamp(1000.*(value-p.minimum)/(p.maximum-p.minimum),0.,1000.);
}
inline double physical(const SfParam &p,unsigned i,double state) noexcept {
    if(choices(i))return state;
    if(state<=0.)return p.minimum;
    if(state>=1000.)return p.maximum;
    if(bipolar(i) && p.minimum<0. && p.maximum>0.){
        double x=state<500.?p.minimum*(1.-state/500.):p.maximum*((state-500.)/500.);
        return std::clamp(x,p.minimum,p.maximum);
    }
    double x=logarithmic(i)?p.minimum*std::pow(p.maximum/p.minimum,state*.001)
                           :p.minimum+state*((p.maximum-p.minimum)*.001);
    return std::clamp(x,p.minimum,p.maximum);
}
inline double fromFraction(const SfParam &p,unsigned i,double fraction) noexcept {
    const double x=std::clamp(fraction,0.,1.)*limit(i);
    return choices(i)?std::round(x):physical(p,i,x);
}
inline double fraction(const SfParam &p,unsigned i,double value) noexcept {
    return state(p,i,value)/limit(i);
}
inline double snap(const SfParam &p,unsigned i,double x) noexcept {
    if(!(p.step>0))return x;
    // The logarithmic and bipolar converters round relative to zero.
    // Keep v1 linear grids unchanged.
    double base=(logarithmic(i) || bipolar(i))?0.:p.minimum;
    return std::clamp(base+std::round((x-base)/p.step)*p.step,p.minimum,p.maximum);
}
}
