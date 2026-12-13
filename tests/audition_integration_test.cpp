#include "AuditionMonitor.h"
#include "AuditionRequest.h"
#include "EqEngine.h"
#include "SpectrumTap.h"
#include <iostream>
#include <vector>
#include <memory>
#include <stdexcept>
#include <cstring>
#include <thread>
using namespace wfaw;
void check(bool yes,const char* why){if(!yes)throw std::runtime_error(why);}
template<class T> bool equal(const std::vector<T>& a,const std::vector<T>& b){return a.size()==b.size()&&(a.empty()||std::memcmp(a.data(),b.data(),a.size()*sizeof(T))==0);}
void mailbox(){
 audition::RequestMailbox m; check(!m.read(),"default invalid");auto a=m.currentToken();
 check(m.publish(a,true,0),"publish");auto r=m.read();check(r&&r->armed&&r->slot==0,"read slot zero");
 check(m.publish(a,true,23),"last slot");check(m.read()->slot==23,"last slot read");
 check(!m.publish(a,true,24),"invalid slot");check(m.publish(a,true),"armed no selection");check(m.read()->armed&&!m.read()->slot,"no selection");
 m.invalidate();check(!m.read()&&!m.publish(a,true,0),"stale publication rejected");
 auto b=m.currentToken();check(m.publish(b,true,3),"rearm");check(!m.invalidateIfCurrent(a),"stale destructor");check(m.read()->slot==3,"new editor unaffected");
 check(m.invalidateIfCurrent(b)&&!m.read(),"close");auto c=m.currentToken();check(m.publish(c,false,4),"off");check(!m.read()->armed&&!m.read()->slot,"off clears slot");
 // One publisher, one concurrent invalidator. Once joined, invalidating a token
 // must reject every subsequent publish with that token; no stale request can revive.
 auto t=m.currentToken();std::jthread invalidator([&]{for(int j=0;j<10000;++j)m.invalidate();});
 for(int j=0;j<10000;++j)m.publish(t,true,std::size_t(j%24));
 invalidator.join();
 check(!m.read()&&!m.publish(t,true,0),"concurrent stale request");
}
template<class T> void run(double fs,unsigned ch){
 constexpr std::size_t capacity=1024;
 auto mon=std::make_unique<audition::Monitor<T,capacity>>();check(mon->prepare(fs,ch),"prepare monitor");
 dsp::EqTargets targets{};targets.bands[0]={true,true,{dsp::FilterShape::bell,1000,9,2}};
 dsp::EqEngine eq,ref;check(eq.prepare(fs,ch,targets)&&ref.prepare(fs,ch,targets),"prepare eq");
 analysis::TapRing<4096> tap;tap.configure(fs,ch);tap.setCapture(true);
 std::size_t sample=0;unsigned calls=0;bool sawAudition=false;
 for(int i=0;i<80;++i){
  std::size_t n=i==0?0:i==1?1:i==60?2049:513;
  if(i==2)check(mon->setTarget(true,1000,4),"on");
  if(i==22)check(mon->setTarget(true,3000,1.5),"sweep");
  if(i==35)check(mon->setTarget(false),"off");
  if(i==58)check(mon->setTarget(true,1000,4),"on again");
  if(i==65){check(mon->setTarget(true,1000,4),"rearm");mon->forceDry();} // simulate offline hard suppression
  if(i==69)check(mon->setTarget(true,1000,4),"rearm after offline");
  if(i==73)mon->forceDry(); // simulate bypass/restore hard suppression
  std::vector<T> l(n),r(n),lref,rref;
  for(std::size_t j=0;j<n;++j){double time=double(sample+j)/fs;l[j]=T(.13*std::sin(2*std::numbers::pi_v<double>*1000*time)+.1*std::cos(2*std::numbers::pi_v<double>*4000*time));r[j]=T(-.65*l[j]);}
  sample+=n;lref=l;rref=r;auto inputL=l,inputR=r;
  T* out[]{l.data(),r.data()};T* reference[]{lref.data(),rref.data()};
  const T* tapOut[]{l.data(),r.data()};
  check(ref.process(reference,ch,n),"reference processing");
  auto result=mon->run(out,ch,n,[&]{++calls;tap.beginBlock(tapOut,ch,n);check(eq.process(out,ch,n),"actual processing");tap.endBlock(tapOut,ch,n);});
  check(calls==unsigned(i+1),"normal path exactly once");
  std::vector<analysis::TapFrame> captured(n);check(tap.pop(captured)==n,"tap frame count");
  for(std::size_t j=0;j<n;++j){check(captured[j].preL==float(inputL[j])&&captured[j].postL==float(lref[j]),"pre/post tap unchanged");if(ch==2)check(captured[j].preR==float(inputR[j])&&captured[j].postR==float(rref[j]),"right tap unchanged");}
  if(result==audition::Monitor<T,capacity>::Result::audition){
   for(auto v:l)check(std::isfinite(v)&&std::abs(v)<2,"finite monitored audio");
   if(!equal(l,lref))sawAudition=true;
  }else{check(equal(l,lref)&&(ch==1||equal(r,rref)),"normal audio unchanged");}
  if(i==60)check(result==audition::Monitor<T,capacity>::Result::oversized&&!mon->active(),"oversized fail dry");
  if(i==65||i==73||i==79)check(!mon->active()&&equal(l,lref),"hard dry");
 }
 check(sawAudition,"monitor changed output while active");
}
template<class T> void preSource(double fs,unsigned ch){
 auto mon=std::make_unique<audition::Monitor<T,1024>>();check(mon->prepare(fs,ch),"prepare pre source");
 dsp::EqTargets targets{};targets.bands[0]={true,true,{dsp::FilterShape::bell,1000,18,4}};
 dsp::EqEngine eq;check(eq.prepare(fs,ch,targets),"prepare boosted eq");
 check(mon->setTarget(true,1000,4),"monitor center");
 std::array<T,512> left{},right{};T* out[]{left.data(),right.data()};double inEnergy=0,outEnergy=0;std::size_t j=0;
 for(int block=0;block<int(fs/512)+1;++block){
  for(std::size_t i=0;i<left.size();++i,++j){left[i]=T(.05*std::sin(2*std::numbers::pi_v<double>*1000*j/fs));right[i]=T(-left[i]);if(block>int(fs/1024))inEnergy+=double(left[i])*left[i];}
  mon->run(out,ch,left.size(),[&]{check(eq.process(out,ch,left.size()),"eq pre source");});
  if(block>int(fs/1024))for(std::size_t i=0;i<left.size();++i){outEnergy+=double(left[i])*left[i];if(ch==2)check(left[i]==-right[i],"stereo pre source");}
 }
 check(std::abs(10*std::log10(outEnergy/inEnergy))<.01,"audition uses unity pre-EQ tone, not +18dB output");
}
int main(){mailbox();for(double fs:{44100.,48000.,96000.,192000.})for(unsigned c:{1u,2u}){run<float>(fs,c);run<double>(fs,c);preSource<float>(fs,c);preSource<double>(fs,c);}std::cout<<"Mailbox lifecycle/concurrent invalidation and 16 EQ/tap/monitor and 16 pre-source configurations passed\n";}
