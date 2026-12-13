#include "EqEngine.h"
#define wfaw legacy_wfaw
#include "fixtures/phase34a/EqEngine.h"
#undef wfaw
#include <bit>
#include <iostream>
#include <cstdlib>
#include <vector>
#include <limits>
using namespace wfaw;
void check(bool b,const char* msg){if(!b){std::cerr<<"FAIL: "<<msg<<'\n';std::exit(1);}}
template<class T> bool bits(T a,T b){using U=std::conditional_t<sizeof(T)==4,std::uint32_t,std::uint64_t>;return std::bit_cast<U>(a)==std::bit_cast<U>(b);}
template<class T> void cases(double fs,unsigned ch){
  constexpr std::size_t N=1024;
  dsp::EqTargets targets{};targets.bands[0]={true,true,{dsp::FilterShape::bell,1000,8,2}};
  legacy_wfaw::dsp::EqTargets old{};old.bands[0]={true,true,{legacy_wfaw::dsp::FilterShape::bell,1000,8,2}};
  dsp::EqEngine e;legacy_wfaw::dsp::EqEngine orig;gain::OutputGain g;
  check(e.prepare(fs,ch,targets)&&orig.prepare(fs,ch,old)&&g.prepare(fs),"prepare");
  std::array<std::array<T,N>,2> a{},b{},dry{};T* p[]{a[0].data(),a[1].data()};T* q[]{b[0].data(),b[1].data()};
  auto refill=[&](unsigned block){for(unsigned c=0;c<ch;++c)for(unsigned i=0;i<N;++i)dry[c][i]=T(.05*std::sin((block*N+i)*.13*(c+1)));a=dry;b=dry;};
  for(unsigned k=0;k<8;++k){refill(k);if(k==2){targets.bypass=true;old.bypass=true;e.setTargets(targets);orig.setTargets(old);}if(k==4){targets.bypass=false;old.bypass=false;e.setTargets(targets);orig.setTargets(old);}check(e.process(p,ch,N,&g)&&orig.process(q,ch,N),"unity process");for(unsigned c=0;c<ch;++c)for(unsigned i=0;i<N;++i)check(bits(a[c][i],b[c][i]),"bit exact baseline at 0dB");}
  // Flat engine: test settled scale and full dry bypass even at +30 dB.
  for(double db:{-30.,-6.,0.,6.,30.}){targets={};check(e.reset(targets)&&g.prepare(fs,db),"gain init");refill(0);check(e.process(p,ch,N,&g),"gain process");double scale=std::pow(10.,db/20.);for(unsigned c=0;c<ch;++c)for(unsigned i=0;i<N;++i)check(bits(a[c][i],T(double(dry[c][i])*scale)),"settled gain exact");
    targets.bypass=true;e.setTargets(targets);for(unsigned k=0;k<10;++k){refill(k);e.process(p,ch,N,&g);}for(unsigned c=0;c<ch;++c)for(unsigned i=0;i<N;++i)check(bits(a[c][i],dry[c][i]),"dry bypass exact");
  }
  // One shared gain ramp per sample, independent of host block size, including a mid-ramp reversal.
  dsp::EqEngine x,y;gain::OutputGain gx,gy;targets={};check(x.prepare(fs,ch,targets)&&y.prepare(fs,ch,targets)&&gx.prepare(fs)&&gy.prepare(fs),"block setup");
  for(double db:{24.,-12.,0.}){gx.setTarget(db);gy.setTarget(db);refill(3);x.process(p,ch,N,&gx);for(unsigned i=0;i<N;){unsigned n=std::min(37u,unsigned(N-i));T* pp[]{q[0]+i,q[1]+i};y.process(pp,ch,n,&gy);i+=n;}for(unsigned c=0;c<ch;++c)for(unsigned i=0;i<N;++i)check(bits(a[c][i],b[c][i]),"block partition invariance");}
  // Coordinated existing wet/dry crossfade: flat EQ and constant +6 dB, no gain on dry branch.
  check(e.reset(targets)&&g.prepare(fs,6),"fade setup");targets.bypass=true;e.setTargets(targets);double last=2.;for(unsigned k=0;k<10;++k){for(auto& channel:a)channel.fill(T(.125));e.process(p,ch,N,&g);for(unsigned i=0;i<N;++i){double v=double(a[0][i])/.125;check(v<=last+1e-6&&v>=1.,"monotonic bypass fade");last=v;if(ch==2)check(bits(a[0][i],a[1][i]),"stereo linked fade");}}check(last==1.,"bypass settled");
}
int main(){for(double fs:{8000.,44100.,48000.,96000.,192000.,384000.})for(unsigned ch:{1u,2u}){cases<float>(fs,ch);cases<double>(fs,ch);}std::cout<<"24 sample-rate/channel/precision configurations passed: unity vs baseline, signed-zero-capable bit comparison, gain, bypass fade, host partition invariance\n";
 dsp::EqEngine dryEngine; gain::OutputGain dryGain; check(dryEngine.prepare(48000,1)&&dryGain.prepare(48000),"special dry setup"); double special[]{-0.,0.,std::numeric_limits<double>::denorm_min(),-std::numeric_limits<double>::denorm_min()}; double* sp[]{special}; const auto before=std::to_array(special); dryEngine.process(sp,1,4,&dryGain);for(unsigned i=0;i<4;++i)check(bits(before[i],special[i]),"signed zero and subnormal unity");
 gain::OutputGain g;check(g.prepare(48000),"prepare ramp");check(!g.setTarget(NAN)&&!g.setTarget(31.)&&!g.setTarget(-31.),"reject invalid");check(g.setTarget(30.),"ramp target");for(unsigned i=1;i<=960;++i){g.setTarget(30.);check(std::abs(20*std::log10(g.nextScale())-30.*i/960)<1e-10,"linear dB ramp, repeated target");}check(g.settled(),"settled");g.setTarget(0.);for(unsigned i=0;i<960;++i)g.nextScale();check(g.nextScale()==1.,"exact unity endpoint");std::cout<<"20 ms ramp, repeated target and invalid value tests passed\n";
}
