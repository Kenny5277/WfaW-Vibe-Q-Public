#include "EqEngine.h"
#include "fixtures/phase34c/LegacyEngine.h"
#include "RoutedGraph.h"
#include <array>
#include <vector>
#include <cstring>
#include <iostream>
#include <stdexcept>
#include <chrono>
using namespace wfaw;using namespace wfaw::routing;
void check(bool b,const char* s){if(!b)throw std::runtime_error(s);}
using dsp::FilterShape;
constexpr std::array rates{8000.,44100.,48000.,96000.,192000.,384000.};
Pair signal(size_t n,double fs){return {.11*std::sin(n*2*std::numbers::pi*23/fs)+.17*std::cos(n*2*std::numbers::pi*997/fs),.12*std::cos(n*2*std::numbers::pi*23/fs)+.08*std::sin(n*2*std::numbers::pi*357/fs)};}
dsp::EqTargets targets(bool mixed){dsp::EqTargets t;for(unsigned i=0;i<24;++i)t.bands[i]={true,i%6!=0,{FilterShape(i%5),20.+i*390.,double(int(i%7)-3),.75+i%3},mixed?Placement(i%5):Placement::stereo};return t;}
dsp::legacy::EqTargets old(dsp::EqTargets t){dsp::legacy::EqTargets o;for(unsigned i=0;i<24;++i)o.bands[i]={t.bands[i].present,t.bands[i].enabled,t.bands[i].spec};o.bypass=t.bypass;return o;}
template<class T> void legacy(double fs,unsigned ch){auto t=targets(false);dsp::EqEngine a;dsp::legacy::EqEngine b;check(a.prepare(fs,ch,t)&&b.prepare(fs,ch,old(t)),"prepare legacy");gain::OutputGain ma,mb;gain::AutoGainStage ga,gb;ma.prepare(fs);mb.prepare(fs);ga.prepare(fs);gb.prepare(fs);size_t offset=0;
 for(unsigned block=0;block<90;++block){size_t n=1+(block*53)%511;if(block%7==0){auto& x=t.bands[block%24];x.spec.gainDb=double(int(block%61)-30);x.spec.frequencyHz=10+block*22;x.spec.shape=FilterShape((block/7)%5);x.enabled=!x.enabled;}
 if(block==20||block==50)t.bypass=!t.bypass;
 check(a.setTargets(t)&&b.setTargets(old(t)),"target");if(block%11==0){ma.setTarget(double(int(block%61)-30));mb.setTarget(ma.targetDb());ga.setTarget(double(int(block%25)-12));gb.setTarget(ga.targetDb());}
 std::array<std::array<T,512>,2> x{},y{};for(size_t i=0;i<n;++i){auto s=signal(offset+i,fs);x[0][i]=T(s.l);x[1][i]=T(s.r);}x[0][0]=T(-0.);x[1][0]=std::numeric_limits<T>::denorm_min();y=x;T* p[]{x[0].data(),x[1].data()},*q[]{y[0].data(),y[1].data()};check(a.process(p,ch,n,&ma,&ga)&&b.process(q,ch,n,&mb,&gb),"process");for(unsigned c=0;c<ch;++c)check(std::memcmp(p[c],q[c],n*sizeof(T))==0,"legacy bits");offset+=n;}
}
// Independently process each band in its selected basis, no L/R projection.
void staticOracle(double fs,unsigned ch,double& maxerr){auto t=targets(true);dsp::EqEngine a;check(a.prepare(fs,ch,t),"mixed prep");std::array<dsp::legacy::engine_detail::Path,24> filters{};dsp::legacy::EngineStats stats;for(unsigned i=0;i<24;++i)filters[i].init(t.bands[i].enabled,t.bands[i].spec,fs,stats);
 for(size_t n=0;n<8192;++n){auto x=signal(n,fs),y=x;bool bad=false;for(unsigned i=0;i<24;++i){auto p=t.bands[i].placement;auto& f=filters[i];if(ch==1){if(monoActive(p))y.l=f.tick(y.l,0,bad);}else y=routing::process(p,y,[&](double v,unsigned c){return f.tick(v,c,bad);});}double* d[]{&x.l,&x.r};check(a.process(d,ch,1)&&!bad,"oracle process");maxerr=std::max(maxerr,std::abs(x.l-y.l));if(ch==2)maxerr=std::max(maxerr,std::abs(x.r-y.r));}
}
// Block partitions with identical sample-offset events. Also stress shape,
// enable, placement, trim, auto correction, bypass and rapid retarget together.
template<class T> void partition(double fs,unsigned ch){auto t=targets(true);dsp::EqEngine a,b;check(a.prepare(fs,ch,t)&&b.prepare(fs,ch,t),"mixed prep");gain::OutputGain ma,mb;gain::AutoGainStage ga,gb;ma.prepare(fs);mb.prepare(fs);ga.prepare(fs);gb.prepare(fs);size_t offset=0;
 for(unsigned event=0;event<30;++event){auto& z=t.bands[event%24];z.placement=Placement((event/2+1)%5);z.spec.shape=FilterShape((event+1)%5);z.spec.frequencyHz=23+event*19;z.spec.gainDb=double(int(event)-15);z.spec.q=24.;z.enabled=!z.enabled;t.bypass=event%11==7;check(a.setTargets(t)&&b.setTargets(t),"mixed target");ma.setTarget(double(int(event)-15));mb.setTarget(ma.targetDb());ga.setTarget(double(int(event%25)-12));gb.setTarget(ga.targetDb());constexpr size_t n=517;std::array<std::array<T,n>,2> x{},y{};for(size_t i=0;i<n;++i){auto s=signal(offset+i,fs);x[0][i]=T(s.l);x[1][i]=T(s.r);}y=x;T* p[]{x[0].data(),x[1].data()};check(a.process(p,ch,n,&ma,&ga),"whole");for(size_t i=0;i<n;){size_t count=std::min(n-i,1+(i*17)%47);T* q[]{y[0].data()+i,y[1].data()+i};check(b.process(q,ch,count,&mb,&gb),"partition");i+=count;}for(unsigned c=0;c<ch;++c)check(std::memcmp(x[c].data(),y[c].data(),n*sizeof(T))==0,"partition bits");offset+=n;}
 check(!a.stats().overflow&&!b.stats().overflow,"no overflow");}
void safety(){dsp::EqEngine a;auto t=targets(true);check(a.prepare(48000,2,t),"safety");auto bad=t;bad.bands[1].placement=Placement(255);check(!a.setTargets(bad),"invalid route");double l=std::numeric_limits<double>::quiet_NaN(),r=.25;double* p[]{&l,&r};check(a.process(p,2,1)&&l==0&&r==.25&&a.stats().invalidInput==1,"invalid pair policy");l=std::numeric_limits<double>::max();r=-l;check(a.process(p,2,1)&&std::isfinite(l)&&std::isfinite(r),"finite recovery");t.bypass=true;a.reset(t);l=-0.;r=1e-300;check(a.process(p,2,1)&&std::signbit(l)&&r==1e-300,"bypass bits");}
void stereoRecoveryAfterMorph() {
    constexpr double sampleRate = 48000;
    constexpr std::size_t split = 980;
    std::array<std::array<double, 1100>, 2> input{};
    for (std::size_t i = 0; i < input[0].size(); ++i) {
        const auto sample = signal(i, sampleRate);
        input[0][i] = sample.l;
        input[1][i] = sample.r;
    }
    input[0][1000] = std::numeric_limits<double>::quiet_NaN();
    auto whole = input;
    auto partitioned = input;
    dsp::EqTargets targets;
    targets.bands[0] = {true, true, {FilterShape::bell, 1000, 6, 1}, Placement::mid};
    dsp::EqEngine a, b;
    check(a.prepare(sampleRate, 2, targets) && b.prepare(sampleRate, 2, targets), "prepare recovery morph");
    targets.bands[0].placement = Placement::stereo;
    check(a.setTargets(targets) && b.setTargets(targets), "target recovery morph");
    double* wholeChannels[]{whole[0].data(), whole[1].data()};
    double* first[]{partitioned[0].data(), partitioned[1].data()};
    double* second[]{first[0] + split, first[1] + split};
    check(a.process(wholeChannels, 2, whole[0].size()) && b.process(first, 2, split)
          && b.process(second, 2, whole[0].size() - split), "process recovery morph");
    check(whole == partitioned && whole[0][1000] == 0 && whole[1][1000] != input[1][1000]
          && a.stats().invalidInput == 1 && b.stats().invalidInput == 1, "Stereo recovery after final routing morph");
}

void graph(){auto v=responseViews(*matrix(Placement::side,Complex(2.)));check(v&&std::abs(v->allDb-10*std::log10(2.5))<1e-12&&std::abs(v->midDb)<1e-12&&std::abs(v->sideDb-20*std::log10(2.))<1e-12,"side graph");auto left=*matrix(Placement::left,Complex(2.)),mid=*matrix(Placement::mid,Complex(2.));auto a=multiply(mid,left),b=multiply(left,mid);check(std::abs(a.rl-b.rl)>.1,"order matters");dsp::EqTargets t; t.bands[0]={true,true,{FilterShape::bell,1000,6,1},Placement::left};t.bands[1]={true,true,{FilterShape::bell,1000,6,1},Placement::mid};auto actual=dsp::EqEngine::targetMatrix(t,1000,48000);auto g=std::pow(10.,6./20.);auto expected=multiply(*matrix(Placement::mid,g),*matrix(Placement::left,g));check(actual&&std::abs(actual->rl-expected.rl)<1e-12,"engine target matrix order");check(!dsp::EqEngine::targetResponse(t,1000,48000),"reject misleading scalar");}
void benchmark(){for(double fs:{48000.,192000.,384000.}){for(bool mixed:{false,true}){auto t=targets(mixed);for(unsigned i=0;i<24;++i){auto& b=t.bands[i];b.enabled=true;b.spec={FilterShape::bell,30.+i*370.,double(i%2?3:-3),1.};}dsp::EqEngine a;a.prepare(fs,2,t);std::array<double,512> l{},r{};double* p[]{l.data(),r.data()};double elapsed=0,checksum=0;for(size_t j=0;j<size_t(fs*2/512);++j){for(size_t i=0;i<512;++i){auto s=signal(j*512+i,fs);l[i]=s.l;r[i]=s.r;}auto start=std::chrono::steady_clock::now();a.process(p,2,512);elapsed+=std::chrono::duration<double>(std::chrono::steady_clock::now()-start).count();checksum+=l[0]+r[0];}check(std::isfinite(checksum),"benchmark finite");std::cout<<fs<<" Hz "<<(mixed?"mixed":"Stereo")<<" 24 bands: "<<elapsed*500<<" ms processing / audio second; checksum "<<checksum<<'\n';}}}
int main(){try{double err=0;for(auto fs:rates)for(unsigned ch:{1u,2u}){legacy<float>(fs,ch);legacy<double>(fs,ch);staticOracle(fs,ch,err);partition<float>(fs,ch);partition<double>(fs,ch);}check(err<1e-8,"static oracle");safety();stereoRecoveryAfterMorph();graph();std::cout<<"PASS 24 legacy bit-exact and 24 mixed partition configurations; 12 independent static oracles, max abs error "<<err<<"; safety checks\n";benchmark();}catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}}
