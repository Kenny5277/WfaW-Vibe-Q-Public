#include "ReplayGain.h"
#include <iostream>
#include <cstdlib>
#include <iomanip>
#include <chrono>
#include <random>
using namespace wfaw;
void check(bool x,const char* m){if(!x){std::cerr<<m<<'\n';std::exit(1);}}
int main(){using R=gain::ReplayGain;double worst=0;
 for(double fs:{48000.,192000.})for(double f:{10.,20.,50.,100.})for(double g:{-12.,12.}){
  R r;check(r.configure(fs,2,7),"configure");dsp::BandSpec b{dsp::FilterShape::bell,f,g,24};check(gain::needsPrecisionReplay({&b,1},fs,fs==48000?32768:131072),"narrow filter risk");check(r.predict({&b,1}).status==R::Status::waiting,"no history");
  for(size_t i=0;i<size_t(fs*8);++i){float x=float(.2*std::sin(2*std::numbers::pi_v<double>*f*i/fs+.3));r.feed({x,-x,7,i});}
  check(r.ready(),"history ready");auto a=r.predict({&b,1});double error=std::abs(a.db+g);worst=std::max(worst,error);check(a.status==R::Status::ready&&error<.08,"precision fallback tone tolerance");check(r.predict({}).db==0,"unity");r.feed({0,0,6,size_t(fs*8)});check(r.ready(),"ignore stale frame");r.feed({0,0,7,size_t(fs*8)+1});check(!r.ready(),"reset gap");}
 R r;check(r.configure(8000,1,1),"mono");dsp::BandSpec b{dsp::FilterShape::bell,1000,6,1};check(!gain::needsPrecisionReplay({&b,1},48000,32768),"normal filter");for(size_t i=0;i<64000;++i)r.feed({0,0,1,i});check(r.predict({&b,1}).status==R::Status::silent,"silence no prediction");
 std::cout<<std::fixed<<std::setprecision(5)<<"16 extreme stereo tone cases; worst error "<<worst<<" dB; gap, stale, silence, unity passed\n";
 // Separate indicative worker benchmark, not an audio-thread performance test.
 for(double fs:{48000.,192000.}){R bench;bench.configure(fs,2,1);std::mt19937 rng(123);std::uniform_real_distribution<float>d(-.1,.1);for(size_t i=0;i<size_t(fs*8);++i)bench.feed({d(rng),d(rng),1,i});std::array<dsp::BandSpec,24> specs;for(size_t i=0;i<24;++i)specs[i]={dsp::FilterShape::bell,40*std::pow(1.3,double(i)),i%2?3.:-3.,i?1.:24.};auto t=std::chrono::steady_clock::now();auto result=bench.predict(specs);auto ms=std::chrono::duration<double,std::milli>(std::chrono::steady_clock::now()-t).count();check(result.status==R::Status::ready,"24-band replay");std::cout<<"24-band 8s replay at "<<fs<<" Hz: "<<ms<<" ms; "<<bench.storageBytes()<<" bytes history\n";}
}
