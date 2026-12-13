#pragma once
#include "StereoRouting.h"
#include "KWeighting.h"
#include <array>
#include <span>
namespace wfaw::routing {
struct RoutedBand { Placement placement=Placement::stereo; dsp::BandSpec spec{}; };
// Detached worker snapshot only. Ordered active bands, without manual/auto trim
// or global bypass. This computes a candidate correction, NOT hold/restore.
struct Prediction {double db{},rawDb{},input{},output{};bool limited{};};
struct NeverCancel { bool operator()() const noexcept { return false; } };
template<std::size_t N, class Cancel = NeverCancel>
std::optional<Prediction> predict(std::span<const RoutedBand> bands,std::span<const Covariance> power,
                                  std::span<const double> kWeights, double fs,unsigned channels=2, Cancel cancel={}) noexcept {
    if(bands.size()>24||power.size()!=N/2+1||kWeights.size()!=power.size()||!dsp::supportedSampleRate(fs)||(channels!=1&&channels!=2))return std::nullopt;
    std::array<dsp::BiquadCoefficients,24> filters{};
    for(std::size_t j=0;j<bands.size();++j){if(!valid(bands[j].placement))return std::nullopt;auto d=dsp::design(bands[j].spec,fs);if(!d)return std::nullopt;filters[j]=d->coefficients;}
    perceptual::Powers energy;
    for(std::size_t k=0;k<power.size();++k){if(k%128==0&&cancel())return std::nullopt;auto c=power[k];if(!outputPower(Matrix{},c))return std::nullopt;
        if(c.ll==0.&&c.rr==0.)continue;
        Matrix t;Complex mono=1.;
        const double half=std::numbers::pi_v<double>*double(k)/N;
        const double sn=k==0||k==N/2?0.:std::sin(2*half);
        const bool low=k<=N/4;
        const double h=k==N/2?0.:(low?std::sin(half):std::cos(half));
        const double h2=h*h;
        auto poly=[&](double p0,double p1,double p2){const double sum=p0+p2;
            return Complex{low?(sum+p1)-2*sum*h2:(p1-sum)+2*sum*h2,(p0-p2)*sn};};
        for(std::size_t j=0;j<bands.size();++j){const auto& c=filters[j];auto h=poly(c.b0,c.b1,c.b2)/poly(1.,c.a1,c.a2);
            if(!std::isfinite(h.real())||!std::isfinite(h.imag()))return std::nullopt;
            if(channels==1){if(monoActive(bands[j].placement))mono*=h;}else t=multiply(*matrix(bands[j].placement,h),t);}
        auto p=channels==1?std::optional<double>{c.ll*std::norm(mono)}:outputPower(t,c);if(!p||!std::isfinite(*p))return std::nullopt;
        const double w=k==0||k==N/2?1.:.5;
        const auto input=w*(channels==1?c.ll:c.ll+c.rr),output=w**p;
        energy.in+=input;energy.out+=output;
        energy.kin+=input*kWeights[k];energy.kout+=output*kWeights[k];
    }
    const auto correction=perceptual::weightedCorrection(energy,1.5e-8);
    if(!correction)return std::nullopt;
    return Prediction{correction->db,correction->rawDb,energy.kin,energy.kout,correction->limited};
}
// Worker-only common-coefficient EMA, preserves PSD (up to roundoff).
inline bool blendCovariance(std::span<Covariance> history,std::span<const Covariance> raw,double a) noexcept {
    if(history.size()!=raw.size()||!std::isfinite(a)||a<0||a>1)return false;
    for(std::size_t i=0;i<raw.size();++i)if(!outputPower(Matrix{},raw[i])||!outputPower(Matrix{},history[i]))return false;
    for(std::size_t i=0;i<raw.size();++i){auto& h=history[i];auto c=raw[i];h={std::lerp(h.ll,c.ll,a),std::lerp(h.rr,c.rr,a),h.lr*(1-a)+c.lr*a};}return true;
}
}
