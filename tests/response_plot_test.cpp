#include "ResponsePlot.h"
#include <iostream>
#include <stdexcept>
using namespace wfaw;
void check(bool b,const char* msg){if(!b)throw std::runtime_error(msg);}
int main(){try{
    std::size_t cases=0,points=0;
    for(double fs:{8000.,44100.,48000.,88200.,96000.,176400.,192000.,384000.}){
        dsp::EqTargets t;auto empty=ui::makePlot(t,fs,0);check(bool(empty),"empty plot");
        for(std::size_t i=0;i<empty->count;++i)check(empty->points[i].combinedDb==0.,"empty not flat");
        for(unsigned shape=0;shape<5;++shape)for(double hz:{10.,137.,1000.,17000.,30000.})for(double gain:{-30.,0.,30.})for(double q:{.1,1.,24.}){
            t={};t.bands[23]={true,true,{static_cast<dsp::FilterShape>(shape),hz,gain,q}};
            for(bool bypass:{false,true}){
                t.bypass=bypass;auto p=ui::makePlot(t,fs,23);check(bool(p),"plot absent");
                check(p->count<=p->points.size()&&p->points[0].hz==10.,"grid bounds");
                check(p->points[p->count-1].hz==std::min(30000.,fs*.5),"end point");
                bool center=false;
                auto design=dsp::design(t.bands[23].spec,fs);check(bool(design),"design failed");
                for(std::size_t i=0;i<p->count;++i){auto x=p->points[i];
                    check(std::isfinite(x.combinedDb)&&std::isfinite(x.selectedDb),"nonfinite");
                    if(i)check(p->points[i-1].hz<x.hz,"unordered grid");
                    check(x.hz<=fs*.5,"above Nyquist");
                    check(bypass?x.combinedDb==0.:x.combinedDb==x.selectedDb,"bypass/solo mismatch");
                    if(x.hz==p->selectedEffectiveHz){center=true;
                        const auto expected=shape==0?gain:shape<=2?gain*.5:-3.010299956639812;
                        check(std::abs(x.selectedDb-expected)<1e-6,"center gain");}
                    auto ref=dsp::response(design->coefficients,x.hz,fs);check(bool(ref),"reference");
                    if(std::abs(*ref)>1e-3)check(std::abs(x.selectedDb-ui::magnitudeDb(*ref))<.0001,"reference error");
                    ++points;
                }check(center,"missing exact center");++cases;
            }
        }
        t={};for(std::size_t i=0;i<24;++i)t.bands[i]={true,true,{dsp::FilterShape::bell,1000.,30.,24.}};
        auto p=ui::makePlot(t,fs,23);check(bool(p),"extreme cascade");
        for(std::size_t i=0;i<p->count;++i)if(p->points[i].hz==1000.)check(std::abs(p->points[i].combinedDb-720.)<1e-7,"cascade gain");
        t.bands[23].enabled=false;p=ui::makePlot(t,fs,23);check(bool(p)&&!p->selectedEnabled,"disabled band");
        for(std::size_t i=0;i<p->count;++i)if(p->points[i].hz==1000.)check(std::abs(p->points[i].combinedDb-690.)<1e-7&&std::abs(p->points[i].selectedDb-30.)<1e-7,"disabled preview");
        t.bands[23].present=false;p=ui::makePlot(t,fs,23);check(bool(p)&&!p->selectedPresent,"absent band");
    }
    for(int i=0;i<=10000;++i){double x=i/10000.;check(std::abs(ui::xNormalized(ui::frequencyAt(x))-x)<1e-14,"axis round trip");}
    check(ui::yNormalized(720)==0&&ui::yNormalized(-720)==1&&ui::yNormalized(0)==.5,"display clamp");
    dsp::EqTargets t;check(!ui::makePlot(t,0,0)&&!ui::makePlot(t,48000,24),"invalid argument accepted");
    t.bands[0].spec.q=0;check(!ui::makePlot(t,48000,0),"invalid parameter accepted");
    std::cout<<"PASS: "<<cases<<" single-band plots, "<<points<<" sampled points; 8 rates, cascade, bypass, disabled/absent, axis and invalid input checks\n";
}catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}}
