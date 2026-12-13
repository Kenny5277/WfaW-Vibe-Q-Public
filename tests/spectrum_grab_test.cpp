#include "SpectrumGrab.h"
#include "SpectrumAnalyzer.h"
#include <iostream>
#include <cstdlib>
#include <random>
#include <numbers>
using namespace wfaw::analysis;
namespace g=wfaw::analysis::grab;
void check(bool v,const char* why){if(!v){std::cerr<<"FAIL: "<<why<<'\n';std::exit(1);}}
int main(){
 constexpr std::size_t N=8192;unsigned count=0;double worst=0;
 for(double fs:{44100.,48000.,96000.,192000.})for(double bin:{8.,35.27,123.5,421.19,711.45,1000.})for(double amp:{.1,.5}){
  SpectrumAnalyzer<> a;const double hz=bin*fs/N;for(std::size_t i=0;i<N;++i){const float x=float(amp*std::sin(2*std::numbers::pi*bin*i/N));a.feed({x,-x,x,-x,1,1,i,fs,2});}
  const auto& spec=a.snapshot();check(spec.valid,"valid FFT");auto peaks=g::find(spec.post,fs);check(peaks.count>0,"tone found");const auto p=peaks.items[0];const double err=std::abs(p.hz-hz)/(fs/N);worst=std::max(worst,err);check(err<.055,"sub-bin estimate");check(std::abs(p.dbfs-20*std::log10(amp))<.4,"peak level");++count;
 }
 std::cout<<count<<" tone cases; worst frequency error "<<worst<<" bins\n";
 {SpectrumAnalyzer<> a;for(std::size_t i=0;i<N;++i){float x=float(.2*std::sin(2*std::numbers::pi*64.2*i/N)+.4*std::sin(2*std::numbers::pi*511.4*i/N));a.feed({x,x,x,x,1,1,i,48000.,2});}auto p=g::find(a.snapshot().post,48000);check(p.count>=2,"two tones");check(std::abs(p.items[0].hz-511.4*48000/N)<1,"strong tone ranks first");bool lower=false;for(std::size_t j=0;j<p.count;++j)lower|=std::abs(p.items[j].hz-64.2*48000/N)<1;check(lower,"second tone found");}
 std::array<double,4097> p{};check(g::find(p,48000).count==0,"silence");p.fill(.00001);check(g::find(p,48000).count==0,"flat spectrum");p[100]=.000011;check(g::find(p,48000).count==0,"weak local peak");p[100]=.1;p[99]=.01;p[101]=.01;auto peaks=g::find(p,48000);check(peaks.count==1,"strong synthetic peak");p[97]=std::numeric_limits<double>::quiet_NaN();check(g::find(p,48000).count==0,"reject invalid shoulder");p[97]=.00001;check(g::find(p,0).count==0,"invalid rate");check(g::find({},48000).count==0,"empty input");
 p.fill(1e-8);for(std::size_t j=10;j<4000;j+=30)p[j]=.02;auto many=g::find(p,48000);check(many.count==32,"bounded capacity");for(std::size_t i=1;i<many.count;++i)check(!g::stronger(many.items[i],many.items[i-1]),"rank order");
 g::Plot plot{30,40,800,400};auto peak=peaks.items[0];auto pos=g::position(plot,peak);check(pos.has_value(),"geometry");check(g::nearest(peaks,plot,*pos).has_value(),"hit peak");check(!g::nearest(peaks,plot,{pos->x,pos->y+20}),"hit distance");check(!g::nearest(peaks,plot,{0,0}),"outside plot");check(!g::position({0,0,0,1},peak),"invalid plot");
 g::Gesture gest;check(gest.begin(peak,plot,*pos),"begin");check(!gest.move({pos->x+100,pos->y+2}),"threshold");check(!gest.commit(),"click no edit");check(gest.begin(peak,plot,*pos),"begin second");check(gest.move({pos->x+100,pos->y+40}),"drag");auto preview=gest.preview();check(preview&&preview->hz==peak.hz&&preview->gainDb==-6&&preview->q==4,"independent gain mapping and frequency lock");gest.move({pos->x,pos->y+80},true);check(std::abs(gest.preview()->gainDb+6.6)<1e-12,"fine incremental motion");gest.move({pos->x,pos->y-10000});check(gest.preview()->gainDb==30,"clamp gain");auto commit=gest.commit();check(commit&&commit->gainDb==30&&!gest.isActive()&&!gest.commit(),"exactly one commit");gest.begin(peak,plot,*pos);gest.move({pos->x,pos->y+100});gest.cancel();check(!gest.preview()&&!gest.commit(),"cancel");
 std::cout<<"PASS: two-tone, silence, flat/weak/invalid spectra, bounded ranking, hit geometry, threshold, gain mapping, Shift, clamping, single commit and cancellation\n";
}
