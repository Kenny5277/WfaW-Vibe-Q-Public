#include "EqEngine.h"
#include <bit>
#include <complex>
#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <new>
#include <random>
#include <vector>
#include <string_view>
using namespace wfaw::dsp;
using C=std::complex<double>;
constexpr double pi=std::numbers::pi_v<double>;
// Test-only allocation interception (ordinary, array, aligned, nothrow variants).
static bool tracking=false;static std::size_t allocations=0;
void* operator new(std::size_t n){if(tracking)++allocations;if(auto p=std::malloc(n?n:1))return p;throw std::bad_alloc();}
void* operator new[](std::size_t n){return ::operator new(n);}
void operator delete(void* p) noexcept{std::free(p);}void operator delete[](void* p) noexcept{std::free(p);}
void operator delete(void* p,std::size_t) noexcept{std::free(p);}void operator delete[](void* p,std::size_t) noexcept{std::free(p);}
void* operator new(std::size_t n,const std::nothrow_t&) noexcept{try{return ::operator new(n);}catch(...){return nullptr;}}
void* operator new[](std::size_t n,const std::nothrow_t&) noexcept{return ::operator new(n,std::nothrow);}
void operator delete(void* p,const std::nothrow_t&) noexcept{std::free(p);}void operator delete[](void* p,const std::nothrow_t&) noexcept{std::free(p);}
// C++ aligned allocations. MSVC requires _aligned_malloc/_aligned_free.
#ifdef _MSC_VER
#include <malloc.h>
#endif
void* operator new(std::size_t n,std::align_val_t a){if(tracking)++allocations;auto align=static_cast<std::size_t>(a);
#ifdef _MSC_VER
    auto p=_aligned_malloc(n?n:1,align);
#else
    auto p=std::aligned_alloc(align,((n?n:1)+align-1)/align*align);
#endif
    if(p){return p;}throw std::bad_alloc();}
void* operator new[](std::size_t n,std::align_val_t a){return ::operator new(n,a);}
void operator delete(void* p,std::align_val_t) noexcept{
#ifdef _MSC_VER
    _aligned_free(p);
#else
    std::free(p);
#endif
}
void operator delete[](void* p,std::align_val_t a) noexcept{::operator delete(p,a);}
void operator delete(void* p,std::size_t,std::align_val_t a) noexcept{::operator delete(p,a);}
void operator delete[](void* p,std::size_t,std::align_val_t a) noexcept{::operator delete(p,a);}
void* operator new(std::size_t n,std::align_val_t a,const std::nothrow_t&) noexcept{try{return ::operator new(n,a);}catch(...){return nullptr;}}
void* operator new[](std::size_t n,std::align_val_t a,const std::nothrow_t&) noexcept{return ::operator new(n,a,std::nothrow);}
void operator delete(void* p,std::align_val_t a,const std::nothrow_t&) noexcept{::operator delete(p,a);}void operator delete[](void* p,std::align_val_t a,const std::nothrow_t&) noexcept{::operator delete(p,a);}
void check(bool b,std::string_view s){if(!b){std::cerr<<"FAIL "<<s<<'\n';std::exit(1);}}
template<class T> bool bits(T a,T b){using U=std::conditional_t<sizeof(T)==4,std::uint32_t,std::uint64_t>;return std::bit_cast<U>(a)==std::bit_cast<U>(b);}
BandTarget band(FilterShape shape=FilterShape::bell,double f=1000,double g=12,double q=2){return {true,true,{shape,f,g,q}};}
// Independent analog polynomial oracle from Phase 1A specification, no engine coefficients.
C oracle(BandSpec b,double fs,double f){double A=std::pow(10.,b.gainDb/40.),u=std::tan(pi*f/fs)/std::tan(pi*std::min(b.frequencyHz,.49*fs)/fs);C s(0,u),s2=s*s;double beta=std::sqrt(2*A);switch(b.shape){case FilterShape::bell:return (s2+A/b.q*s+1.)/(s2+s/(A*b.q)+1.);case FilterShape::lowShelf:return A*(s2+beta*s+A)/(A*s2+beta*s+1.);case FilterShape::highShelf:return A*(A*s2+beta*s+1.)/(s2+beta*s+A);case FilterShape::lowCut:return s2/(s2+std::sqrt(2.)*s+1.);case FilterShape::highCut:return 1./(s2+std::sqrt(2.)*s+1.);}std::abort();}
C oracle(EqTargets t,double fs,double f){C h=1.;if(!t.bypass)for(auto b:t.bands)if(active(b))h*=oracle(b.spec,fs,f);return h;}
struct Err{double mag=0,phase=0,deep=0;int n=0;void add(C a,C b){++n;if(std::abs(b)>=.001){mag=std::max(mag,std::abs(20*std::log10(std::abs(a/b))));phase=std::max(phase,std::abs(std::arg(a/b))*180/pi);check(mag<.02&&phase<.2,"response tolerance");}else{deep=std::max(deep,std::abs(a-b));check(deep<1e-6,"deep response");}}void print(const char* s){std::cout<<s<<" n="<<n<<" mag_dB="<<mag<<" phase_deg="<<phase<<" deep_abs="<<deep<<'\n';}};
template<class T> C measure(EqTargets t,double fs,int bin,int settle){EqEngine e;check(e.prepare(fs,2,t),"prepare response");constexpr int N=4096;double w=2*pi*bin/N;C z=0;std::array<T,257> a{},b{};T* p[]{a.data(),b.data()};for(int i=0;i<settle+N;){int k=std::min(257,settle+N-i);for(int j=0;j<k;++j){a[j]=static_cast<T>(.125*std::cos(w*(i+j)));b[j]=0;}check(e.process(p,2,k),"process response");for(int j=0;j<k;++j){check(b[j]==0,"channel isolation");if(i+j>=settle)z+=static_cast<double>(a[j])*std::polar(1.,-w*(i+j));}i+=k;}check(e.stats().overflow==0,"response overflow");return z*(16./N);}
template<class T> void identity(double fs){EqEngine e;EqTargets t;std::array<T,1024>a{},b{},orig{};for(int i=0;i<1024;++i){switch(i%7){case 0:a[i]=T(-0.);break;case 1:a[i]=std::numeric_limits<T>::denorm_min();break;case 2:a[i]=-std::numeric_limits<T>::denorm_min();break;case 3:a[i]=T(4.);break;case 4:a[i]=T(-8.);break;case 5:a[i]=T(.1);break;default:a[i]=0;}}orig=a;T* p[]{a.data(),b.data()};for(int mode=0;mode<4;++mode){t={};if(mode==1)for(auto& x:t.bands)x=band(FilterShape::bell,1000,0,1);if(mode==2){for(auto& x:t.bands)x=band(FilterShape::bell,1000,3,1);t.bypass=true;}if(mode==3){for(auto& x:t.bands)x=band(FilterShape::highShelf,1000,0,1);}check(e.prepare(fs,2,t),"identity prepare");a=orig;check(e.process(p,2,1024),"identity block");for(int i=0;i<1024;++i)check(bits(a[i],orig[i]),"dry bit exact");}}
struct Render {std::vector<double> l,r;EngineStats stats;};
Render sequence(const std::vector<unsigned>& blocks,double fs,unsigned interval){constexpr unsigned N=24000;Render out{std::vector<double>(N),std::vector<double>(N),{}};EqTargets t;for(unsigned j=0;j<24;++j)t.bands[j]=band(static_cast<FilterShape>(j%5),100.+200*j,(int(j)%3-1)*3.,1.+j%3);EqEngine e;check(e.prepare(fs,2,t,{20,10,10,interval}),"sequence prepare");for(unsigned n=0;n<N;++n){out.l[n]=.05*std::sin(2*pi*713*n/fs);out.r[n]=.03*std::cos(2*pi*1817*n/fs);}
    std::mt19937 gen(991);unsigned pos=0,j=0;tracking=true;while(pos<N){if(pos%137==0){for(unsigned i=0;i<24;++i){auto& b=t.bands[i];b.present=(gen()%5!=0);b.enabled=(gen()%4!=0);b.spec.shape=static_cast<FilterShape>(gen()%5);b.spec.frequencyHz=40.+gen()%19960;b.spec.gainDb=(int(gen()%13)-6);b.spec.q=.5+gen()%8;}t.bypass=(gen()%9==0);check(e.setTargets(t),"set targets");}unsigned k=std::min({blocks[j++%blocks.size()],N-pos,137-pos%137});double* p[]{out.l.data()+pos,out.r.data()+pos};check(e.process(p,2,0),"zero block");check(e.process(p,2,k),"event block");pos+=k;}tracking=false;out.stats=e.stats();for(unsigned n=0;n<N;++n)check(std::isfinite(out.l[n])&&std::isfinite(out.r[n]),"finite stressed output");check(out.stats.overflow==0,"stress no overflow");return out;}
int main(){std::cout<<std::setprecision(12);Err ed,ef,er;int identical=0;for(double fs:{44100.,48000.,88200.,96000.,176400.,192000.}){identity<float>(fs);identity<double>(fs);identical+=8192;
    for(int v=0;v<7;++v){EqTargets t;for(unsigned i=0;i<24;++i)if(v==6||i<unsigned(v+1)){auto shape=static_cast<FilterShape>((i+v)%5);double f=shape==FilterShape::lowCut?40.+i:shape==FilterShape::highCut?11000.+i*150:300.+i*250;t.bands[i]=band(shape,f,(int(i+v)%3-1)*4.,.7+(i%3));}for(int bin:{9,85,401}){double f=fs*bin/4096.;C h=oracle(t,fs,f);ed.add(measure<double>(t,fs,bin,int(fs*.4)),h);ef.add(measure<float>(t,fs,bin,int(fs*.4)),h);er.add(*EqEngine::targetResponse(t,f,fs),h);}}
    auto a=sequence({64},fs,4),b=sequence({1,7,31,257,1024},fs,4);check(a.l==b.l&&a.r==b.r,"partition exact");check(a.stats.coefficientDesigns==b.stats.coefficientDesigns,"design count partition exact");}
    ed.print("engine_double");ef.print("engine_float");er.print("target_response");std::cout<<"identity_bit_checks="<<identical<<" partition_samples="<<6*24000*2<<" allocation_calls="<<allocations<<'\n';check(allocations==0,"no new in processing/target update");
    EqEngine e,ref;EqTargets t;t.bands[0]=band(FilterShape::bell,180,24,12);check(e.prepare(48000,1,t)&&ref.prepare(48000,1,t),"prepare mono");auto tick=[](EqEngine& a,double x){double* p[]{&x};check(a.process(p,1,1),"tick");return x;};for(int i=0;i<1000;++i){tick(e,.1);tick(ref,.1);}
    auto old=t; t.bands[0]=band(FilterShape::highCut,8000);check(e.setTargets(t),"shape change");check(bits(tick(e,.2),tick(ref,.2)),"shape first sample continuity");check(e.setBand(0,old.bands[0]),"coalesce shape");for(int i=0;i<1300;++i)tick(e,.2);check(e.settled(),"queued latest settled");auto clone=e;check(e.setBand(0,band(FilterShape::bell,2000,-12,2)),"same shape ramp");check(bits(tick(e,.2),tick(clone,.2)),"ramp first sample continuity");clone=e;check(e.setBypass(true),"bypass");check(bits(tick(e,.2),tick(clone,.2)),"bypass first sample continuity");check(e.setBypass(false),"bypass retarget");tick(e,.2);check(e.setBypass(true),"bypass again");for(int i=0;i<2000;++i)tick(e,.2);check(e.settled()&&bits(tick(e,-0.),-0.),"settled bypass exact");
    check(e.setBypass(false),"unbypass");for(int i=0;i<2000;++i)tick(e,.2);check(e.setBand(0,band(FilterShape::bell,2000,0,2)),"identity ramp");for(int i=0;i<2000;++i)tick(e,.2);check(e.settled()&&bits(tick(e,-0.),-0.),"settled identity exact");
    auto bad=t;bad.bands[23].spec.q=std::numeric_limits<double>::quiet_NaN();auto previous=e.targets();check(!e.setTargets(bad)&&sameTarget(previous.bands[0],e.targets().bands[0]),"invalid target transactional");check(!e.setBand(24,band()),"bad index");check(!e.prepare(100,2),"bad prepare");check(!e.process<double>(nullptr,1,1),"bad buffer");check(e.process<double>(nullptr,1,0),"empty buffer");
    check(e.prepare(48000,2,old)&&ref.prepare(48000,2,old),"exception prepare");for(int i=0;i<1000;++i){double a=.1,b=.2,c=a,d=b;double* p[]{&a,&b};double* q[]{&c,&d};e.process(p,2,1);ref.process(q,2,1);}double a=std::numeric_limits<double>::quiet_NaN(),b=.2,c=.1,d=.2;double* p[]{&a,&b};double* q[]{&c,&d};e.process(p,2,1);ref.process(q,2,1);check(a==0&&bits(b,d)&&e.stats().invalidInput==1,"exception isolation");a=.1;b=.2;e.process(p,2,1);c=.1;d=.2;ref.process(q,2,1);check(bits(b,d),"exception next channel");
    // Force unrepresentable float host output, preserve right channel and recover.
    EqTargets boost;for(auto& v:boost.bands)v=band(FilterShape::bell,1000,30,1);check(e.prepare(48000,2,boost),"overflow prepare");for(int i=0;i<96000;++i){float l=1000.f*std::cos(2*pi*1000*i/48000),r=0;float* x[]{&l,&r};e.process(x,2,1);check(std::isfinite(l)&&r==0,"float guard");}check(e.stats().overflow>0,"overflow counted");auto over=e.stats().overflow;check(e.reset({}),"reset");float fl=2.f,fr=-3.f;float* xx[]{&fl,&fr};e.process(xx,2,1);check(fl==2.f&&fr==-3.f,"recovery after reset");std::cout<<"float_overflow_events="<<over<<"\n";
    // Very low frequency high Q: long settling fixture and display vs streamed transfer.
    EqTargets low;low.bands[0]=band(FilterShape::bell,10,30,24);double fs=48000;int bin=1;double f=fs*bin/4096.;Err lowErr;lowErr.add(measure<double>(low,fs,bin,5000000),oracle(low,fs,f));lowErr.print("low_Hz_high_Q");
    // Mono identity, very large block, exact endpoints and response snapshot.
    check(e.prepare(48000,1),"mono identity prepare");std::vector<double> large(8193,-0.);double* lp[]{large.data()};check(e.process(lp,1,large.size()),"oversize block");for(auto x:large)check(bits(x,-0.),"mono identity bits");
    EqTargets unity;unity.bands[0]=band(FilterShape::bell,1000,0,1);check(e.prepare(48000,1,unity),"unity prepare");check(e.setBand(0,band(FilterShape::bell,30000,0,24)),"unity move");for(int i=0;i<2000;++i)check(bits(tick(e,-0.),-0.),"unity movement bits");
    check(e.prepare(48000,1,old),"per sample retarget prepare");const auto before=*e.frozenResponse(180);for(int i=0;i<1000;++i){check(e.setBand(0,band(FilterShape::bell,2000+i*.01,-12,2)),"per sample target");tick(e,.03);}check(std::abs(*e.frozenResponse(180)-before)>.1,"per sample retarget actually advances");for(int i=0;i<2000;++i)tick(e,.03);check(e.settled()&&std::abs(*e.frozenResponse(1000)-*EqEngine::targetResponse(e.targets(),1000,48000))<1e-12,"frozen settled agrees with target");
    EqTargets cuts;cuts.bands[0]=band(FilterShape::lowCut,1000);check(EqEngine::targetResponse(cuts,0,48000)==C(0,0),"low cut DC");cuts.bands[0]=band(FilterShape::highCut,1000);check(EqEngine::targetResponse(cuts,24000,48000)==C(0,0),"high cut Nyquist");
    // Rapid bypass events must still change the applied mix, rather than stall.
    check(e.prepare(48000,1,old),"rapid bypass prepare");auto h0=*e.frozenResponse(180);for(int i=0;i<1000;++i){e.setBypass(i%2==0);tick(e,.03);}check(std::abs(*e.frozenResponse(180)-h0)>0.01,"bypass rapid retarget advances");
    // Distinct engines, independent histories and independent targets.
    check(e.prepare(48000,1,old)&&ref.prepare(48000,1,old),"independent engines");for(int i=0;i<4000;++i){check(tick(ref,0.)==0.,"unexcited engine remains silent");tick(e,.1);}auto refTarget=ref.targets();e.setBand(0,{});check(sameTarget(refTarget.bands[0],ref.targets().bands[0]),"independent targets");
    // 10 seconds of seeded stereo noise with extreme but valid automation, all five shapes.
    EqTargets stress;for(auto& b:stress.bands)b=band();check(e.prepare(48000,2,stress),"stress prepare");std::mt19937 rng(2137);std::array<double,128> sl{},sr{};double* pp[]{sl.data(),sr.data()};double maxStress=0.;tracking=true;
    for(int j=0;j<3750;++j){if(j%11==0){for(auto& b:stress.bands){b.present=(rng()%8!=0);b.enabled=(rng()%5!=0);b.spec.shape=static_cast<FilterShape>(rng()%5);b.spec.frequencyHz=10.*std::pow(3000.,double(rng()%10001)/10000);b.spec.gainDb=(int(rng()%61)-30);b.spec.q=.1+23.9*double(rng()%1001)/1000;}check(e.setTargets(stress),"long stress targets");}for(unsigned n=0;n<128;++n){sl[n]=.001*(int(rng()%2001)-1000);sr[n]=.001*(int(rng()%2001)-1000);}check(e.process(pp,2,128),"long stress block");for(unsigned n=0;n<128;++n){check(std::isfinite(sl[n])&&std::isfinite(sr[n]),"long stress finite");maxStress=std::max({maxStress,std::abs(sl[n]),std::abs(sr[n])});}}
    tracking=false;check(e.stats().overflow==0&&allocations==0,"stress overflow and allocations");std::cout<<"long_stress_stereo_frames="<<3750*128<<" peak="<<maxStress<<" allocations="<<allocations<<"\n";
    std::cout<<"engine_size_bytes="<<sizeof(EqEngine)<<" latency="<<EqEngine::latencySamples()<<"\nPASS\n";
}
