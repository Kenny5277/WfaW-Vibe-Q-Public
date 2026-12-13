#include "StereoCovarianceSpectrum.h"
#include "RoutedPrediction.h"
#include "EqEngine.h"
#include "fixtures/phase4e/WeightedPrediction.h"
#include <memory>
#include <iostream>
#include <stdexcept>
using namespace wfaw;using namespace wfaw::routing;
void check(bool v,const char* m){if(!v)throw std::runtime_error(m);}
constexpr unsigned N=32768;
int main(){try{
 auto fft=std::make_unique<gain::StereoCovarianceSpectrum<N>>();auto scalar=std::make_unique<gain::AutoGainInputSpectrum<N>>();double scalarErr=0,dbErr=0;unsigned cases=0;
 std::array<double,N/2+1> weights;check(perceptual::prepareBinWeights(weights,48000),"K bins");
 for(unsigned ch:{1u,2u})for(double phase:{0.,.6,1.5707963267948966,3.141592653589793})for(unsigned mode=0;mode<5;++mode){
  constexpr double fs=48000.;const double f=fs*1024/N;check(fft->configure(fs,ch,5)&&scalar->configure(fs,ch,5),"configure");
  std::array<RoutedBand,1> bands{{{Placement(mode),{dsp::FilterShape::bell,f,6.,1.}}}};dsp::engine_detail::Path filter;dsp::EngineStats stats;filter.init(true,bands[0].spec,fs,stats);double pin=0,pout=0;
  for(unsigned n=0;n<2*N;++n){double a=2*std::numbers::pi*f*n/fs;float l=float(.2*std::sin(a)),r=ch==2?float(.2*std::sin(a+phase)):0.f;Pair x{l,r};bool bad=false;Pair y=ch==1?Pair{monoActive(Placement(mode))?filter.tick(l,0,bad):l,0}:process(Placement(mode),x,[&](double v,unsigned i){return filter.tick(v,i,bad);});check(!bad,"filter");if(n>=N){gain::InputFrame frame{l,r,5,n};fft->feed(frame);scalar->feed(frame);pin+=x.l*x.l+x.r*x.r;pout+=y.l*y.l+y.r*y.r;}}
  check(fft->valid(),"fft ready");auto& cov=fft->covariance();auto& pow=scalar->powers();check(fft->powers()==pow,"shared FFT preserves exact scalar normalization");for(unsigned k=0;k<cov.size();++k)scalarErr=std::max(scalarErr,std::abs(cov[k].ll+cov[k].rr-pow[k]));
  auto p=predict<N>(bands,cov,weights,fs,ch);check(bool(p),"prediction");dbErr=std::max(dbErr,std::abs(p->rawDb-10*std::log10(pin/pout)));++cases;
  check(fft->feed({0,0,4,0})==decltype(fft)::element_type::Feed::ignored,"stale generation");check(fft->feed({0,0,5,4})==decltype(fft)::element_type::Feed::discontinuity&&!fft->valid(),"gap resets");
 }
 constexpr double fs=48000.;std::array<RoutedBand,24> bands{};std::array<dsp::engine_detail::Path,24> filters{};dsp::EngineStats stats;
 for(unsigned i=0;i<24;++i){bands[i]={Placement(i%5),{dsp::FilterShape::bell,100.+i*190.,double(int(i%7)-3),.75+double(i%3)}};filters[i].init(true,bands[i].spec,fs,stats);}check(fft->configure(fs,2,6),"configure mixed");
 perceptual::ReplayMeter meter;check(meter.prepare(fs),"K meter");
 for(unsigned n=0;n<2*N;++n){auto a=[&](unsigned k){return 2*std::numbers::pi*double(k)*n/N;};float l=float(.15*std::sin(a(128))+.12*std::cos(a(1024))+.09*std::sin(a(3333))),r=float(.16*std::sin(a(128)+.7)+.09*std::cos(a(1024)+1.2)-.08*std::sin(a(3333)));Pair x{l,r},y=x;bool bad=false;for(unsigned j=0;j<24;++j)y=process(bands[j].placement,y,[&](double v,unsigned c){return filters[j].tick(v,c,bad);});check(!bad,"mixed");meter.tick(x.l,y.l,0,n>=N);meter.tick(x.r,y.r,1,n>=N);if(n>=N)fft->feed({l,r,6,n});}
 auto p=predict<N>(bands,fft->covariance(),weights,fs);check(bool(p)&&meter.valid,"mixed predict");double mixedErr=std::abs(p->rawDb-10*std::log10(meter.p.kin/meter.p.kout));
 std::array<Covariance,2> history{{{1,1,{1,0}},{1,1,{0,1}}}},raw{{{1,1,{-1,0}},{1,1,{0,-1}}}};check(blendCovariance(history,raw,.5),"EMA");check(history[0].lr==Complex{}&&history[1].lr==Complex{},"cross term averaging");raw[1].lr=2.;auto old=history;check(!blendCovariance(history,raw,.5)&&history[0].lr==old[0].lr,"invalid frame rejected");
 check(scalarErr<1e-12,"scalar compatibility");check(dbErr<.01&&mixedErr<.02,"prediction error");std::cout<<"PASS "<<cases<<" FFT/TPT cases; mono/stereo, phase, five modes, generation/gap\nMax scalar peak-power absolute difference: "<<scalarErr<<"\nMax raw dB prediction error: "<<dbErr<<"\n24 mixed-band FFT vs time-domain RMS error dB: "<<mixedErr<<"\nPASS common-coefficient covariance EMA and invalid frame rejection\n";
}catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}}
