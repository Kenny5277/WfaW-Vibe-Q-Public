#pragma once
#include "AutoGainInput.h"
#include "StereoRouting.h"
namespace wfaw::gain {
// Worker only: input-only periodic Hann FFT, same calibration as SpectrumAnalyzer.
// No post FFT, UI smoothing, editor ownership or audio latency. Heap-own this
// object on worker/control side (large fixed arrays). Stereo covariance; peak-power mean-channel normalization retained.
template<std::size_t N=32768,std::size_t Hop=N/4> class StereoCovarianceSpectrum {
 static_assert(N>=8&&(N&(N-1))==0&&Hop>0&&Hop<=N);
public:
 static constexpr std::size_t bins=N/2+1;
 enum class Feed {ignored,partial,discontinuity,ready};
 StereoCovarianceSpectrum(){constexpr double tau=2*std::numbers::pi_v<double>;for(std::size_t i=0;i<N;++i){window[i]=.5-.5*std::cos(tau*i/N);sum+=window[i];std::size_t j=i,r=0;for(auto k=N;k>1;k>>=1){r=(r<<1)|(j&1);j>>=1;}reverse[i]=r;}for(std::size_t i=0;i<N/2;++i)roots[i]=std::polar(1.,-tau*i/N);}
 bool configure(double rate,unsigned ch,std::uint64_t gen) noexcept {if(!dsp::supportedSampleRate(rate)||(ch!=1&&ch!=2))return false;fs=rate;channels=ch;generation=gen;reset();return true;}
 void reset() noexcept {filled=pos=since=0;continuous=false;valid_=false;constant_=false;}
 bool valid()const noexcept{return valid_;}
 bool isConstant()const noexcept{return constant_;}
 double elapsed()const noexcept{return fs>0?double(Hop)/fs:0.;}
 const std::array<routing::Covariance,bins>& covariance()const noexcept{return power;}
 const std::array<double,bins>& powers()const noexcept{return scalarPower;}
 Feed feed(InputFrame f) noexcept {
  if(!channels||f.generation!=generation)return Feed::ignored;
  bool gap=continuous&&f.sample!=expected;if(gap)reset();
  continuous=true;expected=f.sample+1;
  auto safe=[](float v){return std::isfinite(v)?std::clamp(double(v),-1e12,1e12):0.;};
  history[0][pos]=safe(f.l);if(channels==2)history[1][pos]=safe(f.r);pos=(pos+1)&(N-1);
  if(filled<N){if(++filled<N)return gap?Feed::discontinuity:Feed::partial;}else if(++since<Hop)return Feed::partial;
  since=0;power.fill({});
  const bool leftVaries=transform(0);
  const bool rightVaries=channels==2&&transform(1);
  constant_=!leftVaries&&!rightVaries;valid_=true;return Feed::ready;
 }
private:
 bool transform(std::size_t c) noexcept {
  const double first=history[c][pos];
  bool varies=false;
  for(std::size_t i=0;i<N;++i){
   const auto sample=history[c][(pos+i)&(N-1)];
   varies|=sample!=first;
   scratch[reverse[i]]={sample*window[i],0};
  }
  for(std::size_t len=2;len<=N;len*=2){auto half=len/2,step=N/len;for(std::size_t start=0;start<N;start+=len)for(std::size_t j=0;j<half;++j){auto a=scratch[start+j],b=scratch[start+j+half]*roots[j*step];scratch[start+j]=a+b;scratch[start+j+half]=a-b;}}
  for(std::size_t k=0;k<bins;++k){auto g=(k==0||k==N/2?1.:2.)/sum;const auto z=scratch[k]*g/std::sqrt(double(channels));
   // Preserve the scalar learner's calibration and operation order.
   const auto p=std::norm(scratch[k])*g*g/channels;
   if(c==0){left[k]=z;power[k].ll=p;scalarPower[k]=p;}else{power[k].rr=p;power[k].lr=left[k]*std::conj(z);scalarPower[k]+=p;}}
  return varies;
 }
 std::array<std::array<double,N>,2> history{};std::array<double,N> window{};std::array<std::size_t,N> reverse{};std::array<std::complex<double>,N/2> roots{};std::array<std::complex<double>,N> scratch{};std::array<routing::Covariance,bins> power{};std::array<std::complex<double>,bins> left{};
 std::array<double,bins> scalarPower{};
 double sum{},fs{};unsigned channels{};std::size_t filled{},pos{},since{};std::uint64_t generation{},expected{};bool continuous=false,valid_=false,constant_=false;
};
}
