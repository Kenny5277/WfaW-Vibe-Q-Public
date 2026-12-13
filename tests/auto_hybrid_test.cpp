#include "HybridGain.h"
#include "EqEngine.h"
#include "SpectrumAnalyzer.h"
#include <iostream>
#include <vector>
#include <cstdlib>
#include <iomanip>
#include <memory>
using namespace wfaw;
using Model=gain::HybridGain<>;
void check(bool b,const char* why){if(!b){std::cerr<<why<<'\n';std::exit(1);}}
struct Experiment {
 static constexpr size_t N=32768;double fs; std::unique_ptr<analysis::SpectrumAnalyzer<N>> fft=std::make_unique<analysis::SpectrumAnalyzer<N>>(); std::unique_ptr<Model> model=std::make_unique<Model>(); dsp::EqEngine eq; dsp::EqTargets targets{};uint64_t sample=0;
 Experiment(double rate,dsp::BandSpec b):fs(rate){targets.bands[0]={true,true,b};check(eq.prepare(fs,2,targets),"eq prepare");check(model->prepare(fs),"model prepare");check(model->setBands({&b,1}),"set bands");model->setEnabled(true);}
 double run(double f,double seconds){double a=0,b=0;uint64_t n=uint64_t(seconds*fs);for(uint64_t j=0;j<n;++j){double x=.2*std::sin(2*std::numbers::pi_v<double>*f*sample/fs),y=.15*std::cos(2*std::numbers::pi_v<double>*f*sample/fs);double p=x,q=y;double* ptr[]={&p,&q};eq.process(ptr,2,1);if(fft->feed({float(x),float(y),float(p),float(q),1,1,sample,fs,2})) model->learn(fft->snapshot().rawPre,8192/fs);if(j>n/2){a+=x*x+y*y;b+=p*p+q*q;}++sample;}return 10*std::log10(a/b);}
};
int main(){std::cout<<std::fixed<<std::setprecision(5);double worst=0;for(double fs:{44100.,48000.,96000.,192000.})for(double f:{100.,1000.,8000.})for(double boost:{-6.,6.,12.}){
 Experiment e(fs,{dsp::FilterShape::bell,f,boost,2});auto measured=e.run(f,1.6);check(e.model->match(),"match");auto pred=e.model->result().db;auto err=std::abs(pred-measured);worst=std::max(worst,err);std::cout<<fs<<','<<f<<','<<boost<<','<<pred<<','<<measured<<','<<err<<'\n';check(err<.3,"prediction tolerance");}
 Experiment e(48000,{dsp::FilterShape::bell,100,12,2});e.run(100,2);check(e.model->match(),"bass match");auto held=e.model->result().db;auto measured=e.run(8000,12);check(e.model->result().db==held,"music-only changed held gain");check(e.model->match(),"treble match");auto matched=e.model->result().db;check(std::abs(matched-measured)<.1,"treble rematch");
 e.model->setFrozen(true);dsp::BandSpec b{dsp::FilterShape::bell,8000,-6,2};check(e.model->setBands({&b,1}),"set frozen band");check(e.model->result().db==matched,"freeze changed");e.model->setFrozen(false);check(e.model->result().db>4,"unfreeze recalc");auto correction=e.model->result().db;std::array<double,Model::bins> silent{};check(!e.model->learn(silent,.05),"silence accepted");check(e.model->result().db==correction,"silence changed correction");check(!e.model->match(),"match on silence");e.model->setEnabled(false);check(e.model->result().db==0,"disable unity");check(e.model->setBands({}),"empty bands");e.model->setEnabled(true);check(e.model->result().valid&&e.model->result().db==0,"empty exact unity");
 // Pure DC / Nyquist weighting: compare against direct mean-square formula.
 auto m=std::make_unique<Model>();check(m->prepare(48000),"prepare");std::array<double,Model::bins> raw{};raw[0]=1;raw[100]=2;raw.back()=1;check(m->learn(raw,.05),"learn");b={dsp::FilterShape::lowShelf,1000,6,1};m->setBands({&b,1});m->setEnabled(true);auto c=dsp::design(b,48000)->coefficients;
 perceptual::Weight weighting;check(weighting.prepare(48000),"endpoint weight design");
 double input=0,expected=0;for(auto k:{0,100,16384}){const auto hz=k*48000./32768;const auto power=*weighting.power(hz);input+=power;expected+=power*std::norm(*dsp::response(c,hz,48000));}
 check(std::abs(m->result().db-10*std::log10(input/expected))<1e-10,"endpoint weights");
 std::cout<<"Worst tone prediction error dB: "<<worst<<"\nBass held dB: "<<held<<"; after treble rematch: "<<matched<<"; actual treble correction: "<<measured<<"\nAll hybrid tests passed\n";
}
