#pragma once
#include "DetectorSource.h"
#include "FilterDesign.h"
#include "OutputGain.h"
#include "AutoGainStage.h"
#include "RoutingMorph.h"
#include "DynamicControl.h"
#include <algorithm>
#include <array>
#include <type_traits>
#include <cstddef>

// Phase 1C standalone audio-thread-owned engine. No JUCE or heap ownership.
namespace wfaw::dsp {
inline constexpr std::size_t bandCount=24;
struct BandTarget {
    bool present=false, enabled=true;
    BandSpec spec{};
    routing::Placement placement=routing::Placement::stereo;
    DynamicSettings dynamics{};
    DetectorSource detectorSource = DetectorSource::internal;
};
struct EqTargets { std::array<BandTarget,bandCount> bands{}; bool bypass=false; };
struct EngineOptions { double parameterMs=20., topologyMs=10., bypassMs=10.; unsigned controlInterval=4; double routingMs=20.; };
struct EngineStats { std::uint64_t invalidInput=0, overflow=0, coefficientDesigns=0, invalidSidechain=0; };
inline bool sameSpec(const BandSpec& a,const BandSpec& b) noexcept {
    return a.shape==b.shape && a.frequencyHz==b.frequencyHz && a.gainDb==b.gainDb && a.q==b.q;
}
inline bool validSpec(const BandSpec& b) noexcept {
    return static_cast<unsigned>(b.shape)<=4 && std::isfinite(b.frequencyHz) && b.frequencyHz>=10. && b.frequencyHz<=30000.
        && std::isfinite(b.gainDb) && std::abs(b.gainDb)<=30. && std::isfinite(b.q) && b.q>=.1 && b.q<=24.;
}
inline bool active(const BandTarget& t) noexcept { return t.present&&t.enabled; }
inline bool sameStaticBand(const BandTarget& a, const BandTarget& b) noexcept {
    return a.present==b.present&&a.enabled==b.enabled&&sameSpec(a.spec,b.spec)&&a.placement==b.placement;
}
inline bool sameTarget(const BandTarget& a, const BandTarget& b) noexcept {
    return sameStaticBand(a,b)&&a.dynamics==b.dynamics&&a.detectorSource==b.detectorSource;
}
namespace engine_detail {
struct Raw { double g=1,k=1,hp=1,bp=1,lp=1; };
inline Raw rawDesign(const BandSpec& b,double fs) noexcept {
    const double A=std::pow(10.,b.gainDb/40.), B=std::sqrt(A);
    Raw r{std::tan(std::numbers::pi_v<double>*std::min(b.frequencyHz,.49*fs)/fs),std::numbers::sqrt2_v<double>,1,0,1};
    switch(b.shape) {
        case FilterShape::bell:r.k=1/(A*b.q);r.bp=A/b.q;break;
        case FilterShape::lowShelf:r.g/=B;r.bp=r.k*A;r.lp=A*A;break;
        case FilterShape::highShelf:r.g*=B;r.hp=A*A;r.bp=r.k*A;break;
        case FilterShape::lowCut:r.lp=0;break;
        case FilterShape::highCut:r.hp=0;break;
    } return r;
}
inline Raw blend(Raw a,Raw b,double t) noexcept {
    return {std::lerp(a.g,b.g,t),std::lerp(a.k,b.k,t),std::lerp(a.hp,b.hp,t),std::lerp(a.bp,b.bp,t),std::lerp(a.lp,b.lp,t)};
}
struct Coeff {double a1=1,a2=0,a3=0,m0=1,m1=0,m2=0;};
inline Coeff coeff(Raw r) noexcept {
    double a1=1/(1+r.g*(r.g+r.k)),a2=r.g*a1;
    return {a1,a2,r.g*a2,r.hp,r.bp-r.hp*r.k,r.lp-r.hp};
}
inline bool identity(const BandSpec& b) noexcept {return b.gainDb==0. && static_cast<unsigned>(b.shape)<=2;}
inline double clean(double v) noexcept {return std::abs(v)<std::numeric_limits<double>::min()?0.:v;}
struct State {
    double i1=0,i2=0;
    double tick(double x,Coeff c,bool& bad) noexcept {
        const double v3=x-i2,v1=c.a1*i1+c.a2*v3,v2=i2+c.a2*i1+c.a3*v3;
        const double y=c.m0*x+c.m1*v1+c.m2*v2,n1=2*v1-i1,n2=2*v2-i2;
        if(!std::isfinite(y)||!std::isfinite(n1)||!std::isfinite(n2)){bad=true;*this={};return 0.;}
        i1=clean(n1);i2=clean(n2);return y;
    }
};
struct Physical {double lf=0,db=0,lq=0;};
inline Physical encode(BandSpec b) noexcept {return {std::log(b.frequencyHz),b.gainDb,std::log(b.q)};}
inline Physical blend(Physical a,Physical b,double t) noexcept {return {std::lerp(a.lf,b.lf,t),std::lerp(a.db,b.db,t),std::lerp(a.lq,b.lq,t)};}
inline BandSpec decode(Physical p,FilterShape shape) noexcept {return {shape,std::clamp(std::exp(p.lf),10.,30000.),std::clamp(p.db,-30.,30.),std::clamp(std::exp(p.lq),.1,24.)};}
inline void increment(std::uint64_t& n) noexcept {if(n!=std::numeric_limits<std::uint64_t>::max())++n;}
struct Path {
    bool on=false, exactDry=true;
    BandSpec target{}; Physical current{},from{},to{};
    Raw raw{},segmentFrom{},segmentTo{}; Coeff c{};
    unsigned pos=0,length=0,knotStart=0,knotEnd=0;
    std::array<State,2> state{};
    dynamic_detail::Controller dynamics{};
    Coeff applied{}; Raw appliedRaw{}; bool dynamicTick=false;
    double detectorLf=999.,detectorLq=999.,detectorF=1000.,detectorQ=1.;
    double lastDelta=999.; Raw lastBase{};
    // Transform the existing interpolated raw coefficients by an additional gain
    // factor. At settled base parameters this equals the exact TPT design at
    // base+delta; during base ramps it intentionally modulates the interpolant.
    void modulate(DynamicSettings settings,routing::Pair input,routing::Projection projection,unsigned channels,double fs,unsigned ramp,
                  bool available,bool valid) noexcept {
        if(!on||!dynamicShape(target.shape)){dynamicTick=false;return;}
        if(!settings.enabled&&!dynamics.running()){dynamicTick=false;return;}
        dynamics.set(settings,fs,ramp);
        if(current.lf!=detectorLf){detectorLf=current.lf;detectorF=std::exp(current.lf);}
        if(current.lq!=detectorLq){detectorLq=current.lq;detectorQ=std::exp(current.lq);}
        const auto d=dynamics.tick(input,projection,channels,target.shape,detectorF,detectorQ,current.db,fs,available,valid);
        const bool wasDynamic=dynamicTick;dynamicTick=dynamics.running();
        if(!dynamicTick){if(wasDynamic&&exactDry)state={};return;}
        if(wasDynamic&&d==lastDelta&&raw.g==lastBase.g&&raw.k==lastBase.k&&raw.hp==lastBase.hp&&raw.bp==lastBase.bp&&raw.lp==lastBase.lp)return;
        lastDelta=d;lastBase=raw;appliedRaw=raw;
        if(d!=0.){const double A=std::pow(10.,d/40.);
            switch(target.shape){case FilterShape::bell:appliedRaw.k/=A;appliedRaw.bp*=A;break;
                case FilterShape::lowShelf:appliedRaw.g/=std::sqrt(A);appliedRaw.bp*=A;appliedRaw.lp*=A*A;break;
                case FilterShape::highShelf:appliedRaw.g*=std::sqrt(A);appliedRaw.hp*=A*A;appliedRaw.bp*=A;break;
                default:break;}}
        applied=coeff(appliedRaw);
    }
    void init(bool enabled,BandSpec b,double fs,EngineStats& stats) noexcept {
        *this={};on=enabled;target=b;current=from=to=encode(b);
        if(on){raw=rawDesign(b,fs);c=coeff(raw);increment(stats.coefficientDesigns);exactDry=identity(b);}
    }
    void retarget(BandSpec b,unsigned samples) noexcept {
        if(sameSpec(target,b))return;
        target=b;from=current;to=encode(b);pos=1;length=samples;knotStart=knotEnd=0;
        // Called after the current sample coefficient has advanced. The next sample
        // moves toward the new target, even if retargeted on every sample.
    }
    void advance(double fs,unsigned interval,EngineStats& stats) noexcept {
        if(!on||!length)return;
        if(pos==0) {++pos; return;} // first sample uses prior coefficient exactly
        const unsigned last=length-1;
        if(pos==last) {
            current=to;raw=rawDesign(target,fs);increment(stats.coefficientDesigns);c=coeff(raw);
            exactDry=identity(target);if(exactDry&&!dynamicTick)state={};length=pos=0;return;
        }
        if(pos>knotEnd){
            knotStart=pos-1;knotEnd=std::min(last,knotStart+interval);
            segmentFrom=raw;
            auto next=knotEnd==last?target:decode(blend(from,to,double(knotEnd)/last),target.shape);
            segmentTo=rawDesign(next,fs);increment(stats.coefficientDesigns);
        }
        current=blend(from,to,double(pos)/last);
        raw=blend(segmentFrom,segmentTo,double(pos-knotStart)/(knotEnd-knotStart));
        c=coeff(raw);
        // An inaudible parameter change between two unity-gain designs stays dry.
        exactDry=exactDry&&identity(target);++pos;
    }
    double tick(double x,unsigned ch,bool& bad) noexcept {
        if(!on)return x;
        if(dynamicTick){const auto y=state[ch].tick(x,applied,bad);return exactDry&&dynamics.modulation()==0.?x:y;}
        return exactDry?x:state[ch].tick(x,c,bad);
    }
    bool isDry() const noexcept {return !on||(exactDry&&(!dynamicTick||dynamics.modulation()==0.));}
    std::complex<double> frozen(double f,double fs) const noexcept {
        if(isDry())return 1.;
        const auto& raw=dynamicTick?appliedRaw:this->raw;
        if(f==0)return raw.lp;
        if(f==fs*.5)return raw.hp;
        const double u=std::tan(std::numbers::pi_v<double>*f/fs)/raw.g;
        const std::complex<double> s(0,u);const auto s2=s*s;
        return (raw.hp*s2+raw.bp*s+raw.lp)/(s2+raw.k*s+1.);
    }
};
struct Slot {
    Path a{},b{}; BandTarget desired{}; routing::RoutingMorph route{}; routing::Projection projection{}; unsigned fadePos=0,fadeLength=0; double mix=0;
    unsigned detectorKey = 0;
    bool needsWork() const noexcept {return (active(desired)&&desired.dynamics.enabled&&dynamicShape(desired.spec.shape)&&desired.dynamics.rangeDb!=0.)||a.dynamics.running()||b.dynamics.running()||!route.settled()||fadeLength||a.length||a.on!=active(desired)||(a.on&&!sameSpec(a.target,desired.spec))||(a.on&&!a.exactDry);}
    void init(BandTarget t,double fs,EngineStats& stats) noexcept {*this={};desired=t;a.init(active(t),t.spec,fs,stats);}
    void initRoute(double fs,unsigned channels,double ms) noexcept {
        route.prepare(fs,effective(desired.placement,channels),ms);projection=route.last();
    }
    static routing::Placement effective(routing::Placement p,unsigned ch) noexcept {
        return ch==2?p:(routing::monoActive(p)?routing::Placement::stereo:routing::Placement::right);
    }
    void updateRoute(unsigned ch) noexcept {route.setTarget(effective(desired.placement,ch));}
    bool stereo() const noexcept {return route.settled()&&projection.ll==1&&projection.lr==0&&projection.rr==1;}
    void begin(double fs,unsigned fade,EngineStats& stats) noexcept {
        if(fadeLength)return;
        const bool want=active(desired);
        if(want!=a.on||(want&&a.target.shape!=desired.spec.shape)) {
            b.init(want,desired.spec,fs,stats);fadePos=0;fadeLength=fade;mix=0;
        }
    }
    void advance(double fs,unsigned ramp,unsigned fade,unsigned interval,EngineStats& stats) noexcept {
        if(!route.settled())projection=route.next();
        begin(fs,fade,stats);a.advance(fs,interval,stats);
        if(fadeLength){b.advance(fs,interval,stats);mix=double(fadePos)/(fadeLength-1);}
        else if(a.on){a.retarget(desired.spec,ramp);}
    }
    double tick(double x,unsigned ch,bool& bad) noexcept {
        const auto y=a.tick(x,ch,bad);if(!fadeLength)return y;
        const auto z=b.tick(x,ch,bad);if(mix==0.)return y;if(mix==1.)return z;
        if(a.isDry()&&b.isDry())return x;
        return std::lerp(y,z,mix);
    }
    void setDetectorInput(unsigned mainChannels, unsigned auxChannels) noexcept
    {
        const auto key = desired.detectorSource == DetectorSource::internal ? 0u
            : 1u + 5u * auxChannels + ((auxChannels == 1 || mainChannels == 1)
                                     ? static_cast<unsigned>(desired.placement) : 0u);
        if (key == detectorKey) return;
        detectorKey = key;
        a.dynamics.clearDetector();
        b.dynamics.clearDetector();
    }
    void modulate(routing::Pair input,unsigned channels,double fs,unsigned ramp,
                  routing::Projection detectorProjection,bool available=true,bool valid=true) noexcept {
        available = available && route.settled() && !fadeLength;
        a.modulate(desired.dynamics,input,detectorProjection,channels,fs,ramp,available,valid);
        if(fadeLength)b.modulate(desired.dynamics,input,detectorProjection,channels,fs,ramp,available,valid);
    }
    void finish() noexcept {if(fadeLength&&++fadePos==fadeLength){a=b;b={};fadeLength=fadePos=0;mix=0;}}
    void clearChannel(unsigned ch) noexcept {a.state[ch]={};b.state[ch]={};a.dynamics.clearHistory();b.dynamics.clearHistory();}
    std::complex<double> frozen(double f,double fs) const noexcept {auto h=a.frozen(f,fs);return fadeLength?h*(1.-mix)+b.frozen(f,fs)*mix:h;}
};
} // namespace engine_detail

// Frozen response descriptor, not a transfer function for time-varying audio.
// EQ-only; excludes output trim, Auto Gain and audition override.
struct FrozenPath {
    engine_detail::Raw raw{}; bool dry=true;
    std::complex<double> response(double f,double fs) const noexcept {
        if(dry)return 1.; if(f==0.)return raw.lp; if(f==fs*.5)return raw.hp;
        const std::complex<double> z(0.,std::tan(std::numbers::pi_v<double>*f/fs)/raw.g);
        const auto z2=z*z;return (raw.hp*z2+raw.bp*z+raw.lp)/(z2+raw.k*z+1.);
    }
};
struct FrozenSlot {
    FrozenPath a{},b{}; routing::Projection projection{}; double mix=0., modulation=0., detector=-300., baseDb=0.;
    bool fading=false, meterValid=false;
    std::complex<double> response(double f,double fs) const noexcept {
        const auto h=a.response(f,fs);return fading?h*(1.-mix)+b.response(f,fs)*mix:h;
    }
};
struct ResponseFrame {
    std::uint64_t generation=0, sample=0; double fs=0.,wet=0.; unsigned channels=0;
    bool valid=false;
    std::array<FrozenSlot,bandCount> slots{};
    std::optional<routing::Matrix> matrix(double f) const noexcept {
        if(!valid||channels!=2||!supportedSampleRate(fs)||!std::isfinite(f)||f<0.||f>fs*.5)return std::nullopt;
        routing::Matrix h; if(wet==0.)return h;
        for(const auto& s:slots)h=routing::multiply(routing::matrix(s.projection,s.response(f,fs)),h);
        h.ll=1.+wet*(h.ll-1.);h.rr=1.+wet*(h.rr-1.);h.lr*=wet;h.rl*=wet;
        for(auto v:{h.ll,h.lr,h.rl,h.rr})if(!std::isfinite(v.real())||!std::isfinite(v.imag()))return std::nullopt;
        return h;
    }
    std::optional<std::complex<double>> mono(double f) const noexcept {
        if(!valid||channels!=1||!supportedSampleRate(fs)||!std::isfinite(f)||f<0.||f>fs*.5)return std::nullopt;
        std::complex<double> h=1.;if(wet==0.)return h;
        for(const auto& s:slots)h*=1.+s.projection.ll*(s.response(f,fs)-1.);
        h=1.+wet*(h-1.);if(!std::isfinite(h.real())||!std::isfinite(h.imag()))return std::nullopt;return h;
    }
};

class EqEngine {
    std::array<engine_detail::Slot,bandCount> slots_{};
    EqTargets targets_{}; EngineStats stats_{}; EngineOptions opt_{};
    double fs_=0,wet_=1,wetFrom_=1,wetTo_=1;
    unsigned channels_=0,ramp_=0,fade_=0,bypassLength_=0,bypassPos_=0;
    bool prepared_=false, bypassRamping_=false;
    static unsigned duration(double fs,double ms) noexcept {return std::max(2u,static_cast<unsigned>(std::round(fs*ms*.001))+1u);}
    static bool validBand(const BandTarget& b) noexcept
    {
        return validSpec(b.spec) && routing::valid(b.placement) && validDynamics(b.dynamics)
            && validDetectorSource(b.detectorSource);
    }
    static bool valid(const EqTargets& t) noexcept {return std::all_of(t.bands.begin(), t.bands.end(), validBand);}
    void clearChannel(unsigned ch) noexcept {for(auto& s:slots_)s.clearChannel(ch);}
public:
    // All methods except external use of detached copies are single-owner calls.
    // prepare/reset may only run with processing stopped. No cross-thread publication here.
    bool prepare(double fs,unsigned channels,const EqTargets& initial={},EngineOptions o={}) noexcept {
        if(!supportedSampleRate(fs)||(channels!=1&&channels!=2)||!valid(initial)||!std::isfinite(o.parameterMs)||!std::isfinite(o.topologyMs)||!std::isfinite(o.bypassMs)||o.parameterMs<.1||o.parameterMs>200||o.topologyMs<.1||o.topologyMs>200||o.bypassMs<.1||o.bypassMs>200||!std::isfinite(o.routingMs)||o.routingMs<1||o.routingMs>200||o.controlInterval<1||o.controlInterval>64)return false;
        fs_=fs;channels_=channels;opt_=o;ramp_=duration(fs,o.parameterMs);fade_=duration(fs,o.topologyMs);bypassLength_=duration(fs,o.bypassMs);prepared_=true;reset(initial);return true;
    }
    bool reset(const EqTargets& t) noexcept {
        if(!prepared_||!valid(t))return false;
        targets_=t;stats_={};for(std::size_t i=0;i<bandCount;++i){slots_[i].init(t.bands[i],fs_,stats_);slots_[i].initRoute(fs_,channels_,opt_.routingMs);}
        wet_=wetFrom_=wetTo_=t.bypass?0.:1.;bypassPos_=0;bypassRamping_=false;return true;
    }
    bool setTargets(const EqTargets& t) noexcept {
        if(!prepared_||!valid(t))return false;
        for(std::size_t i=0;i<bandCount;++i){slots_[i].desired=t.bands[i];slots_[i].updateRoute(channels_);}
        targets_=t;return true;
    }
    bool setBand(std::size_t i,const BandTarget& t) noexcept {
        if(!prepared_||i>=bandCount||!validBand(t))return false;
        targets_.bands[i]=t;slots_[i].desired=t;slots_[i].updateRoute(channels_);return true;
    }
    bool setBypass(bool b) noexcept {
        if(!prepared_)return false;
        targets_.bypass=b;return true;
    }
    // Audio-owner only; call at decimated sample boundary AFTER process().
    // Owner marks recovery/audition/restore discontinuities and supplies epoch and sample count.
    ResponseFrame responseFrame(std::uint64_t generation,std::uint64_t sample,bool usable=true) const noexcept {
        ResponseFrame frame;frame.generation=generation;frame.sample=sample;frame.fs=fs_;frame.channels=channels_;frame.wet=wet_;
        frame.valid=prepared_&&usable;
        for(unsigned i=0;i<bandCount;++i){const auto& s=slots_[i];auto& d=frame.slots[i];
            auto copy=[](const engine_detail::Path& p){return FrozenPath{p.dynamicTick?p.appliedRaw:p.raw,p.isDry()};};
            d.a=copy(s.a);d.b=copy(s.b);d.projection=s.projection;d.fading=s.fadeLength!=0;d.mix=s.mix;
            d.modulation=dynamicDb(i);d.baseDb=s.a.current.db;
            // During a topology fade no single meaningful detector/parameter marker exists.
            d.meterValid=frame.valid&&wet_==1.&&!d.fading&&s.a.on&&s.a.dynamicTick&&s.route.settled()
                         && (s.desired.detectorSource == DetectorSource::external
                             ? s.detectorKey >= 6 : (channels_==2||s.projection.ll>0.));
            if(d.meterValid)d.detector=detectorDb(i);
        }
        return frame;
    }
    // Audio-owner only. Static targets never include the instantaneous modulation.
    double dynamicDb(unsigned i) const noexcept {if(i>=bandCount)return 0.;const auto& s=slots_[i];return s.fadeLength?std::lerp(s.a.dynamics.modulation(),s.b.dynamics.modulation(),s.mix):s.a.dynamics.modulation();}
    // Research only: read on audio owner at fixed sample intervals, settled topology.
    double detectorDb(unsigned i) const noexcept {return i<bandCount?slots_[i].a.dynamics.detectorDb():-300.;}
    double learningDetectorPower(unsigned i) const noexcept
    {
        if (i >= bandCount) return 0.;
        const auto& slot = slots_[i];
        const auto& path = slot.a;
        return slot.fadeLength == 0 && slot.route.settled() && path.dynamicTick
            && path.current.lf == path.to.lf && path.current.lq == path.to.lq
            ? path.dynamics.detectorPower() : 0.;
    }
    const EqTargets& targets() const noexcept {return targets_;}
    EngineStats stats() const noexcept {return stats_;}
    bool settled() const noexcept {
        if(bypassRamping_||wetTo_!=(targets_.bypass?0.:1.))return false;
        for(const auto& s:slots_)if(!s.route.settled()||s.fadeLength||s.a.length||s.a.on!=active(s.desired)||(s.a.on&&!sameSpec(s.a.target,s.desired.spec)))return false;
        return true;
    }
    static constexpr unsigned latencySamples() noexcept {return 0;}
    // In-place planar float/double host buffers. No frame cap or heap scratch.
    // Channel ranges must be valid and nonoverlapping for the entire frame count.
    // Events are supplied between calls by the owner, splitting at known sample offsets.
    template<class T, class AfterEq = std::nullptr_t> bool process(T* const* data,unsigned channels,std::size_t frames,
                                  gain::OutputGain* trim=nullptr, gain::AutoGainStage* automatic=nullptr,
                                  SidechainInput<T> sidechain = {}, AfterEq afterEq = nullptr) noexcept {
        static_assert(std::is_same_v<T,float>||std::is_same_v<T,double>);
        constexpr bool usesDelayedOutput = !std::is_same_v<AfterEq, std::nullptr_t>;
        if(!prepared_||channels!=channels_)return false;
        if(frames==0)return true;
        if(!data||!data[0]||(channels==2&&(!data[1]||data[0]==data[1])))return false;
        std::array<unsigned,bandCount> indices{};unsigned count=0;
        bool mixed=false;std::array<unsigned,bandCount> dynIndices{}, externalIndices{};unsigned dynCount=0, externalCount=0;
        const auto auxChannels = sidechain.channels();
        for(unsigned i=0;i<bandCount;++i)if(slots_[i].needsWork()){
            auto& s=slots_[i];indices[count++]=i;mixed|=!s.stereo();
            if(s.desired.dynamics.enabled||s.a.dynamics.running()||s.b.dynamics.running()){
                s.setDetectorInput(channels, auxChannels);
                if (s.desired.detectorSource == DetectorSource::external) externalIndices[externalCount++] = i;
                else dynIndices[dynCount++]=i;
            }
        }
        for(std::size_t n=0;n<frames;++n){
            bool validSidechain = true;
            const double autoScale=automatic ? automatic->nextScale() : 1.;
            const double manualScale=trim ? trim->nextScale() : 1.;
            const double scale=autoScale*manualScale;
            if(bypassRamping_){wet_=std::lerp(wetFrom_,wetTo_,double(bypassPos_)/(bypassLength_-1));if(++bypassPos_==bypassLength_)bypassRamping_=false;}
            const double desiredWet=targets_.bypass?0.:1.;
            if(wetTo_!=desiredWet){wetFrom_=wet_;wetTo_=desiredWet;bypassPos_=1;bypassRamping_=true;}
            for(unsigned j=0;j<count;++j)slots_[indices[j]].advance(fs_,ramp_,fade_,opt_.controlInterval,stats_);
            if(dynCount){const routing::Pair raw{double(data[0][n]),channels==2?double(data[1][n]):0.};
                for(unsigned j=0;j<dynCount;++j){
                    auto& slot = slots_[dynIndices[j]];
                    slot.modulate(raw,channels,fs_,ramp_,slot.projection);
                }
            }
            if (externalCount)
            {
                const auto raw = sidechain.at(n, validSidechain);
                if (!validSidechain) engine_detail::increment(stats_.invalidSidechain);
                for (unsigned j = 0; j < externalCount; ++j)
                {
                    auto& slot = slots_[externalIndices[j]];
                    const auto projection = sidechainProjection(slot.desired.placement, auxChannels, channels == 2
                        ? slot.projection : routing::projection(slot.desired.placement));
                    slot.modulate(raw, auxChannels == 2 ? 2u : 1u, fs_, ramp_, projection,
                                  auxChannels != 0 && (channels == 2 || routing::monoActive(slot.desired.placement)),
                                  validSidechain);
                }
            }
            // Switch recovery policy at the sample where the final routed slot
            // settles, regardless of the host's block boundaries.
            if (mixed)
                mixed = std::any_of(indices.begin(), indices.begin() + count, [this](unsigned index) {
                    const auto& slot = slots_[index];
                    return !slot.stereo() && slot.needsWork();
                });
            if(mixed || usesDelayedOutput){
                // Pair order is essential for noncommuting projections. Mono maps
                // Stereo/Mid to active, other placements to dry; state stays warm.
                routing::Pair x{double(data[0][n]),channels==2?double(data[1][n]):0.};
                if constexpr (usesDelayedOutput)
                {
                    // This seam owns output trim and bypass after delay alignment.
                    // The detector always sees the original project-rate inputs.
                    auto dry = x;
                    const auto validInput = std::isfinite(x.l) && std::isfinite(x.r);
                    if (!validInput)
                    {
                        engine_detail::increment(stats_.invalidInput);
                        clearChannel(0);
                        if (channels == 2) clearChannel(1);
                        if (!std::isfinite(dry.l)) dry.l = 0.;
                        if (!std::isfinite(dry.r)) dry.r = 0.;
                    }
                    auto wet = dry;
                    bool bad = false;
                    for (unsigned j = 0; j < count && !bad; ++j)
                    {
                        auto& slot = slots_[indices[j]];
                        const routing::Pair z{slot.tick(wet.l, 0, bad),
                                              channels == 2 ? slot.tick(wet.r, 1, bad) : 0.};
                        if (slot.stereo()) wet = z;
                        else if (channels == 1) wet.l = std::lerp(wet.l, z.l, slot.projection.ll);
                        else if (z.l != wet.l || z.r != wet.r) wet = routing::applyProjection(slot.projection, wet, z);
                    }
                    bad = bad || !std::isfinite(wet.l) || !std::isfinite(wet.r);
                    if (bad)
                    {
                        engine_detail::increment(stats_.overflow);
                        clearChannel(0);
                        if (channels == 2) clearChannel(1);
                        wet = {};
                    }
                    const auto output = [&]
                    {
                        if constexpr (std::is_invocable_v<AfterEq, routing::Pair, routing::Pair,
                                                           unsigned, double, double, double, bool>)
                            return afterEq(dry, wet, channels, autoScale, manualScale, wet_,
                                           validInput && validSidechain && !bad);
                        else
                            return afterEq(dry, wet, channels, autoScale, manualScale, wet_);
                    }();
                    data[0][n] = output[0];
                    if (channels == 2) data[1][n] = output[1];
                }
                else if(!std::isfinite(x.l)||!std::isfinite(x.r)){
                    engine_detail::increment(stats_.invalidInput);clearChannel(0);if(channels==2)clearChannel(1);
                    for(unsigned ch=0;ch<channels;++ch)if(!std::isfinite(data[ch][n]))data[ch][n]=T(0);
                }else{
                    auto y=x;bool bad=false;
                    for(unsigned j=0;j<count&&!bad;++j){auto& slot=slots_[indices[j]];
                        routing::Pair z{slot.tick(y.l,0,bad),channels==2?slot.tick(y.r,1,bad):0.};
                        if(channels==1){const auto w=slot.projection.ll;y.l=w==0?y.l:w==1?z.l:std::lerp(y.l,z.l,w);}
                        else if(z.l!=y.l||z.r!=y.r)y=routing::applyProjection(slot.projection,y,z);
                        bad|=!std::isfinite(y.l)||!std::isfinite(y.r);
                    }
                    if(!bad&&wet_!=0.){
                        if(scale!=1.){y.l*=scale;y.r*=scale;}
                        if(wet_!=1.){y.l=std::lerp(x.l,y.l,wet_);y.r=std::lerp(x.r,y.r,wet_);}
                        const double limit=double(std::numeric_limits<T>::max());
                        bad=!std::isfinite(y.l)||!std::isfinite(y.r)||std::abs(y.l)>limit||std::abs(y.r)>limit;
                        if(!bad){if(y.l!=x.l||std::signbit(y.l)!=std::signbit(x.l))data[0][n]=T(y.l);
                            if(channels==2&&(y.r!=x.r||std::signbit(y.r)!=std::signbit(x.r)))data[1][n]=T(y.r);}
                    }
                    if(bad){engine_detail::increment(stats_.overflow);clearChannel(0);if(channels==2)clearChannel(1);if(wet_!=0.)for(unsigned ch=0;ch<channels;++ch)data[ch][n]=T(0);}
                }
            }else for(unsigned ch=0;ch<channels;++ch){
                const T input=data[ch][n];const double x=static_cast<double>(input);
                if(!std::isfinite(x)){engine_detail::increment(stats_.invalidInput);clearChannel(ch);data[ch][n]=T(0);continue;}
                bool bad=false;double y=x;
                for(unsigned j=0;j<count&&!bad;++j)y=slots_[indices[j]].tick(y,ch,bad);
                // Keep active wet paths warm in settled bypass. Preserve finite dry bits even if wet fails.
                if(bad){clearChannel(ch);engine_detail::increment(stats_.overflow);if(wet_!=0.)data[ch][n]=T(0);continue;}
                if(wet_==0.)continue;
                if(scale!=1.)y*=scale; // linked automatic and manual gains before existing dry/wet bypass crossfade
                if((count==0&&scale==1.)||(y==x&&(y!=0.||std::signbit(y)==std::signbit(x))))continue;
                const double z=wet_==1.?y:std::lerp(x,y,wet_);
                if(!std::isfinite(z)||std::abs(z)>static_cast<double>(std::numeric_limits<T>::max())){clearChannel(ch);engine_detail::increment(stats_.overflow);data[ch][n]=T(0);continue;}
                // Skip writing unchanged dry values (including signed zero/subnormals).
                if(z==x && (z!=0.||std::signbit(z)==std::signbit(x)))continue;
                data[ch][n]=static_cast<T>(z);
            }
            for(unsigned j=0;j<count;++j)slots_[indices[j]].finish();
        }return true;
    }
    // Response of the currently applied coefficients held fixed (not the response
    // of a time-varying system). Single-owner diagnostic only.
    std::optional<std::complex<double>> frozenResponse(double f) const noexcept {
        if(!prepared_||!std::isfinite(f)||f<0||f>fs_*.5)return std::nullopt;
        if(wet_==0.)return std::complex<double>{1.,0.};
        for(const auto& s:slots_)if(s.needsWork()&&!s.stereo())return std::nullopt;
        std::complex<double> h=1.;for(const auto& s:slots_)h*=s.frozen(f,fs_);
        h=(1.-wet_)+wet_*h;
        if(!std::isfinite(h.real())||!std::isfinite(h.imag()))return std::nullopt;
        return h;
    }
    // Frozen current coefficients, topology mixes and routing projections.
    // Audio-owner diagnostic only: not a time-varying transfer function and
    // not a cross-thread UI publication mechanism. Excludes both output trims.
    std::optional<routing::Matrix> frozenMatrix(double f) const noexcept {
        if(!prepared_||channels_!=2||!std::isfinite(f)||f<0||f>fs_*.5)return std::nullopt;
        routing::Matrix h;
        if(wet_==0.)return h;
        for(const auto& slot:slots_)h=routing::multiply(routing::matrix(slot.projection,slot.frozen(f,fs_)),h);
        h.ll=1.+wet_*(h.ll-1.);h.rr=1.+wet_*(h.rr-1.);h.lr*=wet_;h.rl*=wet_;
        for(auto v:{h.ll,h.lr,h.rl,h.rr})if(!std::isfinite(v.real())||!std::isfinite(v.imag()))return std::nullopt;
        return h;
    }
    // Target response, not instantaneous during transitions. UI must use an externally
    // synchronized snapshot or its own copy of targets, never race the audio owner.
    static std::optional<std::complex<double>> targetResponse(const EqTargets& t,double f,double fs) noexcept {
        if(!valid(t)||!supportedSampleRate(fs)||!std::isfinite(f)||f<0||f>fs*.5)return std::nullopt;
        std::complex<double> h=1.;if(t.bypass)return h;
        for(const auto& b:t.bands)if(active(b)){if(b.placement!=routing::Placement::stereo)return std::nullopt;engine_detail::Path p;EngineStats ignored;p.init(true,b.spec,fs,ignored);h*=p.frozen(f,fs);}
        if(!std::isfinite(h.real())||!std::isfinite(h.imag()))return std::nullopt;
        return h;
    }
    static std::optional<routing::Matrix> targetMatrix(const EqTargets& t,double f,double fs) noexcept {
        if(!valid(t)||!supportedSampleRate(fs)||!std::isfinite(f)||f<0||f>fs*.5)return std::nullopt;
        routing::Matrix h;if(t.bypass)return h;
        for(const auto& b:t.bands)if(active(b)){engine_detail::Path p;EngineStats ignored;p.init(true,b.spec,fs,ignored);
            auto m=routing::matrix(b.placement,p.frozen(f,fs));if(!m)return std::nullopt;h=routing::multiply(*m,h);}
        return h;
    }

};
} // namespace wfaw::dsp
