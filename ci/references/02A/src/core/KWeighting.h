#pragma once
#include "FilterDesign.h"
#include <array>
#include <span>
namespace wfaw::perceptual {
using dsp::BiquadCoefficients;
// Exact BS.1770-5 Annex 1 Tables 1/2 at 48 kHz. At other rates, map the
// reference digital polynomials back through the bilinear transform, then
// forward at the requested rate, preserving analog prototype / HF gain.
// This is an ungated weighted-energy ratio, not a complete LUFS meter.
inline constexpr BiquadCoefficients shelf48{1.53512485958697,-2.69169618940638,1.19839281085285,-1.69065929318241,0.73248077421585};
inline constexpr BiquadCoefficients hp48{1.,-2.,1.,-1.99004745483398,0.99007225036621};
inline BiquadCoefficients remap(BiquadCoefficients c,double fs) noexcept {
    if(fs==48000.)return c;
    const long double r=fs/48000.L;
    auto p=[r](long double a,long double b,long double c){
        const auto l=(a-b+c)*r*r,m=2*(a-c)*r,n=a+b+c;
        return std::array<long double,3>{l+m+n,2*(n-l),l-m+n};
    };
    auto b=p(c.b0,c.b1,c.b2),a=p(1,c.a1,c.a2);
    return {double(b[0]/a[0]),double(b[1]/a[0]),double(b[2]/a[0]),double(a[1]/a[0]),double(a[2]/a[0])};
}
struct Weight {
    BiquadCoefficients shelf{},hp{};double fs{};
    bool prepare(double rate) noexcept {
        if(!dsp::supportedSampleRate(rate))return false;
        auto a=remap(shelf48,rate),b=remap(hp48,rate);if(!a.stable()||!b.stable())return false;
        shelf=a;hp=b;fs=rate;return true;
    }
    std::optional<double> power(double f) const noexcept {
        auto a=dsp::response(shelf,f,fs),b=dsp::response(hp,f,fs);
        if(!a||!b)return {};
        const double p=std::norm((*a)*(*b));
        if(!std::isfinite(p))return {};
        return p;
    }
};
struct Section {
    double s1{},s2{};
    double tick(double x,const BiquadCoefficients& c) noexcept {
        double y=c.b0*x+s1;s1=c.b1*x-c.a1*y+s2;s2=c.b2*x-c.a2*y;
        if(std::abs(s1)<1e-300)s1=0;
        if(std::abs(s2)<1e-300)s2=0;
        return y;
    }
};
struct Meter {Section a,b;double tick(double x,const Weight& w) noexcept {return b.tick(a.tick(x,w.shelf),w.hp);}};
struct Correction {double db{},rawDb{};bool limited{};};
struct Powers { double in{}, out{}, kin{}, kout{}; };
inline std::optional<Correction> correction(double input,double output,double gate) noexcept {
    if(!std::isfinite(input)||!std::isfinite(output)||!std::isfinite(gate)||gate<=0||input<gate||output<0)return {};
    const auto raw=10*std::log10(input/std::max(output,input*1e-24));if(!std::isfinite(raw))return {};
    return Correction{std::clamp(raw,-12.,12.),raw,std::abs(raw)>12.};
}
// Keep the raw input floor and refuse numerically insignificant weighted
// input (including settled DC). Both FFT and replay use their original units.
inline std::optional<Correction> weightedCorrection(Powers p, double gate) noexcept {
    if (!std::isfinite(p.in) || !std::isfinite(p.out) || p.in < gate || p.out < 0) return {};
    return correction(p.kin, p.kout, gate);
}
inline bool prepareBinWeights(std::span<double> bins, double fs) noexcept {
    Weight weighting;
    if (bins.size() < 2 || !weighting.prepare(fs)) return false;
    const auto binHz = fs / (2 * (bins.size() - 1));
    for (std::size_t i = 0; i < bins.size(); ++i) {
        const auto power = weighting.power(i == bins.size() - 1 ? fs * .5 : binHz * i);
        if (!power) return false;
        bins[i] = *power;
    }
    return true;
}
}
