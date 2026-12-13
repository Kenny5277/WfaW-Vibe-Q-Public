#pragma once
#include "KWeighting.h"
#include <array>
#include <span>
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace wfaw::gain {
// Single worker/control owner. Raw periodic-Hann calibrated FFT peak-power bins.
// Static linked mono/stereo LTI only. No UI, JUCE, or audio-thread calls.
template<std::size_t N=32768> class HybridGain {
 static_assert(N>=8 && (N&(N-1))==0);
public:
 static constexpr std::size_t bins=N/2+1;
 static constexpr double maxDb=12., rmsGatePower=1e-8, hannPowerFactor=1.5;
 using Bands=std::array<dsp::BandSpec,24>;
 struct Result { double db{}; bool valid{},limited{}; };
 bool prepare(double rate) noexcept {
  if(!perceptual::prepareBinWeights(kWeights,rate))return false;
  fs=rate; energy.fill(0); have=false; enabled=false; frozen=false; pending=false; held={}; count=0; return true;
 }
 // Frame must be fresh and from this generation. Invalid/nonfinite data
 // invalidates learning, never the previously held correction.
 bool learn(std::span<const double> raw, double elapsed) noexcept {
  if(!fs||raw.size()!=bins||!std::isfinite(elapsed)||elapsed<=0){invalidateLearning();return false;}
  double total=0,weighted=0;
  for(std::size_t i=0;i<bins;++i){
   if(!std::isfinite(raw[i])||raw[i]<0||raw[i]>1e24){invalidateLearning();return false;}
   const auto bin=weight(i)*raw[i];total+=bin;weighted+=bin*kWeights[i];
  }
  if(total<hannPowerFactor*rmsGatePower||weighted<hannPowerFactor*rmsGatePower){invalidateLearning();return false;}
  const double a=have?-std::expm1(-elapsed/1.5):1.;
  for(std::size_t i=0;i<bins;++i)energy[i]+=a*(weight(i)*raw[i]-energy[i]);
  have=true;
  if(enabled&&!frozen&&pending)recalculate();
  return true;
 }
 // Pass present+enabled bands only, ignoring global bypass and manual trim.
 // Canonicalize inaudible changes (unity, shelf/cut Q, cut gain, effective f).
 bool setBands(std::span<const dsp::BandSpec> specs) noexcept {
  if(specs.size()>bands.size()||!fs)return false;
  Bands canonical{};std::size_t n=0;
  for(auto b:specs){auto d=dsp::design(b,fs);if(!d)return false;if(d->coefficients.isIdentity())continue;
   b.frequencyHz=d->effectiveFrequencyHz; // below 10 Hz impossible on supported rates
   if(b.shape!=dsp::FilterShape::bell)b.q=1.;
   if(b.shape==dsp::FilterShape::lowCut||b.shape==dsp::FilterShape::highCut)b.gainDb=0.;
   canonical[n++]=b;}
  // Static cascade is commutative. Sorting avoids rematch on slot reordering.
  std::sort(canonical.begin(),canonical.begin()+n,[](auto a,auto b){
   if(a.shape!=b.shape)return a.shape<b.shape;
   if(a.frequencyHz!=b.frequencyHz)return a.frequencyHz<b.frequencyHz;
   if(a.gainDb!=b.gainDb)return a.gainDb<b.gainDb;
   return a.q<b.q;});
  bool changed=n!=count;
  for(std::size_t i=0;i<n&&!changed;++i){auto a=bands[i],b=canonical[i];changed=a.shape!=b.shape||a.frequencyHz!=b.frequencyHz||a.gainDb!=b.gainDb||a.q!=b.q;}
  if(!changed)return true;
  bands=canonical;count=n;
  if(enabled&&!frozen){pending=true;recalculate();}return true;
 }
 void setEnabled(bool value) noexcept {
  if(enabled==value)return;
  enabled=value;
  if(!enabled){held={};pending=false;}
  else {pending=true;if(!frozen)recalculate();}
 }
 void setFrozen(bool value) noexcept {if(frozen==value)return;frozen=value;if(!frozen&&enabled){pending=true;recalculate();}}
 // Restore after setting the restored bands and prepare. A valid saved
 // correction is held even as new material arrives, until an actual edit/Match.
 // Never restore learned spectra. Invalid saved data leaves current state intact.
 bool restore(bool on,bool freeze,Result saved) noexcept {
  if(!fs||!std::isfinite(saved.db)||std::abs(saved.db)>maxDb||(!saved.valid&&(saved.db!=0||saved.limited))||(saved.limited&&std::abs(saved.db)!=maxDb))return false;
  invalidateLearning();enabled=on;frozen=freeze;held=on?saved:Result{};
  pending=on&&!freeze&&!saved.valid;
  if(on&&!freeze&&count==0){held={0,true,false};pending=false;}
  return true;
 }
 bool match() noexcept {if(!enabled)return false;pending=true;if(!have){pending=!frozen;return false;}return recalculate();}
 void invalidateLearning() noexcept {have=false;energy.fill(0);}
 Result result() const noexcept {return held;}
 bool waiting() const noexcept{return pending;}
 bool hasLearning() const noexcept{return have;}
 const std::array<double,bins>& binWeights() const noexcept{return kWeights;}
 bool recalculate() noexcept {
  if(!enabled)return false;
  if(count==0){held={0,true,false};pending=false;return true;}
  if(!have)return false;
  std::array<dsp::BiquadCoefficients,24> filters{};
  for(std::size_t j=0;j<count;++j){auto d=dsp::design(bands[j],fs);if(!d)return false;filters[j]=d->coefficients;}
  perceptual::Powers p;
  for(std::size_t i=0;i<bins;++i){if(energy[i]==0)continue;
   // Same half-angle polynomial as FilterDesign::response; evaluate the
   // shared trigonometric basis once per bin, then multiply power ratios.
   const double half=std::numbers::pi_v<double>*double(i)/N;
   const double sn=i==0||i==N/2?0.:std::sin(2*half);
   const bool low=i<=N/4;const double h=i==N/2?0.:(low?std::sin(half):std::cos(half));
   const double h2base=h*h;
   auto power=[&](double p0,double p1,double p2){double sum=p0+p2;
    double re=low?(sum+p1)-2*sum*h2base:(p1-sum)+2*sum*h2base;
    double im=(p0-p2)*sn;return re*re+im*im;};
   double h2=1.;for(std::size_t j=0;j<count;++j){auto c=filters[j];
    const double den=power(1.,c.a1,c.a2);if(!(den>0))return false;
    h2*=power(c.b0,c.b1,c.b2)/den;}
   const auto output=energy[i]*h2;
   p.in+=energy[i];p.out+=output;
   p.kin+=energy[i]*kWeights[i];p.kout+=output*kWeights[i];}
  const auto correction=perceptual::weightedCorrection(p,hannPowerFactor*rmsGatePower);
  if(!correction)return false;
  held={correction->db,true,correction->limited};pending=false;return true;
 }
private:
 static constexpr double weight(std::size_t i) noexcept{return i==0||i==N/2?1.:.5;}
 double fs{};std::array<double,bins> energy{},kWeights{};Bands bands{};std::size_t count{};bool have{},enabled{},frozen{},pending{};Result held{};
};
}
