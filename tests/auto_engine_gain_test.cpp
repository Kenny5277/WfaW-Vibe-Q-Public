#include "EqEngine.h"
#define wfaw legacy_wfaw
#include "fixtures/phase34b/EqEngine.h"
#undef wfaw
#include <array>
#include <iostream>
#include <cstdlib>
#include <cstring>
#include <type_traits>
using namespace wfaw;
void check(bool x,const char* m){if(!x){std::cerr<<m<<'\n';std::exit(1);}}
template<class T> void run(double fs,unsigned ch){
 dsp::EqTargets targets{};targets.bands[0]={true,true,{dsp::FilterShape::bell,1000,6,1}};
 legacy_wfaw::dsp::EqTargets old{};old.bands[0]={true,true,{legacy_wfaw::dsp::FilterShape::bell,1000,6,1}};
 legacy_wfaw::dsp::EqEngine base;dsp::EqEngine autoEq;
 legacy_wfaw::gain::OutputGain manual1;gain::OutputGain manual2;gain::AutoGainStage automatic;
 check(base.prepare(fs,ch,old)&&autoEq.prepare(fs,ch,targets)&&manual1.prepare(fs,3)&&manual2.prepare(fs,3)&&automatic.prepare(fs),"prepare");
 constexpr size_t N=1024;std::array<std::array<T,N>,2> x{},a{},b{};T* ap[]={a[0].data(),a[1].data()};T* bp[]={b[0].data(),b[1].data()};
 for(size_t i=0;i<N;++i){x[0][i]=T(.1*std::sin(2*std::numbers::pi_v<double>*1000*i/fs));x[1][i]=T(.2*std::cos(2*std::numbers::pi_v<double>*120*i/fs));}
 x[0][0]=T(-0.);x[1][0]=std::numeric_limits<T>::denorm_min();
 a=b=x;check(base.process(ap,ch,N,&manual1)&&autoEq.process(bp,ch,N,&manual2,&automatic),"process unity auto");check(std::memcmp(a.data(),b.data(),sizeof(a))==0,"auto unity exact previous path");
 check(automatic.prepare(fs,-6),"auto target settled");a=b=x;base.process(ap,ch,N,&manual1);autoEq.process(bp,ch,N,&manual2,&automatic);
 for(unsigned c=0;c<ch;++c)for(size_t i=0;i<N;++i)check(std::abs(double(b[c][i])-double(a[c][i])*std::pow(10.,-6./20))<(std::is_same_v<T,float>?2e-7:1e-12),"separate settled auto gain");
 base.setBypass(true);autoEq.setBypass(true);for(unsigned i=0;i<8;++i){a=b=x;base.process(ap,ch,N,&manual1);autoEq.process(bp,ch,N,&manual2,&automatic);}check(std::memcmp(x.data(),b.data(),sizeof(x))==0,"settled bypass exact dry");
 manual2.setTarget(30);automatic.setTarget(12);a=b=x;autoEq.process(bp,ch,N,&manual2,&automatic);check(std::memcmp(x.data(),b.data(),sizeof(x))==0,"bypass ignores active ramps");
}
int main(){for(double fs:{8000.,44100.,48000.,96000.,192000.,384000.})for(unsigned ch:{1u,2u}){run<float>(fs,ch);run<double>(fs,ch);}std::cout<<"24 sample-rate/layout/precision configurations passed: exact Auto Off, independent wet gain and dry bypass\n";}
