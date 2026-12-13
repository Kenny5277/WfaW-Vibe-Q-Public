#pragma once
#include "FilterDesign.h"
#include <array>
#include <limits>

// Experimental primitives only. No host integration or production transition contract.
namespace wfaw::dsp::experiment {
inline double cleanState(double x) noexcept {
    // Flush only internal subnormal states, not finite dry input samples.
    return std::abs(x)<std::numeric_limits<double>::min()?0.0:x;
}
struct DirectSection {
    double s1=0,s2=0;
    void reset() noexcept {s1=s2=0;}
    double tick(double x,const BiquadCoefficients& c) noexcept {
        if (!std::isfinite(x)) {reset(); return 0;}
        if(c.isIdentity()){reset();return x;}
        const double y=c.b0*x+s1;
        const double n1=c.b1*x-c.a1*y+s2, n2=c.b2*x-c.a2*y;
        if(!std::isfinite(y)||!std::isfinite(n1)||!std::isfinite(n2)){reset();return 0;}
        s1=cleanState(n1);s2=cleanState(n2);return y;
    }
};
struct SvfCoefficients {
    double a1=1,a2=0,a3=0,k=0,hp=1,bp=0,lp=1;
};
// Trapezoidal integrator state-variable realization of the same analog
// polynomials as Phase 1A, including gain-dependent shelf pole frequency.
inline std::optional<SvfCoefficients> svfDesign(const BandSpec& b,double fs) noexcept {
    const auto d=design(b,fs); if(!d)return std::nullopt;
    const double A=std::pow(10.,b.gainDb/40.), B=std::sqrt(A);
    double g=std::tan(std::numbers::pi_v<double>*d->effectiveFrequencyHz/fs);
    double k=std::numbers::sqrt2_v<double>, hp=1,bp=0,lp=1;
    switch(b.shape){
        case FilterShape::bell: k=1/(A*b.q); bp=A/b.q;break;
        case FilterShape::lowShelf: g/=B; hp=1;bp=k*A;lp=A*A;break;
        case FilterShape::highShelf: g*=B;hp=A*A;bp=k*A;lp=1;break;
        case FilterShape::lowCut: lp=0;break;
        case FilterShape::highCut: hp=0;break;
        default:return std::nullopt;
    }
    // hp=x-k*v1-v2; mix output = hp*x+(bp-hp*k)*v1+(lp-hp)*v2.
    const double a1=1/(1+g*(g+k)),a2=g*a1,a3=g*a2;
    return SvfCoefficients{a1,a2,a3,k,hp,bp,lp};
}
struct SvfSection {
    double ic1=0,ic2=0;
    void reset() noexcept {ic1=ic2=0;}
    double tick(double x,const SvfCoefficients& c) noexcept {
        if(!std::isfinite(x)){reset();return 0;}
        const double v3=x-ic2, v1=c.a1*ic1+c.a2*v3, v2=ic2+c.a2*ic1+c.a3*v3;
        const double y=c.hp*x+(c.bp-c.hp*c.k)*v1+(c.lp-c.hp)*v2;
        const double n1=2*v1-ic1,n2=2*v2-ic2;
        if(!std::isfinite(y)||!std::isfinite(n1)||!std::isfinite(n2)){reset();return 0;}
        ic1=cleanState(n1);ic2=cleanState(n2);return y;
    }
};
// A smooth physical-parameter trajectory for same-shape experiments.
// Endpoint branches preserve exact canonical zero and avoid rounding outside domain.
inline BandSpec interpolate(BandSpec a,BandSpec b,double t) noexcept {
    if(t<=0)return a;
    if(t>=1)return b;
    return {a.shape,std::clamp(std::exp(std::lerp(std::log(a.frequencyHz),std::log(b.frequencyHz),t)),10.,30000.),
        std::lerp(a.gainDb,b.gainDb,t),std::clamp(std::exp(std::lerp(std::log(a.q),std::log(b.q),t)),0.1,24.)};
}
inline BiquadCoefficients interpolateCoefficients(BiquadCoefficients a,BiquadCoefficients b,double t) noexcept {
    return {std::lerp(a.b0,b.b0,t),std::lerp(a.b1,b.b1,t),std::lerp(a.b2,b.b2,t),std::lerp(a.a1,b.a1,t),std::lerp(a.a2,b.a2,t)};
}
struct Cascade {
    std::array<DirectSection,24> state{};
    std::array<BiquadCoefficients,24> coeff{};
    std::array<bool,24> enabled{};
    double tick(double x) noexcept {
        for(std::size_t i=0;i<24;++i)if(enabled[i])x=state[i].tick(x,coeff[i]);
        return x;
    }
};
} // namespace wfaw::dsp::experiment
