#include "RoutingMorph.h"
#include "EqEngine.h"
#include <iostream>
#include <stdexcept>
using namespace wfaw;using namespace wfaw::routing;
void check(bool v,const char* m){if(!v)throw std::runtime_error(m);}
using P=dsp::engine_detail::Path;
Pair signal(unsigned n,double fs){double t=n/fs;return {.25*std::sin(2*std::numbers::pi*23*t)+.12*std::cos(2*std::numbers::pi*997*t),.31*std::cos(2*std::numbers::pi*23*t)+.09*std::sin(2*std::numbers::pi*157*t)};}
int main(){try{
 double error=0,jump=0;unsigned cases=0;
 for(double fs:{8000.,44100.,48000.,96000.,192000.,384000.})for(unsigned start=0;start<5;++start)for(unsigned end=0;end<5;++end){
    RoutingMorph morph;check(morph.prepare(fs,Placement(start)),"prepare");auto b=dsp::BandSpec{dsp::FilterShape::bell,23.,18.,24.};dsp::EngineStats stats;P lr,ms;lr.init(true,b,fs,stats);ms.init(true,b,fs,stats);unsigned warm=unsigned(fs*.12),len=unsigned(std::round(fs*.02))+1;
    for(unsigned n=0;n<warm+2*len+13;++n){
      bool retarget=n==warm||n==warm+len/3;auto before=morph.last();if(retarget)check(morph.setTarget(Placement(n==warm?end:(end+2)%5)),"target");
      if(n==warm+len/2){b.frequencyHz=31.;b.gainDb=-9.;b.q=8.;lr.retarget(b,len);ms.retarget(b,len);}
      auto p=morph.next();double step=std::max({std::abs(p.ll-before.ll),std::abs(p.lr-before.lr),std::abs(p.rr-before.rr)});jump=std::max(jump,step);if(retarget&&n==warm)check(step==0,"first sample unchanged");
      lr.advance(fs,4,stats);ms.advance(fs,4,stats);auto x=signal(n,fs);bool bad=false;Pair y{lr.tick(x.l,0,bad),lr.tick(x.r,1,bad)};auto actual=applyProjection(p,x,y);
      double m=(x.l+x.r)*rootHalf,s=(x.l-x.r)*rootHalf,dm=(ms.tick(m,0,bad)-m)*rootHalf,ds=(ms.tick(s,1,bad)-s)*rootHalf;
      error=std::max({error,std::abs(dm+ds-(y.l-x.l)),std::abs(dm-ds-(y.r-x.r)),std::abs(actual.l-(x.l+p.ll*(dm+ds)+p.lr*(dm-ds))),std::abs(actual.r-(x.r+p.lr*(dm+ds)+p.rr*(dm-ds)))});check(!bad,"finite filter");
    }
    check(morph.settled(),"settled");auto p=projection(Placement((end+2)%5)),q=morph.last();check(p.ll==q.ll&&p.lr==q.lr&&p.rr==q.rr,"exact endpoint");++cases;
 }
 check(error<1e-8,"warm linear superposition");check(jump<=1./160+1e-12,"ramp step bound");
 dsp::EqTargets targets;for(unsigned i=0;i<24;++i){targets.bands[i]={true,true,{dsp::FilterShape(i%5),100.+i*100.,double(int(i%5)-2),1.}};}dsp::EqEngine engine;check(engine.prepare(48000,2,targets),"baseline");std::array<dsp::engine_detail::Slot,24> slots{};dsp::EngineStats stats;for(unsigned i=0;i<24;++i)slots[i].init(targets.bands[i],48000,stats);
 for(unsigned n=0;n<8192;++n){auto x=signal(n,48000);double l=x.l,r=x.r;double* data[]{&l,&r};check(engine.process(data,2,1),"process");for(auto& slot:slots){slot.advance(48000,961,481,4,stats);bool bad=false;x=applyProjection(projection(Placement::stereo),x,{slot.tick(x.l,0,bad),slot.tick(x.r,1,bad)});slot.finish();check(!bad,"slot");}check(x.l==l&&x.r==r,"exact stereo baseline");}
 for(auto mode:{Placement::stereo,Placement::left,Placement::right,Placement::mid,Placement::side}){Pair x{-0.,1e-300};auto y=applyProjection(projection(mode),x,x);check(std::signbit(y.l)&&y.r==x.r,"dry bits");}
 std::cout<<"PASS "<<cases<<" rate/route pairs, rapid retarget, simultaneous frequency/gain/Q ramp\nMax warm-basis absolute sample error: "<<error<<"\nMax projection step: "<<jump<<"\nPASS 24-slot exact Stereo baseline, 8192 stereo double samples; dry signed zero\n";
}catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}}
