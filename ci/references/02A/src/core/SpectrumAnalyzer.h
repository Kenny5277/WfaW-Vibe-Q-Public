#pragma once
#include "SpectrumTap.h"
#include <array>
#include <complex>
#include <numbers>
namespace wfaw::analysis {
inline constexpr double floorDb=-140.;
inline double powerDb(double p) noexcept{return 10*std::log10(std::max(p,1e-14));}
struct Smoothing {double attackSeconds=.035,releaseSeconds=.25;};
// Worker-owned, periodic Hann, amplitude calibrated bin powers. Stereo mean power.
template<std::size_t N=8192,std::size_t Hop=N/4> class SpectrumAnalyzer {
 static_assert(N>=8 && (N&(N-1))==0 && Hop>0 && Hop<=N);
public:
 static constexpr std::size_t bins=N/2+1;
 struct Spectrum {std::array<double,bins> pre{},post{},rawPre{},rawPost{};double rate{};std::uint64_t ticket{},stream{},endSample{},serial{};bool valid=false;};
 explicit SpectrumAnalyzer(bool analyzePost=true):postEnabled(analyzePost){constexpr double tau=2*std::numbers::pi_v<double>;for(std::size_t i=0;i<N;++i){window[i]=.5-.5*std::cos(tau*i/N);sum+=window[i];std::size_t j=i,r=0;for(auto k=N;k>1;k>>=1){r=(r<<1)|(j&1);j>>=1;}reverse[i]=r;}for(std::size_t i=0;i<N/2;++i)roots[i]=std::polar(1.,-tau*i/N);}
 void setSmoothing(Smoothing s) noexcept {smoothing.attackSeconds=std::isfinite(s.attackSeconds)?std::clamp(s.attackSeconds,0.,10.):.035;smoothing.releaseSeconds=std::isfinite(s.releaseSeconds)?std::clamp(s.releaseSeconds,0.,10.):.25;}
 void reset() noexcept{filled=pos=since=0;continuous=false;result.valid=false;}
 const Spectrum& snapshot() const noexcept{return result;}// worker only, copy for publication
 bool feed(const TapFrame& f) noexcept {
  if(!(f.ticket&1)||(f.channels!=1&&f.channels!=2)||!(f.rate>0)||!std::isfinite(f.rate)){reset();return false;}
  if(!continuous||f.ticket!=ticket||f.stream!=stream||f.sample!=expected||f.rate!=rate||f.channels!=channels){reset();ticket=f.ticket;stream=f.stream;rate=f.rate;channels=f.channels;continuous=true;}
  expected=f.sample+1;auto safe=[](float v){return std::isfinite(v)?std::clamp(double(v),-1e12,1e12):0.;};
  history[0][pos]=safe(f.preL);history[1][pos]=safe(f.preR);
  if(postEnabled){history[2][pos]=safe(f.postL);history[3][pos]=safe(f.postR);}pos=(pos+1)&(N-1);
  if(filled<N){if(++filled<N)return false;}else if(++since<Hop)return false;since=0;compute(f.sample);return true;
 }
private:
 void transform(std::size_t c,std::array<double,bins>& power) noexcept {
  for(std::size_t i=0;i<N;++i)scratch[reverse[i]]={history[c][(pos+i)&(N-1)]*window[i],0};
  for(std::size_t len=2;len<=N;len*=2){auto half=len/2,step=N/len;for(std::size_t start=0;start<N;start+=len)for(std::size_t j=0;j<half;++j){auto a=scratch[start+j],b=scratch[start+j+half]*roots[j*step];scratch[start+j]=a+b;scratch[start+j+half]=a-b;}}
  for(std::size_t k=0;k<bins;++k){auto g=(k==0||k==N/2?1.:2.)/sum;power[k]+=std::norm(scratch[k])*g*g/channels;}
 }
 void compute(std::uint64_t end) noexcept {
  result.rawPre.fill(0);transform(0,result.rawPre);if(channels==2)transform(1,result.rawPre);
  if(postEnabled){result.rawPost.fill(0);transform(2,result.rawPost);if(channels==2)transform(3,result.rawPost);}
  auto alpha=[&](double t){return t<=0?1.:-std::expm1(-double(Hop)/(rate*t));};auto a=alpha(smoothing.attackSeconds),r=alpha(smoothing.releaseSeconds);
  for(std::size_t k=0;k<bins;++k){auto blend=[&](double p,double old){return !result.valid?p:old+(p-old)*(p>old?a:r);};result.pre[k]=blend(result.rawPre[k],result.pre[k]);if(postEnabled)result.post[k]=blend(result.rawPost[k],result.post[k]);}
  result.rate=rate;result.ticket=ticket;result.stream=stream;result.endSample=end;result.valid=true;++result.serial;
 }
 std::array<std::array<double,N>,4> history{};std::array<double,N> window{};std::array<std::size_t,N> reverse{};std::array<std::complex<double>,N/2> roots{};std::array<std::complex<double>,N> scratch{};
 double sum{},rate{};unsigned channels{};std::size_t filled{},pos{},since{};std::uint64_t ticket{},stream{},expected{};bool continuous=false;const bool postEnabled;Smoothing smoothing{};Spectrum result{};
};
// Pixel interval peak aggregation; interpolation is visual, not added resolution.
inline double displayPower(std::span<const double> p,double rate,double lo,double hi) noexcept {
 if(p.size()<2||!(rate>0)||!std::isfinite(rate)||!std::isfinite(lo)||!std::isfinite(hi)||hi<lo||lo>rate/2||hi<0)return 0;
 double scale=double(p.size()-1)/(rate*.5),a=std::clamp(lo*scale,0.,double(p.size()-1)),b=std::clamp(hi*scale,0.,double(p.size()-1));
 auto interp=[&](double x){auto i=std::size_t(x);return std::lerp(p[i],p[std::min(i+1,p.size()-1)],x-i);};double peak=std::max(interp(a),interp(b));for(auto i=std::size_t(std::ceil(a));i<=std::size_t(std::floor(b));++i)peak=std::max(peak,p[i]);return peak;
}
}
