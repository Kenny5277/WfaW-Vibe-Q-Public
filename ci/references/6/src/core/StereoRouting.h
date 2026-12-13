#pragma once
#include <cmath>
#include <complex>
#include <cstdint>
#include <numbers>
#include <optional>
#include <algorithm>
namespace wfaw::routing {
// Persistent VST3 parameter and schema 5 ordinals. Keep stable.
enum class Placement : std::uint8_t { stereo=0,left=1,right=2,mid=3,side=4 };
constexpr bool valid(Placement p) noexcept {return static_cast<unsigned>(p)<=4;}
constexpr bool monoActive(Placement p) noexcept {return p==Placement::stereo||p==Placement::mid;}
inline constexpr double rootHalf=std::numbers::sqrt2_v<double>*.5;
using Complex=std::complex<double>;
struct Matrix {
    Complex ll{1},lr{0},rl{0},rr{1};
};
inline Matrix multiply(const Matrix& a,const Matrix& b) noexcept {
    return {a.ll*b.ll+a.lr*b.rl,a.ll*b.lr+a.lr*b.rr,
            a.rl*b.ll+a.rr*b.rl,a.rl*b.lr+a.rr*b.rr};
}
inline std::optional<Matrix> matrix(Placement p,Complex h) noexcept {
    if(!valid(p)||!std::isfinite(h.real())||!std::isfinite(h.imag())) return std::nullopt;
    switch(p){
        case Placement::stereo:return Matrix{h,0.,0.,h};
        case Placement::left:return Matrix{h,0.,0.,1.};
        case Placement::right:return Matrix{1.,0.,0.,h};
        case Placement::mid:return Matrix{(h+1.)*.5,(h-1.)*.5,(h-1.)*.5,(h+1.)*.5};
        case Placement::side:return Matrix{(h+1.)*.5,(1.-h)*.5,(1.-h)*.5,(h+1.)*.5};
    }
    return std::nullopt;
}
// Filter callback must provide separate state for indices 0 and 1, return the
// filtered scalar, and remain audio-owner only. Placement stays fixed for each
// path lifetime; changes require a separate warm path and crossfade.
struct Pair {double l,r;};
template<class Filter> Pair process(Placement p,Pair in,Filter&& filter) noexcept {
    switch(p){
        case Placement::stereo:return {filter(in.l,0),filter(in.r,1)};
        case Placement::left:return {filter(in.l,0),in.r};
        case Placement::right:return {in.l,filter(in.r,1)};
        case Placement::mid:{const double x=in.l*rootHalf+in.r*rootHalf;
            const double y=filter(x,0);if(y==x)return in;
            const double d=(y-x)*rootHalf;return {in.l+d,in.r+d};}
        case Placement::side:{const double x=in.l*rootHalf-in.r*rootHalf;
            const double y=filter(x,1);if(y==x)return in;
            const double d=(y-x)*rootHalf;return {in.l+d,in.r-d};}
    }
    return in; // invalid placement rejected at control boundary
}
// S_lr = E[L * conj(R)]; matrix and spectrum use the same L/R basis.
struct Covariance {double ll{},rr{};Complex lr{};};
inline std::optional<double> outputPower(const Matrix& h,const Covariance& s) noexcept {
    if(!std::isfinite(s.ll)||!std::isfinite(s.rr)||s.ll<0||s.rr<0||
       !std::isfinite(s.lr.real())||!std::isfinite(s.lr.imag()))return std::nullopt;
    const double limit=std::sqrt(s.ll)*std::sqrt(s.rr);
    if(std::abs(s.lr)>limit*(1.+1e-12))return std::nullopt;
    auto row=[&](Complex a,Complex b){return std::norm(a)*s.ll+std::norm(b)*s.rr+2.*std::real(a*std::conj(b)*s.lr);};
    const double p=row(h.ll,h.lr)+row(h.rl,h.rr);
    if(!std::isfinite(p))return std::nullopt;
    return std::max(0.,p);
}
} // namespace wfaw::routing
