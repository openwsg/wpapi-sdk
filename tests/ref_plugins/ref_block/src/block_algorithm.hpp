#pragma once
#ifndef __linux__
#error "Pure SoundGrid Server: block_algorithm.hpp must compile exclusively on Linux"
#endif
// Topology-preserving 2-pole State Variable Filter (LP/HP/BP) with input drive and output trim.
struct Effect : NativeDescription {
    static constexpr unsigned latency=0;
    static constexpr double pi=3.14159265358979323846;
    struct Coeff { double g,k,a1,a2,a3; };
    uint32_t rate;
    float s1[2],s2[2];
    static Coeff tune(double freq,double q,unsigned fs) noexcept {
        const double g=std::tan(pi*std::min(freq/double(fs),0.49));
        const double k=1./std::max(0.1,q);
        const double a1=1./(1.+g*(g+k));
        return {g,k,a1,g*a1,g*g*a1};
    }
    sfwp::block::Result process(const sfwp::block::Block& b) noexcept {
        if(b.side.size)return sfwp::block::Result::invalid;
        if(rate!=b.rate){*this={};rate=b.rate;}
        const auto p=b.coefficients;
        const auto c=tune(p[PARAM_FREQ],p[PARAM_Q],rate);
        const int mode=int(p[PARAM_MODE]+0.5f);
        const double drive=std::pow(10.,double(p[PARAM_DRIVE])/20.);
        const double outGain=std::pow(10.,double(p[PARAM_OUT])/20.);
        for(unsigned ch=0;ch<b.main.size;++ch){
            double z1=s1[ch],z2=s2[ch];
            for(unsigned i=0;i<b.frames;++i){
                const float dry=b.main.read(ch,i);
                const double v0=std::clamp(double(dry),-32.,32.)*drive;
                const double v3=v0-z2;
                const double v1=c.a1*z1+c.a2*v3;
                const double v2=z2+c.a2*z1+c.a3*v3;
                z1=2.*v1-z1;
                z2=2.*v2-z2;
                if(std::abs(z1)<1e-30)z1=0.;
                if(std::abs(z2)<1e-30)z2=0.;
                const double lp=v2;
                const double bp=c.k*v1;
                const double hp=v0-bp-lp;
                const double y=(mode==1?hp:mode==2?bp:lp)*outGain;
                b.out.write(ch,i,b.mute?0.f:b.bypass?dry:float(y));
            }
            s1[ch]=float(z1);
            s2[ch]=float(z2);
        }
        return sfwp::block::Result::ok;
    }
};
