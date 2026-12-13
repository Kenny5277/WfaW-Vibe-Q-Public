#include "HybridGain.h"
#include "AutoGainInput.h"
#include "AutoGainStage.h"
#include "SpectrumAnalyzer.h"
#include <iostream>
#include <memory>
#include <limits>
#include <cstdlib>
using namespace wfaw;
void check(bool x,const char* m){if(!x){std::cerr<<m<<'\n';std::exit(1);}}
int main(){
 using M=gain::HybridGain<1024>;M m;check(m.prepare(48000),"prepare");
 std::array<double,M::bins> p{};p[10]=.01;
 dsp::BandSpec b{dsp::FilterShape::bell,468.75,6,1};check(m.setBands({&b,1}),"bands");m.setEnabled(true);check(m.waiting(),"waiting on activation");check(m.learn(p,.1),"learn");auto held=m.result();check(held.valid&&!m.waiting()&&std::abs(held.db+6)<1e-8,"first match");
 p.fill(0);p[200]=.01;for(int i=0;i<100;++i)m.learn(p,.1);check(m.result().db==held.db,"no riding");check(m.setBands({&b,1})&&m.result().db==held.db,"identical target");
 dsp::BandSpec z{dsp::FilterShape::bell,100,0,24};std::array<dsp::BandSpec,2> pair{z,b};check(m.setBands(pair)&&m.result().db==held.db,"unity edit must not rematch");
 check(m.match()&&std::abs(m.result().db)<.05,"explicit rematch");auto saved=m.result();check(m.restore(true,false,saved),"restore");check(!m.hasLearning()&&!m.waiting(),"restore holds");p.fill(0);p[10]=.01;m.learn(p,.1);check(m.result().db==saved.db,"learning after restore holds");
 check(!m.restore(true,false,{std::numeric_limits<double>::quiet_NaN(),true,false}),"bad saved");check(m.result().db==saved.db,"bad restore atomic");m.match();check(std::abs(m.result().db+6)<1e-8,"rematch after restore");
 b.gainDb=30;m.setBands({&b,1});check(m.result().db==-12&&m.result().limited,"negative cap");b.gainDb=-30;m.setBands({&b,1});check(m.result().db==12&&m.result().limited,"positive cap");
 p[0]=std::numeric_limits<double>::infinity();check(!m.learn(p,.1)&&!m.hasLearning()&&m.result().db==12,"bad learning holds");
 m.setBands({});check(m.result().valid&&m.result().db==0,"unity without learning");m.setEnabled(false);check(m.result().db==0&&!m.result().valid,"off");
 // Canonicalization: shelf Q and cut gain do not alter response; reorder too.
 b={dsp::FilterShape::lowShelf,1000,6,1};m.setBands({&b,1});m.setEnabled(true);p.fill(0);p[1]=.01;m.learn(p,.1);held=m.result();p.fill(0);p[200]=.01;for(int i=0;i<100;++i)m.learn(p,.1);b.q=24;m.setBands({&b,1});check(m.result().db==held.db,"shelf q no rematch");
 // Exact FFT match to existing analyzer using stereo anti-phase and DC/Nyquist.
 constexpr size_t N=1024;auto fft=std::make_unique<gain::AutoGainInputSpectrum<N>>();auto oracle=std::make_unique<analysis::SpectrumAnalyzer<N>>();check(fft->configure(48000,2,9),"configure");
 for(size_t i=0;i<N;++i){float l=float(.2+.3*std::sin(2*std::numbers::pi_v<double>*17*i/N)+.1*(i%2?1:-1));float r=-l;auto s=fft->feed({l,r,9,i});bool ready=oracle->feed({l,r,0,0,1,1,i,48000,2});check((s==decltype(fft)::element_type::Feed::ready)==ready,"frame cadence");}
 check(fft->valid(),"valid frame");double total=0;for(size_t i=0;i<=N/2;++i){check(std::abs(fft->powers()[i]-oracle->snapshot().rawPre[i])<1e-14,"FFT oracle");total+=(i==0||i==N/2?1:.5)*fft->powers()[i];}check(std::abs(total/1.5-(.04+.045+.01))<1e-8,"Hann power normalization");
 check(fft->feed({1,1,8,N})==decltype(fft)::element_type::Feed::ignored,"stale frame");check(fft->feed({1,1,9,N+2})==decltype(fft)::element_type::Feed::discontinuity&&!fft->valid(),"gap invalidates");
 gain::AutoGainInputRing<8> ring;float l[8]={1,2,3,4,5,6,7,8};const float* src[]={l};check(ring.push(src,1,8,2,true),"full ring");check(!ring.push(src,1,3,2,true),"overflow drop");std::array<gain::InputFrame,8> dst{};check(ring.pop(dst)==8&&dst[7].sample==7&&dst[7].r==0,"read order mono");check(ring.push(src,1,2,3,true)&&ring.pop(dst)==2&&dst[0].sample==11&&dst[0].generation==3,"gap generation");
 for(double fs:{8000.,44100.,48000.,96000.,192000.,384000.}){gain::AutoGainStage a;gain::OutputGain manual;check(a.prepare(fs)&&manual.prepare(fs),"stage prepare");check(a.nextScale()*manual.nextScale()==1,"exact unity");check(a.setTarget(-12)&&manual.setTarget(6),"independent targets");unsigned n=unsigned(std::round(fs*.02));for(unsigned i=0;i<n;++i){auto s=a.nextScale()*manual.nextScale();check(std::isfinite(s),"finite scale");}check(a.settled()&&manual.settled()&&std::abs(a.nextScale()*manual.nextScale()-std::pow(10.,-6./20))<1e-14,"combined endpoint");check(!a.setTarget(13)&&a.targetDb()==-12,"invalid target");a.setTarget(0);for(unsigned i=0;i<n;++i)a.nextScale();check(a.nextScale()==1,"auto off exact unity");}
 std::cout<<"Production core behavior, FFT, capture gap, restore and independent trim tests passed\n";
}
