#include "StereoRouting.h"
#include "EqEngine.h"
#include <iostream>
#include <stdexcept>
#include <array>
#include <vector>
#include <random>
#include <limits>
using namespace wfaw;
using namespace wfaw::routing;
void check(bool b,const char* s){if(!b)throw std::runtime_error(s);}
using C=Complex;
struct Spec {Placement route;dsp::BandSpec band;};
// Test-only settled static cascade, reusing actual Phase 3.4B TPT Path.
struct Cascade {
    std::vector<dsp::engine_detail::Path> paths;
    std::vector<Spec> specs;
    explicit Cascade(const std::vector<Spec>& s,double fs):paths(s.size()),specs(s){dsp::EngineStats stats;for(size_t i=0;i<s.size();++i)paths[i].init(true,s[i].band,fs,stats);}
    Pair tick(Pair x){for(size_t i=0;i<paths.size();++i){bool bad=false; x=process(specs[i].route,x,[&](double v,unsigned ch){return paths[i].tick(v,ch,bad);});check(!bad,"TPT failure");}return x;}
};
Matrix oracle(const std::vector<Spec>& s,double f,double fs){Matrix h;for(const auto& b:s){auto d=dsp::design(b.band,fs);check(bool(d),"design");auto v=dsp::response(d->coefficients,f,fs);check(bool(v),"response");h=multiply(*matrix(b.route,*v),h);}return h;}
double toneCase(const std::vector<Spec>& specs,double fs,double f){
    auto h=oracle(specs,f,fs);double worst=0.;const unsigned N=static_cast<unsigned>(fs), warm=N; // coherent integer-Hz tones
    for(int input=0;input<2;++input){Cascade c(specs,fs);C l{},r{};for(unsigned i=0;i<N+warm;++i){double a=2*std::numbers::pi_v<double>*f*i/fs;double x=std::cos(a);auto y=c.tick({input==0?x:0.,input==1?x:0.});if(i>=warm){auto w=std::polar(2./N,-a);l+=y.l*w;r+=y.r*w;}}
      worst=std::max({worst,std::abs(l-(input==0?h.ll:h.lr)),std::abs(r-(input==0?h.rl:h.rr))});}
    return worst;
}
int main(){try{
    const std::array modes{Placement::stereo,Placement::left,Placement::right,Placement::mid,Placement::side};
    for(auto p:modes){for(Pair x: {Pair{.25,-.6},Pair{-0.,0.},Pair{1e-300,-1e-300}}){auto y=process(p,x,[](double v,unsigned){return v;});check(y.l==x.l&&y.r==x.r&&std::signbit(y.l)==std::signbit(x.l)&&std::signbit(y.r)==std::signbit(x.r),"exact identity");}}
    auto m=process(Placement::mid,{.4,-.4},[](double v,unsigned){return 3*v;});check(m.l==.4&&m.r==-.4,"mid anti-phase isolation");
    auto s=process(Placement::side,{.4,.4},[](double v,unsigned){return 3*v;});check(s.l==.4&&s.r==.4,"side correlated isolation");
    check(monoActive(Placement::stereo)&&monoActive(Placement::mid)&&!monoActive(Placement::left)&&!monoActive(Placement::right)&&!monoActive(Placement::side),"mono policy");
    check(!matrix(static_cast<Placement>(8),1.),"invalid route");
    auto L=*matrix(Placement::left,2.), M=*matrix(Placement::mid,2.);auto lm=multiply(M,L),ml=multiply(L,M);check(std::abs(lm.lr-ml.lr)>.49,"mixed order matters");
    // Complex input vectors, independent direct outer-product power oracle.
    std::mt19937_64 rng(20261128);std::uniform_real_distribution<double> rand(-2,2);double pe=0.;
    for(unsigned i=0;i<1000;++i){C x(rand(rng),rand(rng)),y(rand(rng),rand(rng));Matrix h;for(unsigned j=0;j<5;++j)h=multiply(*matrix(modes[(i+j)%5],{rand(rng),rand(rng)}),h);
        Covariance cov{std::norm(x),std::norm(y),x*std::conj(y)};auto p=outputPower(h,cov);check(bool(p),"valid covariance");double ref=std::norm(h.ll*x+h.lr*y)+std::norm(h.rl*x+h.rr*y);pe=std::max(pe,std::abs(*p-ref)/std::max(1.,ref));}
    check(pe<1e-11,"covariance prediction");check(!outputPower(Matrix{},Covariance{1.,1.,{2.,0.}}),"invalid covariance");
    auto side=*matrix(Placement::side,2.);check(std::abs(*outputPower(side,{1,1,{1,0}})-2)<1e-12,"correlated side energy");check(std::abs(*outputPower(side,{1,1,{-1,0}})-8)<1e-12,"anti-phase side energy");
    double worst=0.;unsigned cases=0;
    for(double fs:{44100.,48000.,96000.})for(auto mode:modes)for(unsigned shape=0;shape<5;++shape){dsp::BandSpec b{static_cast<dsp::FilterShape>(shape),1000.,9.,2.};for(double f:{250.,1000.,4000.}){worst=std::max(worst,toneCase({{mode,b}},fs,f));++cases;}}
    for(double fs:{48000.,96000.})for(bool reverse:{false,true}){std::vector<Spec> v{{Placement::left,{dsp::FilterShape::bell,1000,9,1}},{Placement::mid,{dsp::FilterShape::bell,1000,-8,2}},{Placement::side,{dsp::FilterShape::lowCut,400,0,1}},{Placement::right,{dsp::FilterShape::highShelf,3000,6,1}}};if(reverse)std::reverse(v.begin(),v.end());for(double f:{250.,1000.,4000.}){worst=std::max(worst,toneCase(v,fs,f));++cases;}}
    check(worst<2e-6,"matrix vs TPT tone response");
    std::cout<<"Static TPT matrix cases: "<<cases<<" (both independent input columns)\nMax absolute complex coefficient error: "<<worst<<"\n1000 covariance trials, max relative/absolute normalized error: "<<pe<<"\nPASS identity, isolation, mono policy, mixed order, covariance, invalid input guards\n";
}catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}}
