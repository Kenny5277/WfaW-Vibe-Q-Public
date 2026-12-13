#pragma once
#include "FilterDesign.h"
#include "RoutingMorph.h"
#include <array>
namespace wfaw::dsp {
enum class ThresholdDirection : std::uint8_t { above, below };

constexpr bool validThresholdDirection(ThresholdDirection direction) noexcept
{
    return direction == ThresholdDirection::above || direction == ThresholdDirection::below;
}

struct DynamicSettings {
    bool enabled=false;
    double rangeDb=-6., thresholdDb=-24., attackMs=10., releaseMs=100.;
    ThresholdDirection direction=ThresholdDirection::above;
    bool operator==(const DynamicSettings&) const = default;
};
inline bool validDynamics(const DynamicSettings& s) noexcept {
    return std::isfinite(s.rangeDb)&&std::abs(s.rangeDb)<=30.&&std::isfinite(s.thresholdDb)&&s.thresholdDb>=-100.&&s.thresholdDb<=0.
        &&std::isfinite(s.attackMs)&&s.attackMs>=.1&&s.attackMs<=2000.&&std::isfinite(s.releaseMs)&&s.releaseMs>=.1&&s.releaseMs<=5000.
        &&validThresholdDirection(s.direction);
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
    ThresholdDirection cachedDirection=ThresholdDirection::above;
    unsigned validSamples=0, settlingSamples=0;
    FilterShape lastShape=FilterShape::bell;
    bool initialized=false, crossing=false;

    double follow(double desired, double lo, double hi, double base) noexcept
    {
        const auto alpha = (!crossing && std::abs(desired) > std::abs(gain)) ? cur.attack : cur.release;
        const auto next = gain + alpha * (desired - gain);
        // A signed Below-range reversal can pass through zero at release speed.
        // Once it crosses, the ordinary bounds and attack rule take over.
        crossing = crossing && next != 0. && std::signbit(next) != std::signbit(to.range);
        gain = crossing ? std::clamp(next, -30.-base, 30.-base) : std::clamp(next, lo, hi);
        if (std::abs(gain) < 1e-14) { gain = 0.; crossing = false; }
        return gain;
    }
public:
    bool running() const noexcept {return cur.range!=0.||to.range!=0.||gain!=0.;}
    double modulation() const noexcept {return gain;}
    double detectorDb() const noexcept {return 10*std::log10(std::max(energy,1e-30));}
    double detectorPower() const noexcept { return energy; }
    void clearDetector() noexcept {for(auto& f:detector)f.clear();allpassState={};energy=0.;validSamples=0;}
    void clearHistory() noexcept {clearDetector();gain=0.;crossing=false;}
    void set(DynamicSettings s,double fs,unsigned ramp) noexcept {
        if(initialized&&s==target)return;
        const bool reversingBelow = s.direction == ThresholdDirection::below || target.direction == ThresholdDirection::below;
        target=s;const auto alpha=[&](double ms){return -std::expm1(-1/(fs*.001*ms));};
        to={s.enabled?s.rangeDb:0.,s.thresholdDb,alpha(s.attackMs),alpha(s.releaseMs)};
        crossing = (reversingBelow || crossing) && to.range != 0. && gain != 0.
            && std::signbit(gain) != std::signbit(to.range);
        if(!initialized){cur=from=to;cur.range=from.range=0.;initialized=true;}
        else from=cur;
        pos=0;length=ramp;
    }
    double tick(routing::Pair raw,routing::Projection route,unsigned channels,FilterShape shape,double f,double q,double base,double fs,
                bool available=true,bool valid=true) noexcept {
        if(pos<length){cur=blend(from,to,double(pos)/(length-1));++pos;}
        if(!running()){if(energy!=0.||validSamples!=0)clearHistory();return 0.;}
        const bool below = target.direction == ThresholdDirection::below;
        const double lo=std::max(-30-base,std::min(0.,cur.range)),hi=std::min(30-base,std::max(0.,cur.range));
        if(!std::isfinite(raw.l)||!std::isfinite(raw.r)||std::abs(raw.l)>1e100||std::abs(raw.r)>1e100){
            if(!below){clearHistory();return 0.;}
            valid=false;
        }
        const bool observed = available && valid && (channels==1 ? route.ll : route.ll+route.rr)>0.;
        if(below&&!observed){
            if(validSamples!=0)clearDetector();
            return follow(0.,lo,hi,base);
        }
        f=std::min(f,.49*fs);
        if(f!=lastF||q!=lastQ||shape!=lastShape){
            if(shape!=lastShape) validSamples=0;
            lastF=f;lastQ=q;lastShape=shape;
            const double g=std::tan(std::numbers::pi_v<double>*f/fs),k=std::numbers::sqrt2_v<double>;
            const double cap=std::clamp(.02*fs*std::sin(2*std::numbers::pi_v<double>*f/fs),1.,24.);
            // Before trusting a low reading, allow three time constants of
            // the slowest relevant detector pole or envelope accumulator.
            const double settling = shape==FilterShape::bell
                ? 3.*std::max(.005,std::min(q,cap)/(std::numbers::pi_v<double>*f))
                : 3.*std::max(shape==FilterShape::lowShelf?.04:.005,1./(std::numbers::sqrt2_v<double>*std::numbers::pi_v<double>*f));
            settlingSamples=static_cast<unsigned>(std::ceil(settling*fs));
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
        if(!std::isfinite(p)){
            if(!below){clearHistory();return 0.;}
            clearDetector();return follow(0.,lo,hi,base);
        }
        energy+=rms*(p-energy);
        if(energy<1e-300)energy=0.;
        if(observed){
            if(validSamples<settlingSamples) ++validSamples;
        }else validSamples=0;
        if(below&&(!target.enabled||validSamples<settlingSamples))return follow(0.,lo,hi,base);
        // Exact law, with comparisons in power domain for the flat regions.
        const double cap=std::max(-lo,hi);
        if(cur.threshold!=cachedThreshold||cap!=cachedCap||target.direction!=cachedDirection){
            cachedThreshold=cur.threshold;cachedCap=cap;cachedDirection=target.direction;
            floorPower=std::pow(10.,(below?cur.threshold+3.:cur.threshold-3.)/10.);
            const double overCap=cap>=3.?cap:std::sqrt(12.*cap)-3.;
            capPower=std::pow(10.,(below?cur.threshold-overCap:cur.threshold+overCap)/10.);}
        const double magnitude=cap==0.?0.:below
            ? (energy>=floorPower?0.:energy<=capPower?cap:std::min(cap,kneeOver(cur.threshold-detectorDb())))
            : (energy<=floorPower?0.:energy>=capPower?cap:std::min(cap,kneeOver(detectorDb()-cur.threshold)));
        const double desired=std::copysign(magnitude,crossing?to.range:cur.range);
        return follow(desired,lo,hi,base);
    }
};
} // dynamic_detail
} // wfaw::dsp
