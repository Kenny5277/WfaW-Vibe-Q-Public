#include "SpectrumAnalyzer.h"
#include <iostream>
#include <stdexcept>
#include <thread>
#include <memory>
#include <chrono>
using namespace wfaw::analysis;
void check(bool b,const char* why){if(!b)throw std::runtime_error(why);}
void near(double a,double b,double e,const char* why){check(std::abs(a-b)<=e,why);}
constexpr std::size_t N=8192,H=N/4;
int main(){try{
 auto a=std::make_unique<SpectrumAnalyzer<N,H>>();a->setSmoothing({0,0});unsigned cases=0;
 for(double fs:{44100.,48000.,96000.,192000.})for(unsigned ch:{1u,2u})for(unsigned k:{2u,17u,171u,1024u,3000u,4094u}){
  a->reset();unsigned count=0;for(std::size_t i=0;i<N+2*H;++i){float x=float(.5*std::sin(2*std::numbers::pi_v<double>*k*i/N));count+=a->feed({x,-x,x*.25f,-x*.25f,1,1,i,fs,ch});}
  auto& s=a->snapshot();check(count==3&&s.valid&&s.endSample==N+2*H-1,"hop cadence");near(powerDb(s.pre[k]),20*std::log10(.5),.00001,"sine amplitude");near(powerDb(s.post[k])-powerDb(s.pre[k]),20*std::log10(.25),.00001,"pre/post ratio");check(std::max_element(s.rawPre.begin(),s.rawPre.end())-s.rawPre.begin()==k,"peak bin");++cases;
 }
 a->reset();std::array<float,N> sig{};for(std::size_t i=0;i<N;++i){sig[i]=float(.31*std::sin(.037*i)+.1*std::cos(.113*i));a->feed({sig[i],0,sig[i],0,1,1,i,48000,1});}
 for(std::size_t k:{0,1,47,48,147,148,4096}){std::complex<double> z{};double sum=0;for(std::size_t i=0;i<N;++i){double w=.5-.5*std::cos(2*std::numbers::pi_v<double>*i/N);sum+=w;z+=double(sig[i])*w*std::polar(1.,-2*std::numbers::pi_v<double>*k*i/N);}double g=(k==0||k==N/2?1.:2.)/sum;near(a->snapshot().rawPre[k],std::norm(z)*g*g,1e-12,"direct DFT");}
 for(bool nyquist:{false,true}){a->reset();for(std::size_t i=0;i<N;++i){float x=nyquist&&(i&1)?-.25f:.25f;a->feed({x,0,x,0,1,1,i,48000,1});}near(a->snapshot().pre[nyquist?N/2:0],.0625,1e-12,"DC/Nyquist calibration");}
 a->reset();for(std::size_t i=0;i<N;++i)a->feed({1,0,0,0,1,1,i,48000,2});near(a->snapshot().pre[0],.5,1e-12,"one-sided stereo power");
 a->reset();for(std::size_t i=0;i<N;++i)a->feed({0,0,0,0,1,1,i,48000,1});near(powerDb(a->snapshot().pre[1]),floorDb,0,"silence");
 a->setSmoothing({.035,.25});a->reset();for(std::size_t i=0;i<N;++i)a->feed({1,0,1,0,1,1,i,48000,1});double old=a->snapshot().pre[0];for(std::size_t i=N;i<N+H;++i)a->feed({0,0,0,0,1,1,i,48000,1});auto& s=a->snapshot();near(s.pre[0],old+(s.rawPre[0]-old)*(-std::expm1(-double(H)/(48000*.25))),1e-12,"release coefficient");
 for(int mode=0;mode<4;++mode){a->reset();for(std::size_t i=0;i<N;++i)a->feed({0,0,0,0,1,1,i,48000,1});check(a->snapshot().valid,"valid before discontinuity");TapFrame f{0,0,0,0,mode==0?3u:1u,mode==1?2u:1u,N+(mode==2?1u:0u),mode==3?96000.:48000.,1};check(!a->feed(f)&&!a->snapshot().valid,"gap invalidation");for(std::size_t i=1;i<N;++i){++f.sample;a->feed(f);}check(a->snapshot().valid,"refill after gap");}
 a->reset();for(std::size_t i=0;i<N;++i)a->feed({NAN,INFINITY,0,0,1,1,i,48000,2});check(std::isfinite(a->snapshot().pre[0]),"nonfinite sanitization");
 std::array<double,5> p{0,1,4,1,0};near(displayPower(p,8,1.1,2.1),4,0,"pixel peak");near(displayPower(p,8,.25,.5),.5,1e-12,"interpolation");near(displayPower(p,8,5,6),0,0,"beyond Nyquist");
 TapRing<8> ring;ring.configure(48000,1);float in[6]{1,2,3,4,5,6},out[6]{2,4,6,8,10,12};const float* ip[]={in};const float* op[]={out};std::array<TapFrame,8> got{};
 ring.beginBlock(ip,1,6);ring.endBlock(op,1,6);check(ring.pop(got)==0,"disabled capture");auto token=ring.setCapture(true);
 ring.beginBlock(ip,1,6);check(ring.pop(got)==0,"no half publication");ring.endBlock(op,1,6);check(ring.pop(std::span(got).first(3))==3,"partial pop");check(got[2].postL==6&&got[2].sample==8&&got[2].ticket==token,"pairing");
 ring.beginBlock(ip,1,6);ring.endBlock(op,1,6);check(ring.droppedSamples()==6,"overflow");check(ring.pop(got)==3,"remaining");ring.beginBlock(ip,1,6);ring.endBlock(op,1,6);check(ring.pop(got)==6&&got[0].sample==18,"wrap and gap");
 ring.beginBlock(ip,1,6);ring.setCapture(false);ring.endBlock(op,1,6);check(ring.pop(got)==0,"cancel unpublished block");ring.setCapture(true);ring.configure(96000,1);ring.beginBlock(ip,1,6);ring.endBlock(op,1,6);check(ring.pop(got)==6&&got[0].sample==0&&got[0].rate==96000&&got[0].stream==2,"reconfigure");
 ring.beginBlock(ip,1,6,false);ring.endBlock(op,1,6);check(ring.pop(got)==0,"offline capture disabled");ring.beginBlock(ip,1,6);ring.endBlock(op,1,6);check(ring.pop(got)==6&&got[0].sample==12,"offline gap");
 double huge[2]{1e300,-1e300};const double* hp[]={huge};ring.beginBlock(hp,1,2);ring.endBlock(hp,1,2);check(ring.pop(got)==2&&std::isfinite(got[0].preL)&&std::isfinite(got[1].postL),"double capture bounds");
 TapRing<1024> concurrent;concurrent.configure(48000,1);concurrent.setCapture(true);std::atomic<bool> done=false,bad=false;std::uint64_t received=0;
 std::thread consumer([&]{std::array<TapFrame,93> buf{};std::uint64_t prev=0;bool first=true;for(;;){bool ended=done.load(std::memory_order_acquire);auto n=concurrent.pop(buf);for(std::size_t i=0;i<n;++i){auto f=buf[i];if(f.postL!=2*f.preL||(!first&&f.sample<=prev)||f.preL!=float(f.sample%1000))bad=true;prev=f.sample;first=false;++received;}if(!n){if(ended)break;std::this_thread::yield();}}});
 constexpr std::size_t total=1000000;for(std::size_t i=0;i<total;){float x[127],y[127];auto n=std::min<std::size_t>(1+(i%127),total-i);for(std::size_t j=0;j<n;++j){x[j]=float((i+j)%1000);y[j]=2*x[j];}const float* xp[]={x};const float* yp[]={y};concurrent.beginBlock(xp,1,n);concurrent.endBlock(yp,1,n);i+=n;}done.store(true,std::memory_order_release);consumer.join();check(!bad&&received>0&&received+concurrent.droppedSamples()==total,"concurrent ring integrity/accounting");
 std::cout<<"PASS: "<<cases<<" tone configurations, independent DFT, DC/Nyquist, stereo power, silence, smoothing, four discontinuities, display mapping, ring lifecycle and 1,000,000 concurrent input samples ("<<received<<" delivered, "<<concurrent.droppedSamples()<<" intentionally dropped)\n";
}catch(const std::exception& e){std::cerr<<"FAIL: "<<e.what()<<'\n';return 1;}}
