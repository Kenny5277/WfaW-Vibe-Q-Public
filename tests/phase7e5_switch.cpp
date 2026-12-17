#include "SaturationBank.h"

#include <chrono>
#include <fstream>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <new>
#include <vector>

namespace {
thread_local bool watching{};
thread_local unsigned allocations{};
}

void* operator new(std::size_t count)
{
    if (watching) ++allocations;
    if (auto* p = std::malloc(std::max(count, std::size_t(1)))) return p;
    throw std::bad_alloc{};
}
void* operator new[](std::size_t count) { return ::operator new(count); }
void operator delete(void* pointer) noexcept { std::free(pointer); }
void operator delete[](void* pointer) noexcept { std::free(pointer); }
void operator delete(void* pointer, std::size_t) noexcept { std::free(pointer); }
void operator delete[](void* pointer, std::size_t) noexcept { std::free(pointer); }

#define saturation frozenB
#include "../ci/references/7E.2/src/core/SaturationBank.h"
#undef saturation

namespace {
using namespace wfaw;
using namespace saturation;
using routing::Placement;
static_assert(latency == 138 && oversampling::levels == 6);
constexpr Model models[]{Model::symmetric, Model::tape8, Model::tape9, Model::rect, Model::fuzz};
#define CHECK(test) do { if (!(test)) { std::cerr << "Failed line " << __LINE__ << '\n'; return false; } } while (false)

// Compare each output sample to two independent, fixed-rate 7E.2 banks.
// The fresh destination starts at the request. Undo only its normal 20 ms
// startup envelope, after both dry delays contain identical input.
template<class T>
bool pairTest(unsigned from, unsigned to, Model model, unsigned channels)
{
    auto live = std::make_unique<LiveBank<T>>();
    auto old = std::make_unique<frozenB::Bank<T>>();
    auto next = std::make_unique<frozenB::Bank<T>>();
    Settings s;
    s.level = from;
    auto& r = s.regions[0];
    r.enabled = true;
    r.model = model;
    r.tapeOptions.architecture = tape::Architecture::optimized;
    frozenB::Settings b;
    b.level = from;
    b.regions[0].enabled = true;
    b.regions[0].model = frozenB::Model(unsigned(model));
    b.regions[0].tapeOptions = r.tapeOptions;
    live->prepare(48000., s);
    old->prepare(48000., b);
    b.level = to;
    next->prepare(48000., b);
    const auto input = [](int n) {
        return std::array<T,2>{T(.43 * std::sin(.083*n)), T(.22 * std::cos(.131*n))};
    };
    watching = true;
    for (int n = -2200; n < 0; ++n)
        CHECK(live->tick(input(n), channels, false) == old->tick(input(n), channels, false));
    s.level = to;
    live->select(s);
    for (int n = 0; n < 1800; ++n)
    {
        const auto a = old->tick(input(n), channels, false);
        const auto bFrame = next->tick(input(n), channels, false);
        const auto y = live->tick(input(n), channels, false);
        if (n < 512) CHECK(y == a);
        else if (n >= 1500) CHECK(y == bFrame);
        else
        {
            const double t = std::min(1., (n - 511) / 240.);
            const double rise = std::min(1., (n - 511) / 960.);
            for (unsigned c = 0; c < channels; ++c)
            {
                const double dry = input(n - int(latency))[c];
                const double full = dry + (double(bFrame[c]) - dry) / rise;
                const double expected = std::lerp(double(a[c]), full, t*t*(3.-2.*t));
                CHECK(std::abs(y[c] - expected) < (sizeof(T)==4 ? 2e-5 : 2e-12));
            }
        }
        if (n == 511) CHECK(live->switching() && live->activeLevel() == from);
        if (n == 751) CHECK(!live->qualityPending() && live->activeLevel() == to);
    }
    watching = false;
    return allocations == 0;
}

template<class T>
bool stress(double rate, unsigned channels, unsigned block)
{
    auto live = std::make_unique<LiveBank<T>>();
    Settings s;
    s.compensation = true;
    for (unsigned i=0; i<regionCount; ++i)
    {
        auto& r = s.regions[i];
        r.enabled = true;
        r.model = models[i%5];
        r.frequency = 140.f + 310.f*i;
        r.placement = Placement(i%5);
        r.tapeOptions.architecture = tape::Architecture::optimized;
    }
    live->restoreGain(-3.);
    live->prepare(rate,s);
    const auto sweep = regionCount * (512u + unsigned(std::lround(.005*rate)) + 2u);
    watching = true;
    for (unsigned n=0; n<3*sweep; ++n)
    {
        if (n < sweep && n%block == 0)
        {
            s.level = (1+n/block)%6;
            s.regions[0].driveDb = float(n%36)-8.f;
            s.regions[3].enabled = n%3 != 0;
            s.masterMix = 400 + n%601;
            live->select(s);
        }
        if (n == sweep)
        {
            s.level = 4;
            live->select(s);
        }
        const T x = n < 640 ? T(0) : T(.23 * std::sin(n*.025));
        const auto y = live->tick({n == 904 ? std::numeric_limits<T>::infinity() : x, -x},channels,true);
        CHECK(std::isfinite(y[0]) && std::isfinite(y[1]));
        if (n < 640) CHECK(y[0]==0 && y[1]==0);
    }
    CHECK(live->activeLevel()==4 && !live->qualityPending() && live->held()==-3.);
    s.level = 2;
    live->select(s);
    live->tick({},channels,false);
    CHECK(live->switching());
    live->reset();
    CHECK(!live->qualityPending() && live->activeLevel()==2 && live->held()==-3.);
    watching = false;
    s.compensation = false;
    s.masterMix = 0;
    live->prepare(rate,s);
    watching = true;
    for (unsigned n=0; n<2*sweep; ++n)
    {
        if (n%block == 0) { s.level = (n/block)%6; live->select(s); }
        const auto x = [](unsigned i){ return i%251==0 ? T(.5) : T(0); };
        const auto y = live->tick({x(n),-x(n)},channels,false);
        const T delayed = n < latency ? T(0) : x(n-latency);
        CHECK(y[0] == delayed && (channels==1 || y[1] == -delayed));
    }
    watching = false;
    CHECK(allocations == 0);
    return true;
}

// Change both model and routing on either side of the hidden/visible boundary.
// In the quiet variant stop input at the edit so the incoming right-hand lane has known zero history.
// Compare the subsequent probe with the original fixed-rate B implementation.
template<class T>
bool concurrentEdit(int edit, bool toggle, Model target, bool sustained)
{
    auto live=std::make_unique<LiveBank<T>>();
    auto reference=std::make_unique<frozenB::Bank<T>>();
    Settings s;
    auto& r=s.regions[1];
    r={900.f,1.f,18.f,1.f,Model::tape9,Placement::left,true};
    s.level=1;
    live->restoreGain(-3.);
    live->prepare(48000.,s);
    frozenB::Settings b;
    b.level=3;
    b.regions[1]={900.f,1.f,18.f,1.f,frozenB::Model(unsigned(target)),Placement::right,true};
    reference->prepare(48000.,b);
    double wet=0.;
    const auto signal=[](int n){return T(.3*std::sin(n*.114));};
    watching=true;
    for (int n=-2400;n<6000;++n)
    {
        if (n==0) { s.level=3; live->select(s); }
        if (n==edit)
        {
            CHECK(live->switching());
            r.model=target;
            r.placement=Placement::right;
            r.enabled=!toggle;
            live->select(s);
        }
        if (toggle && n==edit+64) { r.enabled=true; live->select(s); }
        const T x=sustained || n<edit || n>=3200 ? signal(n) : T(0);
        const auto y=live->tick({x,-x},2,true);
        const T probe=n>=3200 ? x : T(0);
        const auto expected=reference->tick({probe,-probe},2,false);
        CHECK(std::isfinite(y[0]) && std::isfinite(y[1]));
        if (n>=3200)
        {
            CHECK(!live->qualityPending() && live->activeLevel()==3 && live->held()==-3.);
            if (!sustained) CHECK(y==expected);
            if (n>=3400) CHECK(y[0]==signal(n-138));
            if (n>=3400) wet=std::max(wet,std::abs(double(y[1])+signal(n-138)));
        }
    }
    watching=false;
    CHECK(wet>1.e-5 && allocations==0);
    return true;
}

// Compare identical input windows on fixed B endpoints, fixed candidate
// endpoints and the live change. Rotate callback order to share runner drift.
template<class T>
bool profile(std::ofstream& csv, unsigned hz, unsigned frames, unsigned voices, unsigned from, unsigned to)
{
    using Clock=std::chrono::steady_clock;
    const bool extreme=voices==regionCount;
    Settings s;
    frozenB::Settings b;
    for (unsigned i=0;i<voices;++i)
    {
        const unsigned index=extreme ? i : i+1;
        auto& r=s.regions[index];
        const auto model=extreme ? Model::tape9 : i==0 ? Model::tape9 : i==1 ? Model::symmetric : Model::rect;
        r={200.f+i*370.f,1.f,18.f,1.f,model,Placement::stereo,true};
        r.tapeOptions.architecture=tape::Architecture::optimized;
        b.regions[index]={r.frequency,r.q,r.driveDb,r.mix,frozenB::Model(unsigned(model)),
                          r.placement,r.enabled,r.tapeOptions};
    }
    auto b0=std::make_unique<frozenB::Bank<T>>();
    auto b1=std::make_unique<frozenB::Bank<T>>();
    auto l0=std::make_unique<LiveBank<T>>();
    auto l1=std::make_unique<LiveBank<T>>();
    auto change=std::make_unique<LiveBank<T>>();
    const unsigned span=voices*(512u+unsigned(std::lround(.005*hz)));
    const unsigned blocks=(span+frames-1)/frames;
    const unsigned repeats=extreme ? 1u : (40u+blocks-1)/blocks;
    const double budget=frames*1.e6/hz;
    std::array<std::vector<double>,5> times;
    for (auto& v:times) v.reserve(blocks*repeats);
    std::array<double,5> sums{};
    unsigned isolatedSweeps=0;
    std::array<T,4096> input{};
    for (unsigned i=0;i<input.size();++i) input[i]=T(.3*std::sin(2.*std::numbers::pi*103*i/4096.));
    for (unsigned rep=0;rep<repeats;++rep)
    {
        b.level=from; b0->prepare(hz,b);
        b.level=to; b1->prepare(hz,b);
        s.level=from; l0->prepare(hz,s); change->prepare(hz,s);
        s.level=to; l1->prepare(hz,s);
        unsigned pos=rep*331;
        const auto block=[&](auto& bank,unsigned path)
        {
            double total=0.;
            for (unsigned i=0;i<frames;++i)
            {
                const T x=input[(pos+i)%input.size()];
                const auto y=bank.tick({x,-x},2,false);
                total+=double(y[0])-y[1];
            }
            sums[path]+=total;
        };
        const unsigned warm=extreme ? 8192u : 2048u;
        for (unsigned i=0;i<warm;i+=frames,pos+=frames)
        {
            block(*b0,0); block(*b1,1); block(*l0,2); block(*l1,3); block(*change,4);
        }
        for (unsigned n=0;n<blocks;++n,pos+=frames)
        {
            for (unsigned k=0;k<5;++k)
            {
                const unsigned path=(k+n+rep)%5;
                const auto begin=Clock::now();
                switch(path)
                {
                    case 0: block(*b0,0); break;
                    case 1: block(*b1,1); break;
                    case 2: block(*l0,2); break;
                    case 3: block(*l1,3); break;
                    default:
                        if (!n) change->select(s);
                        block(*change,4);
                }
                times[path].push_back(std::chrono::duration<double,std::micro>(Clock::now()-begin).count());
            }
            CHECK(change->switching()==(n+1<blocks));
        }
        CHECK(change->activeLevel()==to && !change->qualityPending());
        // Count distinct sweeps with a transition miss and no fixed-path miss.
        const auto late=[&](unsigned p)
        {
            return std::any_of(times[p].end()-blocks,times[p].end(),[&](double us){return us>budget;});
        };
        if (late(4) && !late(0) && !late(1) && !late(2) && !late(3)) ++isolatedSweeps;
        CHECK(sums[0]==sums[2] && sums[1]==sums[3]);
        for (double value:sums) CHECK(std::isfinite(value));
    }
    csv<<(extreme ? "stress" : "primary")<<','<<sizeof(T)*8<<','<<hz<<','<<frames<<','<<voices
       <<','<<(1u<<from)<<','<<(1u<<to)<<','<<repeats<<','<<blocks*repeats<<','<<budget;
    std::array<double,5> p95{};
    std::array<unsigned,5> misses{};
    for (unsigned p=0;p<5;++p)
    {
        auto& v=times[p];
        std::sort(v.begin(),v.end());
        const auto size=v.size();
        p95[p]=v[(95*size-1)/100];
        misses[p]=unsigned(v.end()-std::upper_bound(v.begin(),v.end(),budget));
        csv<<','<<(v[(size-1)/2]+v[size/2])*.5<<','<<p95[p]<<','<<v.back()<<','<<misses[p];
    }
    csv<<','<<p95[2]-p95[0]<<','<<p95[3]-p95[1]<<','<<p95[4]-std::max(p95[2],p95[3])
       <<','<<(misses[4] && !misses[0] && !misses[1] && !misses[2] && !misses[3])<<','<<isolatedSweeps<<'\n';
    return csv.good();
}

template<class T>
bool editCases()
{
    for (int n : {1,127,510,511,512,630,750,751})
        for (bool toggle : {false,true})
            for (auto target : {Model::rect,Model::fuzz})
                for (bool sustained : {false,true})
                    CHECK(concurrentEdit<T>(n,toggle,target,sustained));
    return true;
}

bool profiles()
{
    std::ofstream csv("switching.csv",std::ios::trunc);
    csv.precision(12);
    csv<<"tier,bits,hz,frames,voices,from,to,repeats,callbacks,budget_us";
    for (const auto* path:{"b_from","b_to","live_from","live_to","switch"})
        for (const auto* stat:{"median_us","p95_us","max_us","misses"}) csv<<','<<path<<'_'<<stat;
    csv<<",from_delta_p95_us,to_delta_p95_us,switch_delta_p95_us,switch_only_miss,switch_only_sweeps\n";
    for (unsigned hz:{44100u,48000u})
        for (unsigned voices:{1u,2u,3u})
            for (unsigned frames:{64u,128u})
                for (unsigned from:{1u,2u,3u})
                    for (unsigned to:{1u,2u,3u})
                        if (from!=to)
                        {
                            CHECK(profile<float>(csv,hz,frames,voices,from,to));
                            CHECK(profile<double>(csv,hz,frames,voices,from,to));
                        }
    csv.flush();
    for (unsigned hz:{96000u,192000u})
        for (unsigned frames:{32u,128u})
            for (unsigned from:{4u,5u})
            {
                CHECK(profile<float>(csv,hz,frames,regionCount,from,9-from));
                CHECK(profile<double>(csv,hz,frames,regionCount,from,9-from));
            }
    csv.close();
    return csv.good();
}

// Report representative callback cost without treating shared-runner timing
// as a portable glitch threshold. All nine branches remain active.
template<class T>
bool timing()
{
    using Clock = std::chrono::steady_clock;
    auto bank = std::make_unique<LiveBank<T>>();
    Settings s;
    s.level = 1;
    for (unsigned i=0; i<regionCount; ++i)
    {
        auto& r = s.regions[i];
        r.enabled = true;
        r.model = models[i%5];
        r.tapeOptions.architecture = tape::Architecture::optimized;
    }
    bank->prepare(48000.,s);
    unsigned n = 0;
    double sum = 0.;
    const auto block = [&]
    {
        for (int j=0; j<128; ++j)
        {
            const T x = T(.25 * std::sin(.057*n++));
            const auto y = bank->tick({x,-x},2,false);
            sum += y[0] - y[1];
        }
    };
    for (int i=0; i<24; ++i) block();
    for (unsigned pass=0; pass<3; ++pass)
    {
        std::array<double,53> us{};
        for (unsigned i=0; i<us.size(); ++i)
        {
            const auto begin = Clock::now();
            if (pass==1 && i==0) { s.level=2; bank->select(s); }
            block();
            us[i]=std::chrono::duration<double,std::micro>(Clock::now()-begin).count();
        }
        CHECK(!bank->qualityPending() && bank->activeLevel()==s.level && std::isfinite(sum));
        std::sort(us.begin(),us.end());
        std::cout << sizeof(T)*8 << " bits 128 frames " << (pass==0 ? "2x" : pass==1 ? "2x to 4x" : "4x")
                  << " median/max us " << us[26] << "/" << us.back() << ", checksum " << sum << '\n';
    }
    return true;
}

template<class T>
bool verify()
{
    for (unsigned i=0; i<6; ++i)
        for (unsigned j=0; j<6; ++j)
            if (i!=j)
                for (auto model : models)
                    CHECK(pairTest<T>(i,j,model,1+(i+j)%2));
    std::cout << sizeof(T)*8 << " bits, live bytes " << sizeof(LiveBank<T>)
              << ", baseline bytes " << sizeof(frozenB::Bank<T>) << '\n';
    return timing<T>() && stress<T>(44100.,1,1) && stress<T>(48000.,2,127)
        && stress<T>(96000.,2,512) && stress<T>(192000.,2,31);
}
}

int main()
{
    if (!verify<float>() || !verify<double>() || !editCases<float>() || !editCases<double>() || !profiles()) return 1;
    std::cout << "128 concurrent edits and 144 primary / 16 stress timing comparisons passed integrity checks\n";
    std::cout << "Live factor pairs, frozen B envelopes, dry alignment and request stress passed\n";
}
