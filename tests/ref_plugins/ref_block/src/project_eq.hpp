#pragma once
#include <algorithm>
#include <cmath>
#include <complex>
inline float projectEqResponse(const SfParams& p,float hz) noexcept {
    using C=std::complex<double>;
    constexpr double pi=3.14159265358979323846;
    const double g=std::tan(pi*std::min(double(p.values[NativeDescription::PARAM_FREQ])/double(p.rate),0.49));
    const double k=1./std::max(0.1,double(p.values[NativeDescription::PARAM_Q]));
    const int mode=int(p.values[NativeDescription::PARAM_MODE]+0.5f);
    double mag=0.;
    if(double(hz)>=p.rate*0.5){
        mag=(mode==1)?1.:0.;
    }else{
        const C s(0.,std::tan(pi*double(hz)/double(p.rate)));
        const C den=s*s+k*g*s+g*g;
        const C num=(mode==1)?(s*s):(mode==2)?(k*g*s):C(g*g,0.);
        mag=std::abs(num/den);
    }
    return float(double(p.values[NativeDescription::PARAM_DRIVE])+
                 double(p.values[NativeDescription::PARAM_OUT])+
                 20.*std::log10(std::max(1e-9,mag)));
}
