#pragma once
#include <cmath>
#include <algorithm>
#include <optional>
namespace wfaw::mapping {
// Explicit geometric mappings, not JUCE skew approximations. Invalid inputs rejected.
struct Range {
    double lo,hi;bool logarithmic;
    std::optional<double> fromNormalized(double n) const noexcept {
        if(!std::isfinite(n)||n<0||n>1)return std::nullopt;
        if(n==0)return lo;
        if(n==1)return hi;
        return std::clamp(logarithmic?lo*std::exp(n*std::log(hi/lo)):lo+n*(hi-lo),lo,hi);
    }
    std::optional<double> toNormalized(double x) const noexcept {
        if(!std::isfinite(x)||x<lo||x>hi)return std::nullopt;
        if(x==lo)return 0.;
        if(x==hi)return 1.;
        return std::clamp(logarithmic?std::log(x/lo)/std::log(hi/lo):(x-lo)/(hi-lo),0.,1.);
    }
};
inline constexpr Range frequency{10,30000,true},gain{-30,30,false},q{.1,24,true};
inline constexpr Range dynamicThreshold{-100,0,false}, dynamicAttack{.1,2000,true}, dynamicRelease{.1,5000,true};
} // namespace wfaw::mapping
