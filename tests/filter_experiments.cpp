#include "FilterExperiments.h"
#include <bit>
#include <complex>
#include <cstdlib>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <random>
#include <string_view>
#include <vector>
using namespace wfaw::dsp;
using namespace wfaw::dsp::experiment;
using C=std::complex<double>;
constexpr double pi=std::numbers::pi_v<double>;
void require(bool b,std::string_view s){if(!b){std::cerr<<"FAIL "<<s<<'\n';std::exit(1);}}
double db(double x){return 20*std::log10(x);}
// Independently evaluate the analog-domain specification (not digital coefficients).
C oracle(BandSpec b,double fs,double f){
    double A=std::pow(10.,b.gainDb/40.),u=std::tan(pi*f/fs)/std::tan(pi*std::min(b.frequencyHz,0.49*fs)/fs);
    C s(0,u),s2=s*s;double beta=std::sqrt(2*A);
    switch(b.shape){
        case FilterShape::bell:return (s2+A/b.q*s+1.)/(s2+s/(A*b.q)+1.);
        case FilterShape::lowShelf:return A*(s2+beta*s+A)/(A*s2+beta*s+1.);
        case FilterShape::highShelf:return A*(A*s2+beta*s+1.)/(s2+beta*s+A);
        case FilterShape::lowCut:return s2/(s2+std::sqrt(2.)*s+1.);
        case FilterShape::highCut:return 1./(s2+std::sqrt(2.)*s+1.);
    } std::abort();
}
struct Errors{double mag=0,phase=0,deep=0;int n=0;void add(C h,C ref){require(std::isfinite(std::abs(h)),"finite response");++n;if(std::abs(ref)>=.001){mag=std::max(mag,std::abs(db(std::abs(h)/std::abs(ref))));phase=std::max(phase,std::abs(std::arg(h/ref))*180/pi);require(mag<=.02&&phase<=.2,"response accuracy");}else{deep=std::max(deep,std::abs(h-ref));require(deep<1e-6,"deep null");}}};
// Independent quadrature projection over final cycles; an integer-cycle tone.
template<class F> C measure(F factory,double fs,double f,int settle,int count,bool floatHost=false){
    auto tick=factory(); C sum=0;double w=2*pi*f/fs;
    for(int i=0;i<settle+count;++i){double x=.125*std::cos(w*i);if(floatHost)x=static_cast<float>(x);double y=tick(x);if(floatHost)y=static_cast<float>(y);require(std::isfinite(y),"finite stream");if(i>=settle)sum+=y*std::polar(1.,-w*i);}
    return sum*(16./count);
}
int main(int argc,char**argv){
    std::cout<<std::setprecision(12);
    Errors direct,svf,cf,cd;int identity=0,extreme=0;double maxDouble=0;
    for(double fs:{44100.,48000.,88200.,96000.,176400.,192000.}){
        // Modest and extreme static settings, with sufficient settling for selected poles.
        for(int shape=0;shape<5;++shape)for(double fc:{80.,1000.,8000.,30000.})for(double gain:{-30.,0.,30.})for(double q:{.1,1.,24.}){
            BandSpec b{static_cast<FilterShape>(shape),fc,gain,q};auto c=design(b,fs);auto v=svfDesign(b,fs);require(c.has_value()&&v.has_value(),"valid design");
            for(int bin:{8,43,211}){int count=4096;double f=fs*bin/count;auto co=c->coefficients;C root=std::sqrt(C(co.a1*co.a1-4*co.a2,0));double r=std::max(std::abs((-co.a1+root)/2.),std::abs((-co.a1-root)/2.));int settle=static_cast<int>(std::ceil(std::log(1e-15)/std::log(std::max(r,1e-8))))+4096;auto ref=oracle(b,fs,f);
                auto fd=[&](){return [s=DirectSection{},co=c->coefficients](double x)mutable{return s.tick(x,co);};};
                auto fv=[&](){return [s=SvfSection{},co=*v](double x)mutable{return s.tick(x,co);};};
                direct.add(measure(fd,fs,f,settle,count),ref);svf.add(measure(fv,fs,f,settle,count),ref);
            }
        }
        // 24-slot cascades, six deterministic variants, varied inactive slots; true complex product oracle.
        for(int variant=0;variant<6;++variant){Cascade c;std::array<BandSpec,24> specs{};
            for(int i=0;i<24;++i){specs[i]={static_cast<FilterShape>(i%5), 200.*std::pow(30.,(i+variant)%24/23.),((i+variant)%3-1)*3.,.6+(i%4)*.5};
                // For mixed cuts keep the passband reasonably wide.
                if(i%5==3)specs[i].frequencyHz=30.+i;
                if(i%5==4)specs[i].frequencyHz=10000.+i*100;
                c.coeff[i]=design(specs[i],fs)->coefficients;c.enabled[i]=(variant==5|| (i+variant)%4!=0);
            }
            for(int bin:{8,43,100,211,420}){int count=4096;double f=fs*bin/count;C ref=1.;for(int i=0;i<24;++i)if(c.enabled[i])ref*=oracle(specs[i],fs,f);
                auto make=[&](){return [s=c](double x)mutable{return s.tick(x);};};cd.add(measure(make,fs,f,static_cast<int>(fs*.75),count),ref);cf.add(measure(make,fs,f,static_cast<int>(fs*.75),count,true),ref);}
        }
        for(int active:{0,24}){Cascade c;for(int i=0;i<active;++i)c.enabled[i]=true;for(double x:{0.,-0.,1.,-2.,1e-310,1e200}){require(std::bit_cast<std::uint64_t>(c.tick(x))==std::bit_cast<std::uint64_t>(x),"identity bits");++identity;}}
        // Extreme coincident boosts: expected 720 dB, finite in double and float at unity input; overflow with large input.
        Cascade c;auto co=design({FilterShape::bell,1000.,30.,1.},fs)->coefficients;for(int i=0;i<24;++i){c.enabled[i]=true;c.coeff[i]=co;}
        double peak=0;for(int i=0;i<static_cast<int>(fs*2);++i){double y=c.tick(std::cos(2*pi*1000*i/fs));require(std::isfinite(y),"extreme double finite");if(i>fs)peak=std::max(peak,std::abs(y));}
        require(std::abs(db(peak)-720)<.01,"extreme gain expected");require(peak<std::numeric_limits<float>::max() && peak*1000>std::numeric_limits<float>::max(),"float range boundary");maxDouble=std::max(maxDouble,peak);++extreme;
    }
    auto show=[](const char* name,Errors e){std::cout<<name<<" n="<<e.n<<" mag_dB="<<e.mag<<" phase_deg="<<e.phase<<" deep_abs="<<e.deep<<'\n';};
    show("static_DFII",direct);show("static_TPT",svf);show("cascade_double",cd);show("cascade_float",cf);
    std::cout<<"identity_bit_checks="<<identity<<" extreme_24_boosts="<<extreme<<" max_double="<<maxDouble<<'\n';
    auto c=design({FilterShape::bell,1000.,18.,4.},48000)->coefficients;DirectSection d;SvfSection v;auto vc=*svfDesign({FilterShape::bell,1000.,18.,4.},48000);
    for(int i=0;i<1000;++i){d.tick(.3,c);v.tick(.3,vc);}for(double bad:{std::numeric_limits<double>::infinity(),std::numeric_limits<double>::quiet_NaN()}){require(d.tick(bad,c)==0&&v.tick(bad,vc)==0,"nonfinite input recovery");require(d.tick(.5,c)==DirectSection{}.tick(.5,c)&&v.tick(.5,vc)==SvfSection{}.tick(.5,vc),"state reset");}
    d.s1=1e-310;d.s2=1e-310;d.tick(0,c);require(d.s1==0&&d.s2==0,"direct subnormal flush");v.ic1=1e-310;v.ic2=1e-310;v.tick(0,vc);require(v.ic1==0&&v.ic2==0,"TPT subnormal flush");
    std::cout<<"nonfinite reset and subnormal-state fixtures passed\n";
    // Controlled transition: all methods share the same input and target trajectory.
    // Metrics are comparative, not perceptual thresholds. TPT per-sample is a provisional reference, not ground truth.
    std::ofstream csv(argc>1?argv[1]:"transition.csv");require(bool(csv),"csv open");csv<<"time_ms,input,abrupt,coef_ramp,physical_dfii,physical_tpt,crossfade,block16_tpt\n"<<std::setprecision(12);
    constexpr double fs=48000;constexpr int start=4800,N=14400,L=960;
    for(int fixture=0;fixture<4;++fixture){
        const BandSpec a=fixture==0?BandSpec{FilterShape::bell,180.,24.,12.}:fixture==1?BandSpec{FilterShape::bell,1000.,-24.,12.}:fixture==2?BandSpec{FilterShape::bell,1000.,18.,8.}:BandSpec{FilterShape::lowShelf,100.,24.,1.};
        const BandSpec b=fixture==0?BandSpec{FilterShape::bell,8000.,24.,12.}:fixture==1?BandSpec{FilterShape::bell,1000.,24.,12.}:fixture==2?BandSpec{FilterShape::bell,1000.,0.,8.}:BandSpec{FilterShape::lowShelf,9000.,-24.,1.};
        const auto ca=design(a,fs)->coefficients,cb=design(b,fs)->coefficients;
        DirectSection sa,sc,sp,oldPath,newPath;SvfSection st,sb;std::array<double,6> peak{},step{},prev{},diff{};int n=0;
        auto held=*svfDesign(a,fs);
        for(int i=0;i<N;++i){double x=.07*std::sin(2*pi*180*i/fs)+.07*std::sin(2*pi*1000*i/fs)+.07*std::sin(2*pi*8000*i/fs);double t=std::clamp((i-start)/double(L),0.,1.);auto p=interpolate(a,b,t);auto cp=design(p,fs);auto vp=svfDesign(p,fs);require(cp.has_value()&&vp.has_value(),"valid intermediate");auto cc=interpolateCoefficients(ca,cb,t);require(cc.stable(),"interpolated static stable");if((i-start)%16==0)held=*vp;
            // Crossfade both paths pre-running from start: optimistic warm-path comparison, not general implementation.
            double yo=oldPath.tick(x,ca),yn=newPath.tick(x,cb);
            std::array<double,6> y{sa.tick(x,i<start?ca:cb),sc.tick(x,cc),sp.tick(x,cp->coefficients),st.tick(x,*vp),std::lerp(yo,yn,t),sb.tick(x,held)};
            if(i>=start&&i<start+L+2400){++n;for(int j=0;j<6;++j){require(std::isfinite(y[j]),"finite transition");peak[j]=std::max(peak[j],std::abs(y[j]));step[j]=std::max(step[j],std::abs(y[j]-prev[j]));diff[j]+=(y[j]-y[3])*(y[j]-y[3]);}}
            if(fixture==0&&i>=start-240&&i<start+L+240) {csv<<(i-start)*1000./fs<<','<<x;for(auto z:y)csv<<','<<z;csv<<'\n';}prev=y;
        }
        std::cout<<"transition_fixture="<<fixture<<" (20ms)\n";const char* labels[]={"abrupt","coef_ramp","physical_DFII","physical_TPT","warm_crossfade","TPT_control16"};for(int j=0;j<6;++j)std::cout<<labels[j]<<" peak="<<peak[j]<<" max_step="<<step[j]<<" rms_vs_TPT="<<std::sqrt(diff[j]/n)<<'\n';
    }
    // Time-varying counterexample: two stable denominator matrices can be unstable when alternated.
    // Pick two actual valid EQ designs with opposite center frequencies; compute product eigenvalues.
    auto lo=design({FilterShape::bell,10.,30.,24.},48000)->coefficients,hi=design({FilterShape::bell,30000.,30.,24.},48000)->coefficients;
    // homogeneous TDF-II state transition A=[-a1,1;-a2,0]. Product trace=a1lo*a1hi-a2lo-a2hi; determinant=a2lo*a2hi.
    double tr=lo.a1*hi.a1-lo.a2-hi.a2,det=lo.a2*hi.a2;C root=std::sqrt(C(tr*tr-4*det,0));double rho=std::max(std::abs((tr+root)/2.),std::abs((tr-root)/2.));require(rho>1,"switched-stability counterexample");std::cout<<"stable_endpoints_alternating_two_sample_spectral_radius="<<rho<<'\n';
    // The TPT homogeneous state update is a Cayley transform of a dissipative
    // continuous-time matrix; its Euclidean norm cannot grow with zero input.
    // Compare with the actual unstable two-sample DFII transition.
    DirectSection switched;switched.s1=1.;SvfSection svSwitch;svSwitch.ic1=1.;
    auto vl=*svfDesign({FilterShape::bell,10.,30.,24.},48000), vh=*svfDesign({FilterShape::bell,30000.,30.,24.},48000);
    double maxNorm=1;for(int i=0;i<40;++i){switched.tick(0,i%2?hi:lo);svSwitch.tick(0,i%2?vh:vl);maxNorm=std::max(maxNorm,std::hypot(svSwitch.ic1,svSwitch.ic2));}
    std::cout<<"alternating_40_samples_DFII_state_norm="<<std::hypot(switched.s1,switched.s2)<<" TPT_max_norm="<<maxNorm<<'\n';require(maxNorm<=1+1e-12,"TPT homogeneous contractivity");
    std::mt19937_64 rng(1979);std::uniform_real_distribution<double> u(0.,1.);double worstNormRatio=0;
    for(int i=0;i<20000;++i){double rate=std::exp(std::lerp(std::log(8000.),std::log(384000.),u(rng)));BandSpec p{static_cast<FilterShape>(i%5),std::clamp(std::exp(std::lerp(std::log(10.),std::log(30000.),u(rng))),10.,30000.),std::lerp(-30.,30.,u(rng)),std::clamp(std::exp(std::lerp(std::log(.1),std::log(24.),u(rng))),.1,24.)};auto co=svfDesign(p,rate);require(co.has_value(),"random TPT design");SvfSection st;st.ic1=2*u(rng)-1;st.ic2=2*u(rng)-1;double before=std::hypot(st.ic1,st.ic2);st.tick(0,*co);double after=std::hypot(st.ic1,st.ic2);if(before>0)worstNormRatio=std::max(worstNormRatio,after/before);}
    require(worstNormRatio<=1+1e-12,"random homogeneous contractivity");std::cout<<"random_TPT_zero_input_checks=20000 max_norm_ratio="<<worstNormRatio<<'\n';
    // Modulation experiment with a 1 kHz sine and 5 Hz periodic log-frequency motion.
    // Use a persistent absolute sample clock; compare render partitioning.
    constexpr int samples=96000;auto render=[&](int interval,const std::vector<int>& blocks){std::vector<double> y(samples);SvfSection state;SvfCoefficients held;int n=0,block=0;while(n<samples){int end=std::min(samples,n+blocks[block++%blocks.size()]);for(;n<end;++n){if(n%interval==0){double f=1000*std::exp(std::log(2.)*std::sin(2*pi*5*n/fs));held=*svfDesign({FilterShape::bell,f,12.,4.},fs);}y[n]=state.tick(.1*std::sin(2*pi*1000*n/fs),held);}}return y;};
    auto ref=render(1,{257});for(int interval:{1,4,8,16,32,64}){auto a=render(interval,{64});auto b=render(interval,{1,7,31,257,1024});require(a==b,"block partition invariance for scheduled sample clock");double err=0,power=0;for(int i=48000;i<samples;++i){err+=std::pow(a[i]-ref[i],2);power+=ref[i]*ref[i];}std::cout<<"modulation_control_interval="<<interval<<" residual_dB_relative="<<(err>0?10*std::log10(err/power):-std::numeric_limits<double>::infinity())<<" block_invariant=yes\n";}
}
