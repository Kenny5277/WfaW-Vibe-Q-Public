#include "SaturationBank.h"

#include <chrono>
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
    if (!verify<float>() || !verify<double>()) return 1;
    std::cout << "Live factor pairs, frozen B envelopes, dry alignment and request stress passed\n";
}
