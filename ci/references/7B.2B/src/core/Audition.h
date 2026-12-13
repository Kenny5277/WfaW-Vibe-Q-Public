#pragma once
#include "RoutingMorph.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <limits>
#include <numbers>
#include <type_traits>

namespace wfaw::audition {
inline double safeAuxiliarySample(double sample) noexcept
{
    return std::isfinite(sample) && std::abs(sample) <= 1e100 ? sample : 0.;
}

// Single audio owner. No allocation, locks, UI, or host parameter access.
// Normal is the already equalized audio; listen is a separate pre-EQ copy
// (or normal itself for post-EQ audition). Per-channel exact alias is allowed.
class Filter {
    struct State {double i1{},i2{};};
    std::array<State,2> state{};
    double fs{},g{},k{},tg{},tk{},mix{},targetMix{},stepG{},stepK{},stepMix{};
    unsigned channels{},ramp{},fade{},coeffLeft{},mixLeft{};
    bool ready{};
    routing::RoutingMorph route;
    static double clean(double x) noexcept {return std::abs(x)<1e-30?0.:x;}
public:
    bool prepare(double rate,unsigned ch) noexcept {
        if(!std::isfinite(rate)||rate<8000||rate>384000||(ch!=1&&ch!=2))return false;
        fs=rate;channels=ch;ready=true;ramp=unsigned(std::round(fs*.020));fade=unsigned(std::round(fs*.010));
        route.prepare(rate);
        forceDry();g=tg=std::tan(std::numbers::pi_v<double>*1000/fs);k=tk=1.;return true;
    }
    void forceDry() noexcept {mix=targetMix=0;mixLeft=coeffLeft=0;state={};}
    bool setTarget(bool on,double hz=1000,double q=1,
                   routing::Placement placement=routing::Placement::stereo) noexcept {
        if(!ready)return false;
        if(on&&(!routing::valid(placement)||(channels==1&&!routing::monoActive(placement))))return false;
        if(on&&(!std::isfinite(hz)||!std::isfinite(q)||hz<10||hz>30000||q<.1||q>24))return false;
        if(on){
            const double ng=std::tan(std::numbers::pi_v<double>*std::min(hz,.49*fs)/fs),nk=1/q;
            const auto target = channels == 1 ? routing::Placement::stereo : placement;
            if(mix==0&&targetMix==0){state={};g=tg=ng;k=tk=nk;coeffLeft=0;route.prepare(fs,target);}
            else if(ng!=tg||nk!=tk){tg=ng;tk=nk;coeffLeft=ramp;stepG=(tg-g)/ramp;stepK=(tk-k)/ramp;}
            route.setTarget(target);
        }
        const double want=on?1.:0.;
        if(want!=targetMix){targetMix=want;mixLeft=fade;stepMix=(targetMix-mix)/fade;}
        return true;
    }
    bool active() const noexcept {return mix!=0||targetMix!=0;}
    static constexpr unsigned latencySamples() noexcept{return 0;}
    template<class T, class Align = std::nullptr_t>
    bool process(T* const* normal,const T* const* listen,unsigned ch,std::size_t n,
                 bool auxiliary=false, Align align=nullptr) noexcept {
        static_assert(std::is_same_v<T,float>||std::is_same_v<T,double>);
        if(!ready||ch!=channels)return false;
        if(n==0||!active())return true; // do not read/write dry audio at all
        if(!normal||!listen||!normal[0]||!listen[0]||(ch==2&&(!normal[1]||!listen[1]||normal[0]==normal[1]||normal[0]==listen[1]||normal[1]==listen[0])))return false;
        for(std::size_t j=0;j<n;++j){
            if(coeffLeft){if(--coeffLeft==0){g=tg;k=tk;}else{g+=stepG;k+=stepK;}}
            if(mixLeft){if(--mixLeft==0)mix=targetMix;else mix+=stepMix;}
            if(mix==0&&targetMix==0){state={};return true;}
            const double a1=1/(1+g*(g+k)),a2=g*a1,a3=g*a2;
            const auto projection = route.next();
            std::array<T, 2> aligned{};
            if constexpr (!std::is_same_v<Align, std::nullptr_t>)
                aligned = align(std::array{listen[0][j], ch == 2 ? listen[1][j] : T(0)});
            std::array<double,2> filtered{};
            std::array<bool,2> validChannel{};
            for(unsigned c=0;c<ch;++c){
                auto& s=state[c];
                double x;
                if constexpr (std::is_same_v<Align, std::nullptr_t>) x=listen[c][j];
                else x=aligned[c];
                const double dry=normal[c][j];
                if(auxiliary) x=safeAuxiliarySample(x);
                if(!std::isfinite(x)||!std::isfinite(dry)){s={};normal[c][j]=T(0);continue;}
                const double v3=x-s.i2,v1=a1*s.i1+a2*v3,v2=s.i2+a2*s.i1+a3*v3;
                const double n1=2*v1-s.i1,n2=2*v2-s.i2,y=k*v1; // unity peak bandpass
                if(!std::isfinite(n1)||!std::isfinite(n2)||!std::isfinite(y)) {s={};normal[c][j]=T(0);continue;}
                s={clean(n1),clean(n2)};
                filtered[c]=y;
                validChannel[c]=true;
            }
            const auto projected = routing::applyProjection(projection, {0,0}, {filtered[0],filtered[1]});
            const std::array wet{projected.l, projected.r};
            for(unsigned c=0;c<ch;++c) {
                if(!validChannel[c])continue;
                const double out=std::lerp(double(normal[c][j]),wet[c],mix);
                if(!std::isfinite(out)||std::abs(out)>std::numeric_limits<T>::max()) {state[c]={};normal[c][j]=T(0);}
                else normal[c][j]=static_cast<T>(out);
            }
        }
        return true;
    }
};
}
