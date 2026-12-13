#pragma once
#include "EqEngine.h"
#include "KWeighting.h"
#include <span>
namespace wfaw::perceptual {
// Worker only. Input covariance uses a one-sided FFT's original power
// calibration. `quadrature` is endpoint/interior normalization (not K weighting).
struct Bin {double hz; routing::Covariance c;double quadrature;};
inline std::optional<Powers> predict(const dsp::EqTargets& staticTargets,std::span<const Bin> bins,const Weight& w,unsigned channels) noexcept {
    if((channels!=1&&channels!=2)||!dsp::supportedSampleRate(w.fs))return {};
    Powers p;
    std::array<dsp::BiquadCoefficients,dsp::bandCount> filters{};
    for(std::size_t j=0;j<staticTargets.bands.size();++j){const auto& b=staticTargets.bands[j];
        if(!dsp::validSpec(b.spec)||!routing::valid(b.placement))return {};
        if(dsp::active(b)){auto d=dsp::design(b.spec,w.fs);if(!d)return {};filters[j]=d->coefficients;}}

    for(auto b:bins){if(!std::isfinite(b.quadrature)||b.quadrature<0||!routing::outputPower({},b.c))return {};
        auto k=w.power(b.hz);if(!k)return {};
        routing::Matrix h; routing::Complex mono=1.;
        for(std::size_t j=0;j<staticTargets.bands.size();++j){const auto& band=staticTargets.bands[j];
            if(!dsp::active(band)||(channels==1&&!routing::monoActive(band.placement)))continue;
            auto f=dsp::response(filters[j],b.hz,w.fs);if(!f)return {};
            if(channels==1)mono*=*f;else h=routing::multiply(*routing::matrix(band.placement,*f),h);
        }
        auto q=channels==1?std::optional<double>(b.c.ll*std::norm(mono)):routing::outputPower(h,b.c);if(!q)return {};
        const double a=b.quadrature*(b.c.ll+(channels==2?b.c.rr:0)),z=b.quadrature*(*q);
        p.in+=a;p.out+=z;p.kin+=a*(*k);p.kout+=z*(*k);
    }
    if(!std::isfinite(p.in)||!std::isfinite(p.out)||!std::isfinite(p.kin)||!std::isfinite(p.kout))return {};
    return p;
}
// Finite-history precision replay measurement. Both meters warm over the
// exact same raw history as EQ. Caller controls contiguity/cancellation.
struct ReplayMeter {
    Weight w;std::array<Meter,2> raw{},eq{};Powers p{};bool valid=true;
    bool prepare(double fs) noexcept {*this={};return w.prepare(fs);}
    void tick(double x,double y,unsigned c,bool measure) noexcept {
        if(c>1||!std::isfinite(x)||!std::isfinite(y)){valid=false;return;}
        double a=raw[c].tick(x,w),b=eq[c].tick(y,w);
        if(!std::isfinite(a)||!std::isfinite(b)){valid=false;return;}
        if(measure){p.in+=x*x;p.out+=y*y;p.kin+=a*a;p.kout+=b*b;if(!std::isfinite(p.in+p.out+p.kin+p.kout))valid=false;}
    }
};
}
