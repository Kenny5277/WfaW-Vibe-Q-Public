#include "fixtures/phase4e/WeightedPrediction.h"
#include "HybridGain.h"
#include "ReplayGain.h"
#include "StereoCovarianceSpectrum.h"
#include <iostream>
#include <iomanip>
#include <memory>
#include <vector>
#include <stdexcept>
#include <fstream>
using namespace wfaw;using namespace wfaw::perceptual;
void check(bool b,const char* msg){if(!b)throw std::runtime_error(msg);}
using C=std::complex<double>;
struct Tone {double f;C l,r;};
std::vector<Bin> bins(const std::vector<Tone>& tones){std::vector<Bin> v;for(auto t:tones)v.push_back({t.f,{std::norm(t.l)*.5,std::norm(t.r)*.5,t.l*std::conj(t.r)*.5},1});return v;}
Powers replay(double fs,unsigned ch,const dsp::EqTargets& t,const std::vector<Tone>& tones,unsigned warm=1,unsigned measure=1){
    dsp::EqEngine eq;check(eq.prepare(fs,ch,t),"prepare EQ");ReplayMeter m;check(m.prepare(fs),"meter prepare");
    constexpr int block=512;double l[block],r[block],il[block],ir[block];double* ptr[]={l,r};
    std::vector<C> phase(tones.size(),1.),step;for(auto s:tones)step.push_back(std::polar(1.,2*std::numbers::pi_v<double>*s.f/fs));
    const auto w=std::size_t(fs*warm),end=std::size_t(fs*(warm+measure));
    for(std::size_t i=0;i<end;){auto n=std::min<std::size_t>(block,end-i);for(std::size_t k=0;k<n;++k){l[k]=r[k]=0;for(std::size_t j=0;j<tones.size();++j){l[k]+=(tones[j].l*phase[j]).real();r[k]+=(tones[j].r*phase[j]).real();phase[j]*=step[j];}il[k]=l[k];ir[k]=r[k];}
        check(eq.process(ptr,ch,n),"process");for(std::size_t k=0;k<n;++k){m.tick(il[k],l[k],0,i+k>=w);if(ch==2)m.tick(ir[k],r[k],1,i+k>=w);}i+=n;}
    check(m.valid,"finite replay");return m.p;
}
double ratio(double i,double o){return 10*std::log10(i/o);}

void productionPaths()
{
    using gain::ReplayGain;
    using routing::Placement;
    constexpr double rate = 48000;
    constexpr std::size_t fftSize = 32768;
    auto scalar = std::make_unique<gain::HybridGain<fftSize>>();
    check(scalar->prepare(rate), "production scalar prepare");
    Weight weight;
    check(weight.prepare(rate), "production weighting prepare");
    const auto coefficients = [](const dsp::BiquadCoefficients& c) { return std::array{c.b0,c.b1,c.b2,c.a1,c.a2}; };
    check(coefficients(weight.shelf) == std::array{1.53512485958697,-2.69169618940638,1.19839281085285,-1.69065929318241,.73248077421585}
       && coefficients(weight.hp) == std::array{1.,-2.,1.,-1.99004745483398,.99007225036621}, "published coefficient vectors");
    std::array<routing::Covariance,fftSize/2+1> covariance{};
    std::array<double,fftSize/2+1> power{};
    const auto put = [&](std::size_t bin, double amplitude) {
        const auto energy = amplitude * amplitude * .5;
        covariance[bin] = {energy,energy,{-energy,0}};
        power[bin] = 2 * energy;
    };
    put(64,.25);
    put(2048,.11);
    check(scalar->learn(power,.2), "two-tone scalar learning");
    ReplayGain replay;
    check(replay.configure(rate,2,8),"production replay prepare");
    for (std::size_t i = 0; i < 8 * rate; ++i) {
        const double t = 2 * std::numbers::pi * i / rate;
        const auto x = static_cast<float>(.25 * std::sin(93.75*t) + .11 * std::cos(3000*t));
        replay.feed({x,-x,8,i});
    }
    for (double db : {-12.,12.})
        for (double q : {1.,24.}) {
            const dsp::BandSpec bell{dsp::FilterShape::bell,93.75,db,q};
            const std::array spec{bell};
            check(scalar->setBands(spec), "production scalar set");
            scalar->setEnabled(true);
            const auto scalarReplay = replay.predict(spec);
            const auto sameRoute = replay.predictRouted(std::array{routing::RoutedBand{Placement::stereo,bell}});
            check(scalarReplay.status == ReplayGain::Status::ready && sameRoute.db == scalarReplay.db
               && std::abs(scalar->result().db-scalarReplay.db)<.01, "weighted scalar replay and spectral agreement");
            for (auto placement : {Placement::stereo,Placement::left,Placement::right,Placement::mid,Placement::side}) {
                const std::array routed{routing::RoutedBand{placement,bell}};
                const auto prediction = routing::predict<fftSize>(routed,covariance,scalar->binWeights(),rate);
                const auto actual = replay.predictRouted(routed);
                check(prediction && actual.status == ReplayGain::Status::ready
                   && std::abs(prediction->db-actual.db)<.01, "weighted routed replay and spectral agreement");
                if (placement == Placement::stereo)
                    check(std::abs(prediction->db-scalar->result().db)<1e-12, "weighted scalar and routed prediction agreement");
            }
        }
    power.fill(0);
    power[0] = .2;
    const auto held = scalar->result().db;
    check(!scalar->learn(power,.2) && scalar->result().db == held, "settled DC preserves scalar hold");
    power[0] = 0;
    power[7] = 1e-7; // raw level qualifies; K suppresses this sub-bass below the numerical floor
    check(!scalar->learn(power,.2), "weighted numerical floor");
    auto dcSpectrum = std::make_unique<gain::StereoCovarianceSpectrum<fftSize>>();
    check(dcSpectrum->configure(rate,2,9),"DC spectrum prepare");
    for (std::size_t i = 0; i < fftSize; ++i) dcSpectrum->feed({.9f,-.7f,9,i});
    check(dcSpectrum->valid() && dcSpectrum->isConstant() && dcSpectrum->powers()[1] > .5,
          "constant spectrum retains raw Hann leakage and marks it ineligible");
    for (std::size_t i = fftSize; i < 2 * fftSize; ++i)
        dcSpectrum->feed({.9f,i % 2 ? -.7f : -.6f,9,i});
    check(!dcSpectrum->isConstant(),"right-only modulation must qualify as varying input");
    check(replay.configure(8000,1,9),"DC replay prepare");
    for (std::size_t i = 0; i < 64000; ++i) replay.feed({.2f,0.f,9,i});
    const dsp::BandSpec dcBand{dsp::FilterShape::lowShelf,100,12,1};
    check(replay.predict(std::span(&dcBand,1)).status == ReplayGain::Status::silent, "settled DC replay guard");
    check(!replay.feed({std::numeric_limits<float>::infinity(),0.f,9,64000}) && !replay.ready(),
          "invalid input clears replay history");
    std::cout << "PASS production weighted scalar and five placements, bass cut/boost, Q 24, shared FFT and replay, DC and raw-history invalidation\n";
}
int main(){std::cout<<std::setprecision(10);Weight w;check(!w.prepare(0),"invalid rate");check(w.prepare(48000),"48k");check(w.shelf.b0==shelf48.b0&&w.hp.a2==hp48.a2,"exact standard coefficients");
    check(*w.power(0)==0,"DC rejected");check(std::abs(-.691+10*std::log10(*w.power(997)*.5)+3.01)<.002,"997 calibration");
    std::cout<<"997 Hz full-scale mono calibration LKFS="<<-.691+10*std::log10(*w.power(997)*.5)<<'\n';
    std::cout<<"weight_hz,db\n";for(double f:{20.,30.,50.,80.,100.,200.,500.,997.,1000.,2000.,3000.,5000.,10000.,20000.})std::cout<<f<<','<<10*std::log10(*w.power(f))<<'\n';
    unsigned n=0;double worst=0,wr=0;
    for(double fs:{8000.,44100.,48000.,96000.,192000.,384000.}){check(w.prepare(fs),"rate");for(unsigned ch:{1u,2u})for(unsigned p=0;p<5;++p){
        dsp::EqTargets t; t.bands[0]={true,true,{dsp::FilterShape::bell,100.,-12.,1.},routing::Placement(p)};
        t.bands[1]={true,true,{dsp::FilterShape::highShelf,1800.,5.,1.},routing::Placement((p+2)%5)};
        t.bands[2]={true,true,{dsp::FilterShape::bell,420.,3.,3.},routing::Placement((p+3)%5)};
        std::vector<Tone> tones{{30.,.22,{.16,.11}},{100.,.3,{-.1,.21}},{420.,.1,{.04,-.09}},{997.,.08,{.09,.03}},{3000.,.04,{-.02,.04}}};
        auto b=bins(tones);auto a=predict(t,b,w,ch);check(bool(a),"spectral");auto q=replay(fs,ch,t,tones);
        const double e=std::abs(ratio(a->kin,a->kout)-ratio(q.kin,q.kout));const double u=std::abs(ratio(a->in,a->out)-ratio(q.in,q.out));worst=std::max(worst,e);wr=std::max(wr,u);check(e<1e-5&&u<1e-5,"replay agreement");++n;
    }}std::cout<<"mixed routing replay cases="<<n<<" worst weighted dB="<<worst<<" worst raw dB="<<wr<<'\n';
    check(w.prepare(48000),"48k");dsp::EqTargets t;t.bands[0]={true,true,{dsp::FilterShape::bell,100.,-12.,1.},routing::Placement::stereo};
    // Derive tone power split to reproduce 5.6 dB raw correction exactly.
    const double g=std::pow(10.,-5.6/10.);auto h0=*dsp::EqEngine::targetMatrix(t,100,48000);double h=std::norm(h0.ll);
    std::cout<<"fixture,static_gain,raw_db,k_db,raw_after_k_dB,k_after_raw_dB\n";
    for(double f:{500.,1000.,3000.,8000.}){auto hn=*dsp::EqEngine::targetMatrix(t,f,48000);double hn2=std::norm(hn.ll);double bass=(hn2-g)/(hn2-h);check(bass>0&&bass<1,"mixture");
        std::vector<Tone> tones{{100.,std::sqrt(bass)*.3,std::sqrt(bass)*.3},{f,std::sqrt(1-bass)*.3,std::sqrt(1-bass)*.3}};
        for(double gain:{-12.,12.}){t.bands[0].spec.gainDb=gain;auto b=bins(tones);auto a=*predict(t,b,w,2);double raw=ratio(a.in,a.out),k=ratio(a.kin,a.kout);std::cout<<f<<','<<gain<<','<<raw<<','<<k<<','<<k-raw<<','<<raw-k<<'\n';auto q=replay(48000,2,t,tones,6,2);check(std::abs(ratio(q.kin,q.kout)-k)<1e-6,"8sec replay");}t.bands[0].spec.gainDb=-12.;}
    std::vector<Tone> single{{100.,.3,.3}};auto a=*predict(t,bins(single),w,2);check(std::abs(ratio(a.in,a.out)-ratio(a.kin,a.kout))<1e-10,"single tone invariant");
    check(!correction(0,0,1e-8)&&!correction(1,-1,1e-8)&&!correction(NAN,1,1e-8),"invalid/silent");check(correction(1,0,1e-8)->db==12&&correction(1,100,1e-8)->db==-12,"cap");
    check(!predict(t,std::vector<Bin>{{100,{1,1,{2,0}},1}},w,2),"invalid covariance");
    check(!predict(t,std::vector<Bin>{{NAN,{1,1,{}},1}},w,2),"invalid frequency");
    check(!weightedCorrection({1.,1.,0.,0.},1e-8),"DC or weighted silence holds");
    check(!weightedCorrection({1e-10,1e-10,1.,1.},1e-8),"raw gate holds");
    check(weightedCorrection({1.,.5,1.,.25},1e-8)->db>6.,"weighted ratio");
    productionPaths();
    std::cout<<"PASS\n";
}
