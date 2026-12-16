#include "TapePerformanceFixtures.h"
#include <chrono>
#include <cstring>
#include <fstream>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <vector>
#include <string>
#if defined(_M_X64) || defined(__SSE2__)
#include <xmmintrin.h>
#endif

// Only these two core files differ from A. All transitive dependencies
// have already been included, and are pinned by the protected inventory.
#define saturation frozenA
#include "../ci/references/7D.5/src/core/SaturationBank.h"
#undef saturation

namespace {
using namespace wfaw;
using namespace saturation;
using routing::Placement;
static_assert(latency == 138 && modelCount == 11 && unsigned(Model::tape9)==8);
void require(bool ok, int line)
{
    if (!ok) throw std::runtime_error("engine check failed at line " + std::to_string(line));
}
#define CHECK(x) require((x), __LINE__)

frozenA::Settings original(const Settings& s)
{
    frozenA::Settings a;
    a.level=s.level;
    a.compensation=s.compensation;
    a.neutral=s.neutral;
    a.masterMix=s.masterMix;
    for (unsigned i=0;i<regionCount;++i)
    {
        const auto& r=s.regions[i];
        a.regions[i]={r.frequency,r.q,r.driveDb,r.mix,frozenA::Model(unsigned(r.model)),
                      r.placement,r.enabled,r.tapeOptions};
    }
    CHECK(a.valid());
    return a;
}

void curves()
{
    // Independent piecewise trapezoids in normalized interval coordinates.
    for (auto limits : {std::pair{-1.,1.},std::pair{0.,1.},std::pair{-.35,1.},std::pair{-1.,.7}})
    {
        auto [lo,hi]=limits;
        const double points[]{-600.,-1.,-.35,-1e-20,0.,1e-20,.7,1.,600.,lo,hi,
                              std::nextafter(lo,-2.),std::nextafter(hi,2.)};
        for (auto x : points) for (auto y : points)
        {
            double left=std::min(x,y), right=std::max(x,y);
            double value=0., from=left;
            for (double to : {lo,hi,right})
            {
                if (to<=from || to>right) continue;
                value+=(to-from)*.5*(std::clamp(from,lo,hi)+std::clamp(to,lo,hi));
                from=to;
            }
            const double expected=x==y ? std::clamp(x,lo,hi) : value/(right-left);
            CHECK(std::abs(clipMean(x,y,lo,hi)-expected)<1e-14);
        }
    }
    CHECK(clipMean(-1e-20,1e-20,0.,1.)==2.5e-21);
    CHECK(Distortion::amount(-36)==0 && Distortion::amount(12)==.466);
    for (int db=-35;db<=30;++db) CHECK(Distortion::amount(db)>Distortion::amount(db-1));
    for (double rate : {44100.,96000.,384000.*32})
    {
        Distortion d;
        d.reset(rate);
        for (unsigned i=0;i<4096;++i)
            CHECK(d.fuzz(.001*std::sin(.1*i),1.,Distortion::cutoff(35.,rate))==0.);
    }
}

template<class T>
void parity()
{
    auto a=std::make_unique<frozenA::Bank<T>>();
    auto b=std::make_unique<Bank<T>>();
    auto cache=std::make_unique<Bank<T,true,true,true>>();
    for (unsigned level=0;level<6;++level) for (unsigned channels : {1u,2u})
    {
        auto s=tape_performance::ownerThreeStage(level);
        s.regions[1].tapeOptions.architecture=tape::Architecture::optimized;
        for (unsigned i=3;i<9;++i)
            s.regions[i]={float(160*i),1,12,.7f,Model(i-2),Placement::stereo,true};
        const double rate=level%2 ? 44100. : 48000.;
        a->prepare(rate,original(s)); b->prepare(rate,s); cache->prepare(rate,s);
        for (unsigned n=0;n<14500;++n)
        {
            if (n==2500 || n==2501 || n==2550 || n==4000 || n==6000 || n==8500 || n==11000)
            {
                s.regions[3].driveDb=n%2 ? -36.f : n==4000 ? 30.f : 3.f;
                s.regions[3].frequency=float(120+n);
                s.regions[3].mix=n==6000 ? 0.f : .75f;
                s.regions[2].model=n==8500 ? Model::neutral : Model::tape8;
                s.regions[1].placement=n==6000 ? Placement::mid : Placement::stereo;
                s.masterMix=n==8500 ? 0 : 875;
                a->select(original(s)); b->select(s); cache->select(s);
            }
            if (n==11500) { a->reset(); b->reset(); cache->reset(); }
            const std::array<T,2> x{T(tape_performance::signal(n,0)),T(tape_performance::signal(n,1))};
            const auto first=a->tick(x,channels,true), second=b->tick(x,channels,true), third=cache->tick(x,channels,true);
            CHECK(!std::memcmp(first.data(),second.data(),2*sizeof(T)));
            CHECK(!std::memcmp(first.data(),third.data(),2*sizeof(T)));
        }
    }
}

template<class T>
void boundary()
{
    auto bank=std::make_unique<Bank<T>>();
    for (auto m : {Model::rect,Model::fuzz}) for (double rate : {44100.,48000.,96000.})
    for (unsigned level=0;level<6;++level) for (unsigned channels : {1u,2u})
    {
        Settings s;
        s.level=level;
        s.regions[0]={100,2,12,1,m,Placement::stereo,true};
        for (int mode=0;mode<5;++mode)
        {
            auto dry=s;
            if (mode==0) dry.regions[0].mix=0;
            if (mode==1) dry.regions[0].enabled=false;
            if (mode==2) dry.neutral=true;
            if (mode==3) dry.masterMix=0;
            if (mode==4) dry.regions[0].driveDb=-36;
            bank->prepare(rate,dry);
            for (int n=0;n<3300;++n)
            {
                const T impulse=n==3000 ? T(.9) : T{};
                const auto y=bank->tick({impulse,T{}},channels,true);
                CHECK(y[0]==(n==3000+int(latency) ? T(.9) : T{}) && y[1]==T{});
            }
        }
        // Both models cancel the matched linear response below the Fuzz
        // knees or, for RECT, in the odd component of opposite channels.
        bank->prepare(rate,s);
        double evenPeak{};
        for (unsigned n=0;n<4400;++n)
        {
            const auto tone=[](unsigned i){return T(.003*std::sin(.14*i));};
            const auto x=tone(n);
            const auto out=bank->tick({x,-x},2,true);
            const auto dry=n<latency ? T{} : tone(n-latency);
            if (m==Model::fuzz) CHECK(out[0]==dry && out[1]==-dry);
            CHECK(std::abs((double(out[0])-out[1])*.5-dry)<1.e-8);
            evenPeak=std::max(evenPeak,std::abs(double(out[0])+out[1]));
        }
        if (m==Model::rect) CHECK(evenPeak>1.e-5);
        bank->prepare(rate,s);
        for (unsigned n=0;n<9000;++n)
        {
            if (n==3500 || n==6500)
            {
                s.regions[1].model=n==3500 ? Model::symmetric : m;
                s.regions[1].frequency=n==3500 ? 120.f : 3300.f;
                s.masterMix=n==3500 ? 0u : 1000u;
                bank->select(s);
            }
            if (n==2300 || n==5000)
            {
                s.level=(level+1)%6;
                s.regions[0].driveDb=n==2300 ? 30.f : -36.f;
                s.regions[1]={19000,16,30,.8f,m,Placement::mid,true};
                bank->select(s);
                CHECK(bank->activeLevel()==level);
            }
            const T input=n==2700 ? std::numeric_limits<T>::infinity() :
                n==2800 ? std::numeric_limits<T>::quiet_NaN() : T(20.*std::sin(n*.31));
            const auto y=bank->tick({input,-input},channels,true);
            CHECK(std::isfinite(y[0]) && std::isfinite(y[1]));
        }
        bank->reset();
        for (int n=0;n<2000;++n)
        {
            const auto out=bank->tick({},channels,true);
            CHECK(out[0]==0 && out[1]==0);
        }
        bank->prepare(rate,s);
        CHECK(bank->activeLevel()==s.level);
    }
}
// Compare identical controls. The optional fourth pass times the same Tape
// workload with rateAware, separately from the equal-state A/B comparison.
using Clock=std::chrono::steady_clock;
constexpr unsigned block=128, warm=48, samples=80;
using Times=std::array<double,samples>;
double quantile(Times t,unsigned rank)
{
    std::sort(t.begin(),t.end());
    return t[rank];
}
std::ofstream raw,summary;
unsigned caseId{};

template<class T>
void profile(Settings s,double rate,const char* label,bool moving=false,unsigned copies=1,int signal=0)
{
    s.compensation=true;
    using Old=frozenA::Bank<T>;
    using Current=Bank<T>;
    using Cache=Bank<T,true,true,true>;
    using Audio=std::array<std::array<T,2>,block>;
    std::vector<std::unique_ptr<Old>> a;
    std::vector<std::unique_ptr<Current>> b,adapted;
    std::vector<std::unique_ptr<Cache>> c;
    unsigned count=0;
    bool newMode=false,tapeMode=false;
    for (unsigned i=0;i<regionCount;++i)
    {
        const auto& r=s.regions[i];
        if (!r.enabled) continue;
        count+=i!=0;
        newMode|=aggressive(r.model);
        tapeMode|=airwindows(r.model);
    }
    const auto paths=newMode ? 1u : tapeMode ? 4u : 3u;
    auto slow=s;
    for (auto& r : slow.regions) r.tapeOptions.architecture=tape::Architecture::rateAware;
    for (unsigned j=0;j<copies;++j)
    {
        b.push_back(std::make_unique<Current>());
        b.back()->restoreGain(2.15);
        b.back()->prepare(rate,s);
        if (!newMode)
        {
            a.push_back(std::make_unique<Old>());
            c.push_back(std::make_unique<Cache>());
            a.back()->restoreGain(2.15); c.back()->restoreGain(2.15);
            a.back()->prepare(rate,original(s)); c.back()->prepare(rate,s);
        }
        if (paths==4)
        {
            adapted.push_back(std::make_unique<Current>());
            adapted.back()->restoreGain(2.15);
            adapted.back()->prepare(rate,slow);
        }
    }
    std::array<std::vector<Audio>,4> out;
    for (auto& buffers : out) buffers.resize(copies);
    std::array<Times,4> times{};
    ++caseId;
    for (unsigned k=0;k<warm+samples;++k)
    {
        Audio input{};
        for (unsigned i=0;i<block;++i)
            for (unsigned ch=0;ch<2;++ch)
                input[i][ch]=signal==1 || (signal==2 && k>=warm) ? T{} :
                    T(tape_performance::signal(k*block+i,ch));
        if (moving && k%3==0)
        {
            for (unsigned i=1;i<=count;++i)
            {
                auto& r=s.regions[i];
                r.driveDb=float(6+(k+i)%25);
                r.frequency=float(120+(k*31+i*233)%10000);
                r.q=.7f+.2f*((k+i)%15);
                r.mix=.1f*((k+i)%11);
                if (i==1 && k%17==0) r.enabled=!r.enabled;
                slow.regions[i]=r;
                slow.regions[i].tapeOptions.architecture=tape::Architecture::rateAware;
            }
        }
        for (unsigned j=0;j<paths;++j)
        {
            const unsigned id=(k+j)%paths;
            const auto render=[&](auto& banks,const auto& settings)
            {
                const auto start=Clock::now();
                for (unsigned v=0;v<copies;++v)
                {
                    if (moving) banks[v]->select(settings);
                    for (unsigned i=0;i<block;++i) out[id][v][i]=banks[v]->tick(input[i],2,true);
                }
                const auto us=std::chrono::duration<double,std::micro>(Clock::now()-start).count();
                if (k>=warm) times[id][k-warm]=us;
            };
            if (id==0) render(b,s);
            if (id==1) render(a,original(s));
            if (id==2) render(c,s);
            if (id==3) render(adapted,slow);
        }
        for (unsigned v=0;v<copies;++v)
        {
            if (!newMode)
                for (unsigned id : {1u,2u})
                    CHECK(!std::memcmp(out[0][v].data(),out[id][v].data(),sizeof(Audio)));
            for (unsigned id=0;id<paths;++id)
                for (auto y : out[id][v]) CHECK(std::isfinite(y[0]) && std::isfinite(y[1]));
        }
    }
    constexpr const char* names[]{"B","A","cache","rateAware"};
    static double base[6][3]{};
    for (unsigned id=0;id<paths;++id)
    {
        const auto& t=times[id];
        const double med=.5*(quantile(t,39)+quantile(t,40)), budget=1.e6*block/rate;
        if (!count && !s.regions[0].enabled) base[s.level][id]=med;
        unsigned misses=0;
        for (unsigned k=0;k<samples;++k)
        {
            raw<<caseId<<','<<names[id]<<','<<k<<','<<t[k]<<'\n';
            misses+=t[k]>budget;
        }
        summary<<caseId<<','<<names[id]<<','<<label<<','<<sizeof(T)*8<<','<<rate<<','<<(1u<<s.level)
               <<','<<count<<','<<s.regions[0].enabled<<','<<copies<<','<<moving<<','<<signal
               <<','<<med<<','<<quantile(t,75)<<','<<misses<<','<<budget<<','<<med-copies*base[s.level][id==3 ? 0 : id]<<'\n';
    }
}

template<class T>
void campaign(double rate)
{
    for (unsigned l=1;l<=4;++l)
    {
        Settings s;
        s.level=l;
        profile<T>(s,rate,"empty");
        for (auto m : {Model::symmetric,Model::tape8,Model::tape9,Model::rect,Model::fuzz})
        {
            const char* name=m==Model::symmetric ? "tanh" : m==Model::tape8 ? "tape8" :
                m==Model::tape9 ? "tape9" : m==Model::rect ? "rect" : "fuzz";
            for (unsigned count : {1u,3u,8u})
            {
                Settings next=s;
                for (unsigned i=1;i<=count;++i)
                {
                    auto& r=next.regions[i];
                    r.enabled=true; r.model=m;
                    r.frequency=float(std::min(17500.,170.*std::pow(1.95,i-1)));
                    r.q=.71f+float(i%3); r.driveDb=18.f+float(i%3)*3;
                    r.mix=.65f+float(i%3)*.1f;
                    r.tapeOptions.architecture=tape::Architecture::optimized;
                }
                profile<T>(next,rate,name);
                if (count==3 && (l==2 || l==3))
                {
                    profile<T>(next,rate,name,true);
                    for (auto& r : next.regions) r.placement=Placement::mid;
                    next.regions[0].placement=Placement::stereo;
                    profile<T>(next,rate,(std::string(name)+"-mid").c_str());
                }
            }
        }
        auto owner=tape_performance::ownerThreeStage(l);
        for (auto& r : owner.regions) r.tapeOptions.architecture=tape::Architecture::optimized;
        profile<T>(owner,rate,"owner");
        profile<T>(owner,rate,"owner",true,2);
        for (int kind : {1,2}) profile<T>(owner,rate,"owner",false,1,kind);
        owner.regions[3]={2200,3,12,.5f,Model::rect,Placement::mid,true};
        owner.regions[4]={780,2,12,.5f,Model::fuzz,Placement::side,true};
        owner.regions[5]={920,1,18,.5f,Model::symmetric,Placement::stereo,true};
        profile<T>(owner,rate,"five-model",false,2);
    }
}

void timings()
{
    raw.open("paired.csv"); summary.open("timings.csv");
    raw<<"case,path,callback,us\n";
    summary<<"case,path,model,bits,rate,factor,regions,global,instances,moving,signal,median_us,p95_us,misses,budget_us,minus_empty_us\n";
    for (double rate : {48000.,96000.}) { campaign<float>(rate); campaign<double>(rate); }
    CHECK(caseId==416);
    raw.flush(); summary.flush();
    CHECK(raw.good() && summary.good());
}
} // namespace

int main(int argc, char**)
{
#if defined(_M_X64) || defined(__SSE2__)
    _mm_setcsr(_mm_getcsr() | 0x8040u);
#endif
    if (argc==2) { timings(); return 0; }
    curves();
    parity<float>(); parity<double>();
    boundary<float>(); boundary<double>();
    std::cout<<"Frozen A and cache parity, segment means, dry timing, resets and pending quality passed\n";
}
