#pragma once
#include <atomic>
#include <array>
#include <vector>
#include <span>
#include <complex>
#include <numbers>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstddef>
#include "FilterDesign.h"
namespace wfaw::gain {
struct InputFrame {float l{},r{};std::uint64_t generation{},sample{};};
// One audio producer and one worker consumer. Allocate on control thread.
// Producer's generation is supplied by the adapter, monotonic per instance;
// change on capture transitions, state restores, rate/layout/transport resets.
// Configure or replace only when processing AND consumer are stopped.
template<std::size_t Capacity=65536> class AutoGainInputRing {
 static_assert(Capacity>0&&(Capacity&(Capacity-1))==0);
 static_assert(std::atomic<std::uint64_t>::is_always_lock_free);
 std::vector<InputFrame> data=std::vector<InputFrame>(Capacity);
 alignas(64) std::atomic<std::uint64_t> write{0};
 alignas(64) std::atomic<std::uint64_t> read{0};
 std::uint64_t sequence=0;
public:
 template<class T> bool push(const T* const* src,unsigned ch,std::size_t n,std::uint64_t generation,bool capture) noexcept {
  auto first=sequence;sequence+=n;
  if(!capture||!n||!src||!src[0]||(ch!=1&&ch!=2)||(ch==2&&!src[1]))return false;
  auto w=write.load(std::memory_order_relaxed),r=read.load(std::memory_order_acquire);
  if(n>Capacity||n>Capacity-(w-r))return false;
  auto safe=[](T v){return std::isfinite(v)?float(std::clamp(double(v),-1e12,1e12)):0.f;};
  for(std::size_t i=0;i<n;++i)data[(w+i)&(Capacity-1)]={safe(src[0][i]),ch==2?safe(src[1][i]):0.f,generation,first+i};
  write.store(w+n,std::memory_order_release);return true;
 }
 std::size_t pop(std::span<InputFrame> dest) noexcept {
  auto r=read.load(std::memory_order_relaxed),w=write.load(std::memory_order_acquire);
  auto n=std::min(dest.size(),std::size_t(w-r));
  for(std::size_t i=0;i<n;++i)dest[i]=data[(r+i)&(Capacity-1)];
  read.store(r+n,std::memory_order_release);return n;
 }
};
// Worker only: input-only periodic Hann FFT, same calibration as SpectrumAnalyzer.
// No post FFT, UI smoothing, editor ownership or audio latency. Heap-own this
// object on worker/control side (large fixed arrays). Separate stereo powers.
template<std::size_t N=32768,std::size_t Hop=N/4> class AutoGainInputSpectrum {
 static_assert(N>=8&&(N&(N-1))==0&&Hop>0&&Hop<=N);
public:
 static constexpr std::size_t bins=N/2+1;
 enum class Feed {ignored,partial,discontinuity,ready};
 AutoGainInputSpectrum(){constexpr double tau=2*std::numbers::pi_v<double>;for(std::size_t i=0;i<N;++i){window[i]=.5-.5*std::cos(tau*i/N);sum+=window[i];std::size_t j=i,r=0;for(auto k=N;k>1;k>>=1){r=(r<<1)|(j&1);j>>=1;}reverse[i]=r;}for(std::size_t i=0;i<N/2;++i)roots[i]=std::polar(1.,-tau*i/N);}
 bool configure(double rate,unsigned ch,std::uint64_t gen) noexcept {if(!dsp::supportedSampleRate(rate)||(ch!=1&&ch!=2))return false;fs=rate;channels=ch;generation=gen;reset();return true;}
 void reset() noexcept {filled=pos=since=0;continuous=false;valid_=false;}
 bool valid()const noexcept{return valid_;}
 double elapsed()const noexcept{return fs>0?double(Hop)/fs:0.;}
 const std::array<double,bins>& powers()const noexcept{return power;}
 Feed feed(InputFrame f) noexcept {
  if(!channels||f.generation!=generation)return Feed::ignored;
  bool gap=continuous&&f.sample!=expected;if(gap)reset();
  continuous=true;expected=f.sample+1;
  auto safe=[](float v){return std::isfinite(v)?std::clamp(double(v),-1e12,1e12):0.;};
  history[0][pos]=safe(f.l);if(channels==2)history[1][pos]=safe(f.r);pos=(pos+1)&(N-1);
  if(filled<N){if(++filled<N)return gap?Feed::discontinuity:Feed::partial;}else if(++since<Hop)return Feed::partial;
  since=0;power.fill(0);transform(0);if(channels==2)transform(1);valid_=true;return Feed::ready;
 }
private:
 void transform(std::size_t c) noexcept {
  for(std::size_t i=0;i<N;++i)scratch[reverse[i]]={history[c][(pos+i)&(N-1)]*window[i],0};
  for(std::size_t len=2;len<=N;len*=2){auto half=len/2,step=N/len;for(std::size_t start=0;start<N;start+=len)for(std::size_t j=0;j<half;++j){auto a=scratch[start+j],b=scratch[start+j+half]*roots[j*step];scratch[start+j]=a+b;scratch[start+j+half]=a-b;}}
  for(std::size_t k=0;k<bins;++k){auto g=(k==0||k==N/2?1.:2.)/sum;power[k]+=std::norm(scratch[k])*g*g/channels;}
 }
 std::array<std::array<double,N>,2> history{};std::array<double,N> window{};std::array<std::size_t,N> reverse{};std::array<std::complex<double>,N/2> roots{};std::array<std::complex<double>,N> scratch{};std::array<double,bins> power{};
 double sum{},fs{};unsigned channels{};std::size_t filled{},pos{},since{};std::uint64_t generation{},expected{};bool continuous=false,valid_=false;
};
}
