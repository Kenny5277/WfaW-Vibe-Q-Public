#include "SpectrumAnalyzer.h"
#include "SpectrumWorker.h"
#include "EqEngine.h"
#include <iostream>
#include <stdexcept>
#include <memory>
#include <cstring>
using namespace wfaw::analysis;
void check(bool b,const char* why){if(!b)throw std::runtime_error(why);}
constexpr std::size_t N=8192;
template<class S> void test(unsigned ch,double rate){
 using namespace wfaw::dsp;
 constexpr std::size_t k=171;double freq=rate*k/N;
 EqTargets t;t.bands[0]={true,true,{FilterShape::bell,freq,6.,1.}};
 auto dry=std::make_unique<EqEngine>(), tapped=std::make_unique<EqEngine>();check(dry->prepare(rate,ch,t)&&tapped->prepare(rate,ch,t),"prepare");
 TapRing<> ring;ring.configure(rate,ch);ring.setCapture(true);auto a=std::make_unique<SpectrumAnalyzer<>>();a->setSmoothing({0,0});std::array<TapFrame,1024> frames{};
 std::size_t total=N*3;for(std::size_t i=0;i<total;){auto n=std::min<std::size_t>(1+i%511,total-i);std::array<S,511> x{},y{},u{},v{};for(std::size_t j=0;j<n;++j){x[j]=u[j]=S(.1*std::sin(2*std::numbers::pi_v<double>*k*(i+j)/N));y[j]=v[j]=-x[j];}S* p[]={x.data(),y.data()};S* q[]={u.data(),v.data()};ring.beginBlock(q,ch,n);dry->process(p,ch,n);tapped->process(q,ch,n);ring.endBlock(q,ch,n);check(std::memcmp(x.data(),u.data(),n*sizeof(S))==0&&(ch==1||std::memcmp(y.data(),v.data(),n*sizeof(S))==0),"tap changes audio");auto m=ring.pop(frames);check(m==n,"capture block");for(std::size_t j=0;j<m;++j)a->feed(frames[j]);i+=n;}
 const auto& s=a->snapshot();check(s.valid,"FFT valid");check(std::abs(powerDb(s.post[k])-powerDb(s.pre[k])-6.)<.0001,"measured EQ gain");check(!ring.droppedSamples(),"unexpected drop");
}
int main(){try{for(double r:{44100.,48000.,96000.,192000.})for(unsigned c:{1u,2u}){test<float>(c,r);test<double>(c,r);}TapRing<> ring;ring.configure(48000,1);
 for(int session=0;session<2;++session){auto w=std::make_unique<SpectrumWorker>(ring);auto d=std::make_unique<SpectrumWorker::Display>();float x[256]{};const float* p[]={x};for(int i=0;i<40;++i){ring.beginBlock(p,1,256);ring.endBlock(p,1,256);}bool valid=false;for(int i=0;i<400;++i){if(w->readLatest(*d)&&d->valid){valid=true;break;}std::this_thread::sleep_for(std::chrono::milliseconds(5));}check(valid&&d->ticket==ring.captureTicket(),"worker publication");if(session==0){ring.configure(96000,1);bool invalid=false;for(int i=0;i<100;++i){if(w->readLatest(*d)&&!d->valid){invalid=true;break;}std::this_thread::sleep_for(std::chrono::milliseconds(2));}check(invalid,"old-rate display invalidation");for(int i=0;i<40;++i){ring.beginBlock(p,1,256);ring.endBlock(p,1,256);}bool newRate=false;for(int i=0;i<400;++i){if(w->readLatest(*d)&&d->valid&&d->rate==96000){newRate=true;break;}std::this_thread::sleep_for(std::chrono::milliseconds(5));}check(newRate,"new-rate publication");}bool expired=false;for(int i=0;i<400;++i){if(w->readLatest(*d)&&!d->valid){expired=true;break;}std::this_thread::sleep_for(std::chrono::milliseconds(5));}check(expired,"worker stale clear");w.reset();check(!(ring.captureTicket()&1),"worker shutdown");}
 std::cout<<"PASS: 16 active-EQ tap comparisons (bit-exact audio, +6 dB measured), float/double mono/stereo 44.1/48/96/192 kHz; two worker open/expire/close cycles and live rate-generation invalidation\n";
}catch(const std::exception& e){std::cerr<<"FAIL: "<<e.what()<<'\n';return 1;}}
