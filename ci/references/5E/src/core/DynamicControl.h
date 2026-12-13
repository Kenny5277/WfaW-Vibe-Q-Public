#pragma once
#include "FilterDesign.h"
#include "RoutingMorph.h"
#include <array>
namespace wfaw::dsp {
// Candidate manual dynamics. No host state or parameters allocated here.
struct DynamicSettings {
    bool enabled=false;
    double rangeDb=-6., thresholdDb=-24., attackMs=10., releaseMs=100.;
    bool operator==(const DynamicSettings&) const = default;
};
inline bool validDynamics(const DynamicSettings& s) noexcept {
    return std::isfinite(s.rangeDb)&&std::abs(s.rangeDb)<=30.&&std::isfinite(s.thresholdDb)&&s.thresholdDb>=-100.&&s.thresholdDb<=0.
        &&std::isfinite(s.attackMs)&&s.attackMs>=.1&&s.attackMs<=2000.&&std::isfinite(s.releaseMs)&&s.releaseMs>=.1&&s.releaseMs<=5000.;
}
inline bool dynamicShape(FilterShape s) noexcept {return static_cast<unsigned>(s)<=2;}
namespace dynamic_detail {
struct Filter {
    double a1=1.,a2=0.,a3=0.,m0=0.,m1=0.,m2=0.,i1=0.,i2=0.;
    void design(double g,double k,double hp,double bp,double lp) noexcept {
        a1=1/(1+g*(g+k));a2=g*a1;a3=g*a2;m0=hp;m1=bp-hp*k;m2=lp-hp;
    }
    double tick(double x) noexcept {
        const double v3=x-i2,v1=a1*i1+a2*v3,v2=i2+a2*i1+a3*v3;
        const double y=m0*x+m1*v1+m2*v2;
        i1=2*v1-i1;i2=2*v2-i2;
        if(!std::isfinite(y)||!std::isfinite(i1)||!std::isfinite(i2)){clear();return 0.;}
        if(std::abs(i1)<1e-300)i1=0.;if(std::abs(i2)<1e-300)i2=0.;return y;
    }
    void clear() noexcept {i1=i2=0.;}
};
inline double power(routing::Projection p,routing::Pair x,unsigned channels) noexcept {
    if(channels==1)return p.ll*x.l*x.l;
    const double trace=p.ll+p.rr;
    if(trace<=0.)return 0.;
    // Numerically nonnegative even for highly correlated inputs. Projection morph
    // is positive semidefinite; normalized trace makes linked Stereo mean power.
    return std::max(0.,(p.ll*x.l*x.l+2*p.lr*x.l*x.r+p.rr*x.r*x.r)/trace);
}
inline double kneeOver(double x) noexcept {
    constexpr double half=3.;
    if(x<=-half)return 0.;if(x>=half)return x;
    return (x+half)*(x+half)/12.;
}
struct Controls {double range=0.,threshold=-24.,attack=0.,release=0.;};
inline Controls blend(Controls a,Controls b,double t) noexcept {
    return {std::lerp(a.range,b.range,t),std::lerp(a.threshold,b.threshold,t),std::lerp(a.attack,b.attack,t),std::lerp(a.release,b.release,t)};
}
class Controller {
    DynamicSettings target{}; Controls cur{},from{},to{};unsigned pos=0,length=0;
    std::array<Filter,2> detector{};std::array<double,2> allpassState{};
    double lastF=-1,lastQ=-1,rms=0.,ap=0.,energy=0.,gain=0.;
    double cachedThreshold=999.,floorPower=0.,capPower=0.,cachedCap=-1.;
    FilterShape lastShape=FilterShape::bell;
    bool initialized=false;
public:
    bool running() const noexcept {return cur.range!=0.||to.range!=0.||gain!=0.;}
    double modulation() const noexcept {return gain;}
    double detectorDb() const noexcept {return 10*std::log10(std::max(energy,1e-30));}
    double detectorPower() const noexcept { return energy; }
    void clearDetector() noexcept {for(auto& f:detector)f.clear();allpassState={};energy=0.;}
    void clearHistory() noexcept {clearDetector();gain=0.;}
    void set(DynamicSettings s,double fs,unsigned ramp) noexcept {
        if(initialized&&s==target)return;
        target=s;const auto alpha=[&](double ms){return -std::expm1(-1/(fs*.001*ms));};
        to={s.enabled?s.rangeDb:0.,s.thresholdDb,alpha(s.attackMs),alpha(s.releaseMs)};
        if(!initialized){cur=from=to;cur.range=from.range=0.;initialized=true;}
        else from=cur;
        pos=0;length=ramp;
    }
    double tick(routing::Pair raw,routing::Projection route,unsigned channels,FilterShape shape,double f,double q,double base,double fs) noexcept {
        if(pos<length){cur=blend(from,to,double(pos)/(length-1));++pos;}
        if(!running()){if(energy!=0.)clearHistory();return 0.;}
        if(!std::isfinite(raw.l)||!std::isfinite(raw.r)||std::abs(raw.l)>1e100||std::abs(raw.r)>1e100){clearHistory();return 0.;}
        f=std::min(f,.49*fs);
        if(f!=lastF||q!=lastQ||shape!=lastShape){
            lastF=f;lastQ=q;lastShape=shape;
            const double g=std::tan(std::numbers::pi_v<double>*f/fs),k=std::numbers::sqrt2_v<double>;
            const double cap=std::clamp(.02*fs*std::sin(2*std::numbers::pi_v<double>*f/fs),1.,24.);
            for(auto& d:detector){if(shape==FilterShape::bell){const double dk=1/std::min(q,cap);d.design(g,dk,0,dk,0);}
                else if(shape==FilterShape::lowShelf)d.design(g,k,0,0,1);else d.design(g,k,1,0,0);}
            // Candidate: quadrature bells; conservative 40 ms low shelf average,
            // high shelf 5 ms (not a universal distortion bound).
            ap=(g-1)/(g+1);rms=-std::expm1(-1/(fs*(shape==FilterShape::lowShelf?.04:.005)));
        }
        routing::Pair y{detector[0].tick(raw.l),channels==2?detector[1].tick(raw.r):0.};
        double p=power(route,y,channels);
        if(shape==FilterShape::bell){auto tick=[&](double x,unsigned i){const double v=ap*x+allpassState[i];allpassState[i]=x-ap*v;return v;};
            const routing::Pair v{tick(y.l,0),channels==2?tick(y.r,1):0.};p=.5*(p+power(route,v,channels));}
        if(!std::isfinite(p)){clearHistory();return 0.;}
        energy+=rms*(p-energy);
        if(energy<1e-300)energy=0.;
        const double lo=std::max(-30-base,std::min(0.,cur.range)),hi=std::min(30-base,std::max(0.,cur.range));
        // Exact law, with comparisons in power domain for the flat regions.
        const double cap=std::max(-lo,hi);
        if(cur.threshold!=cachedThreshold||cap!=cachedCap){cachedThreshold=cur.threshold;cachedCap=cap;
            floorPower=std::pow(10.,(cur.threshold-3.)/10.);
            const double overCap=cap>=3.?cap:std::sqrt(12.*cap)-3.;
            capPower=std::pow(10.,(cur.threshold+overCap)/10.);}
        const double magnitude=cap==0.||energy<=floorPower?0.:energy>=capPower?cap:std::min(cap,kneeOver(detectorDb()-cur.threshold));
        const double desired=std::copysign(magnitude,cur.range);
        gain=std::clamp(gain+(std::abs(desired)>std::abs(gain)?cur.attack:cur.release)*(desired-gain),lo,hi);
        if(std::abs(gain)<1e-14)gain=0.;return gain;
    }
};
} // dynamic_detail
} // wfaw::dsp
