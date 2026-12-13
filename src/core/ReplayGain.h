#pragma once
#include "EqEngine.h"
#include "AutoGainInput.h"
#include "RoutedPrediction.h"
#include <array>
#include <span>
#include <vector>
#include <cmath>
#include <algorithm>
#include <limits>

namespace wfaw::gain {
// OPTIONAL precision fallback candidate, not required for the approved FFT
// learner. Worker only. Do not execute on the host's real-time callback.
// A conservative resolution heuristic, NOT a mathematical error bound.
inline bool needsPrecisionReplay(std::span<const dsp::BandSpec> specs,double fs,std::size_t fftSize) noexcept {
 if(!dsp::supportedSampleRate(fs)||fftSize<8)return true;
 const double df=fs/fftSize;
 for(auto b:specs){auto d=dsp::design(b,fs);if(!d)return true;if(d->coefficients.isIdentity())continue;
  const double f=d->effectiveFrequencyHz;
  double w=fs/(2*std::numbers::pi_v<double>)*std::abs(std::sin(2*std::numbers::pi_v<double>*f/fs));
  if(b.shape==dsp::FilterShape::bell)w/=b.q*std::pow(10.,std::abs(b.gainDb)/40.);
  if(w<8*df)return true;
 }
 return false;
}
class ReplayGain {
public:
 static constexpr double warmSeconds=6., measureSeconds=2., maxDb=12.;
 enum class Status {unavailable,waiting,silent,invalid,ready};
 struct Result {Status status=Status::unavailable;double db{};bool limited{};};
 // Allocate off audio, once per prepared enabled worker. No concurrent access.
 // 8s float stereo at 384k = 24.576 MB maximum sample storage.
 bool configure(double rate,unsigned channels,std::uint64_t gen){
  if(!dsp::supportedSampleRate(rate)||(channels!=1&&channels!=2))return false;
  const auto warm=std::size_t(std::ceil(rate*warmSeconds));
  const auto measure=std::size_t(std::ceil(rate*measureSeconds));
  std::vector<std::array<float,2>> next(warm+measure);
  history.swap(next);fs=rate;ch=channels;generation=gen;warmFrames=warm;measureFrames=measure;reset();return true;
 }
 void reset() noexcept {pos=filled=0;continuous=false;}
 bool ready()const noexcept{return !history.empty()&&filled==history.size();}
 std::size_t storageBytes()const noexcept{return history.capacity()*sizeof(history[0]);}
 // Destination is preconfigured at the same rate/layout and exclusively owned
 // by the capture thread until the job is handed to the replay thread.
 bool copyReadyHistory(ReplayGain& destination) const noexcept {
  if(!ready()||destination.fs!=fs||destination.ch!=ch||destination.history.size()!=history.size())return false;
  std::copy(history.begin(),history.end(),destination.history.begin());
  destination.pos=pos;destination.filled=filled;return true;
 }
 void setGeneration(std::uint64_t gen) noexcept {generation=gen;reset();}
 bool feed(InputFrame f) noexcept {
  if(history.empty()||f.generation!=generation)return false;
  if(continuous&&f.sample!=expected)reset();
  if(!std::isfinite(f.l)||(ch==2&&!std::isfinite(f.r))){reset();return false;}
  continuous=true;expected=f.sample+1;
  history[pos]={f.l,ch==2?f.r:0.f};pos=(pos+1)%history.size();filled=std::min(filled+1,history.size());return ready();
 }
 // Independent counterfactual replay. Does not read the audible EQ's output
 // or state; no continuous gain updates. Only valid on a contiguous history.
 Result predict(std::span<const dsp::BandSpec> specs) const noexcept {
  return predict(specs,[]{return false;});
 }
 template<class Cancel> Result predict(std::span<const dsp::BandSpec> specs,Cancel cancelled) const noexcept {
  if(history.empty())return {};
  if(specs.size()>dsp::bandCount)return {Status::invalid};
  dsp::EqTargets targets{};std::size_t idx=0;
  for(auto b:specs){auto d=dsp::design(b,fs);if(!d)return {Status::invalid};if(!d->coefficients.isIdentity())targets.bands[idx++]={true,true,b};}
  if(!idx)return {Status::ready,0,false};
  return measure(targets,cancelled);
 }
 Result predictRouted(std::span<const routing::RoutedBand> specs) const noexcept {return predict(specs,[]{return false;});}
 template<class Cancel> Result predict(std::span<const routing::RoutedBand> specs,Cancel cancelled) const noexcept {
  if(history.empty())return {};
  if(specs.size()>dsp::bandCount)return {Status::invalid};
  dsp::EqTargets targets{};std::size_t idx=0;
  for(auto b:specs){auto d=dsp::design(b.spec,fs);if(!d||!routing::valid(b.placement))return {Status::invalid};if(!d->coefficients.isIdentity()&&(ch==2||routing::monoActive(b.placement)))targets.bands[idx++]={true,true,b.spec,b.placement};}
  if(!idx)return {Status::ready,0,false};
  return measure(targets,cancelled);
 }
private:
 template<class Cancel>
 Result measure(const dsp::EqTargets& targets, Cancel& cancelled) const noexcept {
  if(!ready())return {Status::waiting};
  dsp::EqEngine eq;
  perceptual::Weight weighting;
  if(!eq.prepare(fs,ch,targets)||!weighting.prepare(fs))return {Status::invalid};
  std::array<perceptual::Meter,2> inputMeter{},outputMeter{};
  perceptual::Powers powers;
  constexpr std::size_t block=512;
  std::array<std::array<double,block>,2> scratch{};
  double* ptr[]{scratch[0].data(),scratch[1].data()};
  for(std::size_t offset=0;offset<history.size();) {
   if(cancelled())return {};
   const auto count=std::min(block,history.size()-offset);
   for(std::size_t i=0;i<count;++i) {
    const auto& frame=history[(pos+offset+i)%history.size()];
    for(unsigned c=0;c<ch;++c)scratch[c][i]=frame[c];
   }
   if(!eq.process(ptr,ch,count))return {Status::invalid};
   for(std::size_t i=0;i<count;++i) {
    const auto& frame=history[(pos+offset+i)%history.size()];
    for(unsigned c=0;c<ch;++c) {
     const double x=frame[c],y=scratch[c][i];
     const auto a=inputMeter[c].tick(x,weighting),b=outputMeter[c].tick(y,weighting);
     if(offset+i>=warmFrames) {
      powers.in+=x*x;powers.out+=y*y;
      powers.kin+=a*a;powers.kout+=b*b;
     }
    }
   }
   offset+=count;
  }
  const auto stats=eq.stats();
  if(stats.invalidInput||stats.overflow||!std::isfinite(powers.in)||!std::isfinite(powers.out)
      ||!std::isfinite(powers.kin)||!std::isfinite(powers.kout))return {Status::invalid};
  const auto floor=1e-8*double(measureFrames)*ch;
  if(powers.in<floor||powers.kin<floor)return {Status::silent};
  const auto correction=perceptual::weightedCorrection(powers,floor);
  if(!correction)return {Status::invalid};
  return {Status::ready,correction->db,correction->limited};
 }
 std::vector<std::array<float,2>> history;double fs{};unsigned ch{};
 std::size_t warmFrames{},measureFrames{},pos{},filled{};
 std::uint64_t generation{},expected{};bool continuous=false;
};
}
