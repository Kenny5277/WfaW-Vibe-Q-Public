#include "GraphWorkspace.h"
#include "MusicalPitch.h"
#include <iostream>
#include <random>
#include <cstdlib>
#include <string>
using namespace wfaw;
using namespace wfaw::ui::graph;
void check(bool v,const char* s){if(!v){std::cerr<<"FAIL: "<<s<<'\n';std::exit(1);}}
int main(){
    auto a=ui::nearestPitch(440.0);check(a&&a->midiNote==69&&a->octave==4&&a->cents==0&&std::string(a->name)=="A","A4 reference");
    auto b4=ui::nearestPitch(493.883301256);check(b4&&b4->midiNote==71&&b4->octave==4&&b4->cents==0,"B4 reference");
    auto fiveHundred=ui::nearestPitch(500.0);check(fiveHundred&&fiveHundred->midiNote==71&&fiveHundred->cents==21,"500 Hz pitch readout");
    auto sharp=ui::nearestPitch(440.0*std::pow(2.0,21.0/1200.0));check(sharp&&sharp->cents==21,"positive cents");
    auto flat=ui::nearestPitch(440.0*std::pow(2.0,-35.0/1200.0));check(flat&&flat->cents==-35,"negative cents");
    check(!ui::nearestPitch(0)&&!ui::nearestPitch(-20),"invalid pitch");
    Rect r{48,20,900,450}; std::size_t geometry=0, responses=0;
    for (const auto range : ui::gainRanges)
    {
        const auto edge = ui::gainLimit(range);
        const auto ticks = ui::gainTicks(range);
        check(ticks.front() == -edge && ticks[3] == 0 && ticks.back() == edge, "gain axis extent");
        for (std::size_t i = 0; i < ticks.size(); ++i)
        {
            check(std::abs(ui::yNormalized(ticks[i], range) - (1.0 - i / 6.0)) < 1e-12, "uniform gain grid");
            const Point at{r.x + r.w * 0.4, r.y + r.h * ui::yNormalized(ticks[i], range)};
            const auto bell = newBell(r, at, range);
            check(bell && std::abs(bell->gainDb - ticks[i]) < 1e-12, "range-aware node creation");
            const auto position = nodePosition(r, *bell, range);
            const auto pinned = std::clamp(at.y, r.y + offScaleInset, r.bottom() - offScaleInset);
            check(position && std::hypot(at.x - position->x, pinned - position->y) < 1e-10, "range-aware position");
        }
        const dsp::BandSpec flat{dsp::FilterShape::bell, 1000, 0, 1};
        check(dragBy(r, flat, {0, -r.h * 2}, false, range)->gainDb == 30
              && dragBy(r, flat, {0, r.h * 2}, false, range)->gainDb == -30, "physical gain drag limits");
        check(std::abs(dragBy(r, flat, {0, -r.h * .25}, true, range)->gainDb - .05 * edge) < 1e-12,
              "fine drag follows the displayed gain scale");
        if (range != ui::fullGainRange)
            for (const auto direction : {-1, 1})
            {
                auto offScale = flat;
                offScale.gainDb = direction * (edge + 1);
                const auto marker = nodePosition(r, offScale, range);
                const auto boundary = direction > 0 ? r.y : r.bottom();
                check(marker && marker->y == boundary + direction * offScaleInset
                      && ui::offScaleDirection(offScale.gainDb, range) == direction, "off-scale marker");
                const auto moved = dragBy(r, offScale, {30, direction * 100.0}, false, range);
                const double travelToBoundary = r.h / 60.0;
                const auto expected = direction * (edge - (100.0 - travelToBoundary) * 2.0 * edge / r.h);
                check(moved && std::abs(moved->gainDb - expected) < 1e-12 && moved->frequencyHz > offScale.frequencyHz,
                      "off-scale drag starts from the stored gain");
                check(ui::constrainGainDrag(direction * 100.0, offScale.gainDb)
                          == direction * (30 - edge - 1), "off-scale outward drag stops at actual bound");
                const auto first = ui::constrainGainDrag(-2.0 * direction, offScale.gainDb);
                const auto entered = offScale.gainDb + first;
                auto justInside = offScale;
                justInside.gainDb = direction * (edge - 1e-6);
                check(first == -2.0 * direction && ui::offScaleDirection(entered, range) == 0
                      && nodePosition(r, justInside, range)->y == marker->y
                      && ui::constrainGainDrag(100.0 * direction, entered) == direction * (31 - edge),
                      "re-entry is visually continuous and retains the physical bound");
                const auto grouped = ui::constrainGainDrag(
                    ui::constrainGainDrag(100.0 * direction, offScale.gainDb), 0);
                check(grouped == direction * (30 - edge - 1), "mixed group common delta");
            }
    }
    for(int i=0;i<=100;++i)for(int j=0;j<=100;++j){Point p{r.x+r.w*i/100.,r.y+r.h*j/100.};auto b=newBell(r,p);check(bool(b),"create");auto q=nodePosition(r,*b);check(q&&std::hypot(p.x-q->x,std::clamp(p.y,r.y+offScaleInset,r.bottom()-offScaleInset)-q->y)<1e-8,"coordinate round trip with handle inset");++geometry;}
    check(!newBell(r,{0,0}),"outside graph");check(!dragBy({},dsp::BandSpec{}, {1,1},false),"degenerate plot");
    for(int i=0;i<=30;++i)for(int j=0;j<=30;++j){Point p{r.x+r.w*i/30.,r.y+r.h*j/30.};auto a=placePanel(r,p,{270,170});check(a&&a->x>=r.x&&a->y>=r.y&&a->right()<=r.right()&&a->bottom()<=r.bottom()&&!contains(*a,p),"panel stays inside and avoids node");++geometry;}
    check(!placePanel(r,{100,100},{1000,1000}),"oversized panel fallback");
    auto b=*newBell(r,{500,200});auto normal=*dragBy(r,b,{50,40},false);auto fine=*dragBy(r,b,{50,40},true);check(std::abs((normal.gainDb-b.gainDb)*.1-(fine.gainDb-b.gainDb))<1e-9,"fine gain");check(std::abs(std::log(normal.frequencyHz/b.frequencyHz)*.1-std::log(fine.frequencyHz/b.frequencyHz))<1e-9,"fine frequency");
    auto clipped=*dragBy(r,b,{1e8,-1e8},false);check(std::abs(clipped.frequencyHz-30000)<1e-8&&clipped.gainDb==30,"drag limits");
    b.shape=dsp::FilterShape::highCut;check(dragBy(r,b,{0,20},false)->gainDb==b.gainDb&&!wheelQ(b,1,false),"cut fixed gain and Q");b.shape=dsp::FilterShape::bell;check(wheelQ(b,1,false)>b.q&&wheelQ(b,-1,false)<b.q,"wheel Q direction");check(*wheelQ(b,10000,false)<=24&&*wheelQ(b,-10000,false)>=.1,"wheel limits");
    std::mt19937 rng(19026);std::uniform_real_distribution<double> u(0,1);double maxError=0.;
    for(double fs:{8000.,44100.,48000.,96000.,192000.,384000.})for(int trial=0;trial<20;++trial){dsp::EqTargets t;for(std::size_t i=0;i<t.bands.size();++i){auto& v=t.bands[i];v.present=trial!=0&&(trial==19||u(rng)>.25);v.enabled=trial==19||u(rng)>.2;v.spec={static_cast<dsp::FilterShape>(i%5),10*std::pow(3000.,u(rng)),60*u(rng)-30,.1*std::pow(240.,u(rng))};v.spec.frequencyHz=std::clamp(v.spec.frequencyHz,10.,30000.);}
        t.bypass=trial==1;auto c=makeCurves(t,fs);check(bool(c),"valid curves");check(c->points[0].hz==10&&c->points[c->count-1].hz==std::min(30000.,fs*.5),"domain");
        for(std::size_t i=0;i<c->count;++i){auto& p=c->points[i];check(std::isfinite(p.totalDb),"finite");if(i)check(p.hz>c->points[i-1].hz,"ordered unique");if(trial==0||t.bypass)check(p.totalDb==0.,"unity empty/bypass");
            // Compare visible range, plus deep attenuation up to -100 dB. Extreme
            // endpoint cancellation in direct-form coefficients is immaterial to plot.
            if(i%9==0||i==c->count-1){auto ref=dsp::EqEngine::targetResponse(t,p.hz,fs);check(bool(ref),"reference");double d=ui::magnitudeDb(*ref);double err=std::abs(std::clamp(d,-100.,100.)-std::clamp(p.totalDb,-100.,100.));maxError=std::max(maxError,err);check(err<.002,"combined response agreement");++responses;}}
        for(std::size_t i=0;i<t.bands.size();++i)if(t.bands[i].present){auto f=std::min(t.bands[i].spec.frequencyHz,.49*fs);auto it=std::find_if(c->points.begin(),c->points.begin()+c->count,[&](auto& p){return p.hz==f;});check(it!=c->points.begin()+c->count,"exact center included");dsp::EqTargets solo;solo.bands[i]=t.bands[i];solo.bands[i].enabled=true;auto ref=dsp::EqEngine::targetResponse(solo,f,fs);check(bool(ref)&&std::abs(it->bandDb[i]-ui::magnitudeDb(*ref))<.002,"individual center");++responses;}
    }
    const auto [small, smallCount] = frequencyGrid(682);
    const auto [large, largeCount] = frequencyGrid(1282);
    check(smallCount < largeCount && largeCount <= large.size(), "adaptive grid density");
    const auto has = [](const auto& lines, std::size_t count, int hz, GridLevel level) {
        return std::any_of(lines.begin(), lines.begin() + count, [&](const auto& line) {
            return line.hz == hz && line.level == level;
        });
    };
    check(has(small,smallCount,100,GridLevel::major) && has(small,smallCount,500,GridLevel::secondary)
          && !has(small,smallCount,900,GridLevel::minor) && has(large,largeCount,900,GridLevel::minor),
          "frequency subdivisions and visibility");
    dsp::EqTargets routed;
    routed.bands[0]={true,true,{dsp::FilterShape::bell,1000,6,1},routing::Placement::left};
    routed.bands[1]={true,true,{dsp::FilterShape::bell,1000,-8,2},routing::Placement::mid};
    const auto display=makeCurves(routed,48000);
    check(bool(display),"mixed graph");
    const auto center=std::find_if(display->points.begin(),display->points.begin()+display->count,
        [](const auto& p){return p.hz==1000.;});
    const auto matrix=dsp::EqEngine::targetMatrix(routed,1000,48000);
    const auto expected=routing::responseViews(*matrix);
    check(center!=display->points.begin()+display->count&&std::abs(center->totalDb-expected->allDb)<1e-10
          &&std::abs(center->views.leftDb-expected->leftDb)<1e-10&&std::abs(center->views.sideDb-expected->sideDb)<1e-10,
          "mixed graph uses ordered complex response");
    dsp::EqTargets invalid;invalid.bands[0].spec.q=0.;check(!makeCurves(invalid,48000)&&!makeCurves({},0),"invalid inputs");
    std::cout<<"PASS: "<<geometry<<" geometry cases; "<<responses<<" response comparisons; maximum clipped comparison error "<<maxError<<" dB; gesture, bounds, bypass, empty and invalid-input checks.\n";
}
