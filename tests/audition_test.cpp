#include "Audition.h"
#include <vector>
#include <iostream>
#include <random>
#include <stdexcept>
#include <cstring>
using namespace wfaw;
void check(bool b,const char* msg){if(!b)throw std::runtime_error(msg);}
template<class T> double measured(double fs,double center,double q,double hz,unsigned ch){
 audition::Filter f;check(f.prepare(fs,ch),"prepare");check(f.setTarget(true,center,q),"target");
 const auto n=std::size_t(std::max(fs*1.,fs*q/center*8));std::vector<T> input(n),normal(n),r(n),rr(n);
 for(std::size_t i=0;i<n;++i){input[i]=T(.2*std::sin(2*std::numbers::pi_v<double>*hz*i/fs));r[i]=-input[i];normal[i]=T(.4);rr[i]=T(-.4);}
 T* o[]{normal.data(),rr.data()};const T* x[]{input.data(),r.data()};check(f.process(o,x,ch,n),"process");
 double a=0,b=0;for(auto i=n/2;i<n;++i){a+=double(normal[i])*normal[i];b+=double(input[i])*input[i];if(ch==2)check(normal[i]==-rr[i],"channel isolation/sign");}return std::sqrt(a/b);
}
template<class T> void transitions(double fs,unsigned ch){
 audition::Filter f;check(f.prepare(fs,ch),"prepare transition");std::vector<T> input(513),out(513),right(513);std::mt19937 gen(16);std::uniform_real_distribution<double> rnd(-.5,.5);
 const T* x[]{input.data(),input.data()};T* y[]{out.data(),right.data()};
 for(int block=0;block<500;++block){for(auto& v:input)v=T(rnd(gen));out=input;right=input;check(f.setTarget(block%13!=0,10*std::pow(3000.,(block%97)/96.),.1*std::pow(240.,(block%71)/70.)),"sweep target");check(f.process(y,x,ch,input.size()),"sweep process");for(auto v:out)check(std::isfinite(v)&&std::abs(v)<10,"bounded stress output");}
 f.setTarget(false);for(int b=0;b<20;++b){out=input;right=input;check(f.process(y,x,ch,input.size()),"fade out");}
 check(!f.active(),"off settled");out=input;right=input;out[0]=T(-0.);auto copy=out;check(f.process(y,static_cast<const T* const*>(nullptr),ch,out.size()),"dry process");check(std::memcmp(out.data(),copy.data(),out.size()*sizeof(T))==0,"bit exact dry");
 f.setTarget(true);f.forceDry();check(!f.active(),"force dry");check(!f.setTarget(true,0,1),"invalid hz");
}
void placedAudition(){
 using routing::Placement;
 for(auto mode:{Placement::stereo,Placement::left,Placement::right,Placement::mid,Placement::side}){
  audition::Filter f;check(f.prepare(48000,2)&&f.setTarget(true,1000,1,mode),"routed monitor prepare");
  std::array<double,2400> l{},r{},outL{},outR{};
  for(std::size_t i=0;i<l.size();++i){
   const auto sine=std::sin(2.*std::numbers::pi*i/48.);
   l[i]=.2*sine;r[i]=.1*sine;
  }
  const double* input[]{l.data(),r.data()};double* output[]{outL.data(),outR.data()};
  check(f.process(output,input,2,l.size()),"routed monitor process");
  for(std::size_t i=1200;i<l.size();++i){
   const auto p=routing::applyProjection(routing::projection(mode),{0,0},{l[i],r[i]});
   check(std::abs(outL[i]-p.l)<1e-10&&std::abs(outR[i]-p.r)<1e-10,"audition preserved component position");
  }
  check(f.prepare(48000,1)&&f.setTarget(true,1000,1,mode)==routing::monoActive(mode),"mono audition availability");
 }
}
int main(){placedAudition();double maxError=0;unsigned cases=0;for(double fs:{44100.,48000.,96000.,192000.})for(double center:{80.,1000.,8000.})for(double q:{.5,2.,8.})for(double ratio:{.5,1.,2.}){
 double hz=center*ratio;double u=std::tan(std::numbers::pi_v<double>*hz/fs)/std::tan(std::numbers::pi_v<double>*center/fs);double expected=(u/q)/std::hypot(1-u*u,u/q);double actual=measured<double>(fs,center,q,hz,2);double e=std::abs(20*std::log10(actual/expected));maxError=std::max(maxError,e);check(e<.12,"response error");++cases;}
 for(double fs:{44100.,48000.,96000.,192000.})for(unsigned c:{1u,2u}){transitions<float>(fs,c);transitions<double>(fs,c);}
 std::cout<<cases<<" response cases, max error "<<maxError<<" dB; 16 float/double mono/stereo sweep and dry tests passed\n";
}
