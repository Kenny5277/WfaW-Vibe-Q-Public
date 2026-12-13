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

namespace {
using namespace wfaw::saturation;
using wfaw::routing::Placement;
constexpr auto tau = 2. * std::numbers::pi;

bool check(bool good, const char* message)
{
    if (!good) std::cerr << message << '\n';
    return good;
}

template<class T>
bool curves()
{
    auto table = std::make_unique<Curves<T>>();
    for (unsigned model = 0; model < 3; ++model)
    {
        double error = 0.;
        for (int i = -50000; i <= 50000; ++i)
        {
            const auto x = T(i * .00037);
            error = std::max(error, std::abs(double(table->tick(model, x)) - evaluate(model, x).first));
        }
        std::cout << "Hermite model " << model << ", precision " << sizeof(T) * 8 << ", maximum error " << error << '\n';
        if (!check(error < (sizeof(T) == 4 ? 1e-6 : 1e-9), "Hermite/reference tolerance")) return false;
        if (!check(table->tick(model, T(0)) == 0
                   && std::abs(table->tick(model, T(1e-7)) / T(1e-7) - 1) < 1e-5,
                   "Origin or small-signal slope")) return false;
    }

    Rate rate(384000.);
    FirstOrder pre, post;
    for (unsigned i = 0; i < 2048; ++i)
    {
        const auto input = std::sin(i * .403) * .75;
        if (!check(std::abs(post.tick(pre.tick(input, rate.emphasis), rate.inverse) - input) < 1e-14,
                   "Bilinear emphasis inverse")) return false;
    }
    return true;
}

template<class T>
bool nullsAndProjection()
{
    auto bank = std::make_unique<Bank<T>>();
    std::array<T, 3600> audio{};
    for (unsigned i = 0; i < audio.size(); ++i)
        audio[i] = T(.35 * std::sin(i * tau * 1000 / 48000) + .09 * std::cos(i * tau * 1780 / 48000));
    for (unsigned level = 0; level < 6; ++level)
        for (unsigned m = 0; m < modelCount; ++m)
            for (const auto place : {Placement::stereo, Placement::left, Placement::right, Placement::mid, Placement::side})
            {
                Settings s;
                s.level = level;
                s.regions[1] = {1200, 1, 21, .8f, Model(m), place, true};
                bank->prepare(48000., s);
                double peak{};
                watching = true;
                for (unsigned i = 0; i < audio.size(); ++i)
                {
                    const auto value = audio[i];
                    const auto dry = i < latency ? T(0) : audio[i - latency];
                    const auto input = place == Placement::right ? std::array{T(0), value}
                        : std::array{value, place == Placement::side ? -value : place == Placement::mid ? value : T(0)};
                    const auto output = bank->tick(input, 2, false);
                    if (place == Placement::side && output[0] != -output[1]) return false;
                    if (place == Placement::mid && output[0] != output[1]) return false;
                    if ((place == Placement::left || place == Placement::stereo) && output[1] != 0) return false;
                    if (place == Placement::right && output[0] != 0) return false;
                    peak = std::max(peak, std::abs(double((place == Placement::right ? output[1] : output[0]) - dry)));
                }
                watching = false;
                if (!check(m == 0 ? peak == 0 : peak > 1e-5, "Mode excitation and neutral null")) return false;
                if (allocations != 0) return false;
            }

    Settings s;
    s.regions[0] = {100, 1, 30, 0, Model::plate, Placement::stereo, true};
    for (double rate : {44100., 48000., 88200., 96000., 176400., 192000., 352800., 384000.})
    {
        s.level = 5;
        bank->prepare(rate, s);
        for (unsigned i = 0; i < 1700; ++i)
        {
            const auto x = i == 8 ? std::numeric_limits<T>::infinity() : i == 23 ? T(-.4) : T(0);
            if (!check(bank->tick({x, T(0)}, 1, false)[0] == (i == 23 + latency ? T(-.4) : T(0)),
                       "138-sample mono Mix-zero impulse and nonfinite recovery")) return false;
        }
    }
    return true;
}

bool combinationAndMatch()
{
    auto both = std::make_unique<Bank<double>>();
    auto first = std::make_unique<Bank<double>>();
    auto second = std::make_unique<Bank<double>>();
    Settings s;
    s.level = 3;
    s.regions[0] = {100, 2, 15, .55f, Model::dynamicTape, Placement::stereo, true};
    s.regions[1] = {250, 1.2f, 20, .8f, Model::plate, Placement::stereo, true};
    s.regions[2] = {250, 2, 15, .7f, Model::biased, Placement::stereo, true};
    both->prepare(48000., s);
    auto a = s;
    auto b = s;
    a.regions[0].enabled = false;
    b.regions[1].enabled = b.regions[2].enabled = false;
    first->prepare(48000., a);
    second->prepare(48000., b);
    for (unsigned i = 0; i < 10000; ++i)
    {
        const auto signal = [](unsigned n) { return .3 * std::sin(n * tau * 250 / 48000) + .11 * std::cos(n * tau * 401 / 48000); };
        const auto x = signal(i);
        const auto dry = i < latency ? 0. : signal(i - latency);
        const auto y = both->tick({x, x}, 2, false);
        const auto p = first->tick({x, x}, 2, false);
        const auto q = second->tick({x, x}, 2, false);
        // The bank admits one reset per frame. Use the steady section after each
        // independently activated path has had enough time to establish history.
        if (i > 7000 && !check(std::abs(y[0] - (p[0] + q[0] - dry)) < 2e-6,
                              "Independent additive paths changed overlapping residuals")) return false;
    }
    Match match;
    match.prepare(48000.);
    match.arm();
    for (unsigned i = 0; i < 4000; ++i)
    {
        const auto x = .25 * std::sin(i * .13);
        match.tick({x, x}, {.5 * x, .5 * x}, 2);
    }
    match.start();
    for (unsigned i = 0; i < 96000; ++i)
    {
        const auto x = .25 * std::sin(i * .13);
        match.tick({x, x}, {.5 * x, .5 * x}, 2);
    }
    if (!check(match.status == MatchStatus::matched && std::abs(match.held - 20 * std::log10(2.)) < 1e-11,
               "Paired K-weighted Match estimate")) return false;
    match.start();
    for (unsigned i = 0; i < 96000; ++i) match.tick({}, {}, 2);
    return check(match.status == MatchStatus::insufficient && std::abs(match.held - 20 * std::log10(2.)) < 1e-11,
                 "Failed capture must preserve previous correction");
}

// Coherent projections isolate chosen true harmonics, a difference product
// and a known folded harmonic. They do not combine all errors into one score.
bool spectralAndLifecycle()
{
    auto bank = std::make_unique<Bank<double>>();
    auto test = [&](unsigned level, Model model, bool local, unsigned frequency, unsigned wanted, bool twoTone)
    {
        Settings settings;
        settings.level = level;
        settings.regions[local ? 1 : 0] = {float(frequency), 6, 18, 1, model, Placement::stereo, true};
        bank->prepare(48000., settings);
        std::complex<double> projection{};
        for (unsigned i = 0; i < 28800; ++i)
        {
            const auto time = i * tau / 48000.;
            auto input = .27 * std::sin(time * frequency);
            if (twoTone) input += .23 * std::sin(time * 1370.);
            const auto y = bank->tick({input, 0.}, 1, false)[0];
            if (i >= 24000) projection += y * std::polar(1., -time * wanted);
        }
        return std::abs(projection) / 2400.;
    };
    const auto aliasNative = test(0, Model::symmetric, false, 17000, 3000, false);
    const auto alias32 = test(5, Model::symmetric, false, 17000, 3000, false);
    const auto localH3 = test(4, Model::symmetric, true, 100, 300, false);
    const auto secondOrder = test(4, Model::biased, false, 1010, 360, true);
    const auto symmetricDifference = test(4, Model::symmetric, false, 1010, 360, true);
    const auto nativeRecovery = test(4, Model::dynamicTape, false, 6000, 6000, false);
    const auto highRecovery = test(4, Model::highRateTape, false, 6000, 6000, false);
    std::cout << "Coherent peak amplitudes 17 kHz alias Off/32x " << aliasNative << '/' << alias32
              << ", selective 100 Hz H3 " << localH3 << ", biased/symmetric difference product "
              << secondOrder << '/' << symmetricDifference << ", tape native/high-rate fundamental "
              << nativeRecovery << '/' << highRecovery << '\n';
    if (!check(aliasNative > .005 && alias32 < aliasNative * .01 && localH3 > .005
               && secondOrder > .002 && symmetricDifference < secondOrder * .01
               && std::abs(nativeRecovery - highRecovery) > 1e-5, "Spectral or independent tape recovery fixture"))
        return false;

    Settings s;
    for (auto& region : s.regions) region = {100, 2, 18, 1, Model::biased, Placement::stereo, true};
    bank->prepare(48000., s);
    double mean = 0.;
    for (unsigned i = 0; i < 96000; ++i)
    {
        const auto output = bank->tick({.42, 0.}, 2, false);
        if (i >= 95000) mean += output[0] - .42;
    }
    if (!check(std::abs(mean / 1000.) < 1e-10, "Asymmetric residual DC suppression with intact dry DC")) return false;
    for (auto& region : s.regions) region.mix = 0;
    bank->select(s);
    for (unsigned i = 0; i < 1500; ++i)
    {
        const auto x = .4 * std::sin(i * .05);
        const auto result = bank->tick({x, 0.}, 2, false);
        if (i > 700 && !check(result[0] == .4 * std::sin((i - latency) * .05),
                              "Moving Mix must settle to an exact delayed dry null")) return false;
    }
    return true;
}

template<class T>
void benchmark()
{
    auto bank = std::make_unique<Bank<T>>();
    for (const unsigned count : {0, 1, 3, 5, 9})
        for (unsigned level = 0; level < 6; ++level)
            for (const unsigned frames : {32, 128, 512})
                for (const bool moving : {false, true})
                {
                    Settings settings;
                    settings.level = level;
                    for (unsigned i = 0; i < count; ++i)
                        settings.regions[i] = {200.f + 310.f * i, 2, 18, .7f, Model(1 + i % 6), Placement::stereo, true};
                    bank->prepare(48000., settings);
                    std::array<T, 512> signal{};
                    for (unsigned i = 0; i < frames; ++i) signal[i] = T(.32 * std::sin(i * .19) + .11 * std::cos(i * .9));
                    for (unsigned i = 0; i < 2200; ++i) bank->tick({signal[i % frames], signal[0]}, 2, false);
                    std::array<double, 44> times{};
                    double checksum{};
                    unsigned index{};
                    for (auto& time : times)
                    {
                        const auto start = std::chrono::steady_clock::now();
                        if (moving)
                        {
                            settings.level = (level + index + 1) % 6;
                            for (unsigned i = 0; i < count; ++i)
                            {
                                settings.regions[i].driveDb = 15 + float(index % 10);
                                settings.regions[i].mix = .2f + float(index % 5) * .15f;
                                settings.regions[i].frequency = 200.f + 310.f * i + index * 2.f;
                                if (index == 3 && i > 0) settings.regions[i].placement = Placement::mid;
                            }
                            bank->select(settings);
                        }
                        watching = true;
                        for (unsigned i = 0; i < frames; ++i)
                            checksum += bank->tick({signal[i], -signal[(i + 3) % frames]}, 2, false)[0];
                        watching = false;
                        time = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - start).count();
                        ++index;
                    }
                    double total{};
                    unsigned misses{};
                    for (double value : times)
                    {
                        total += value;
                        misses += value > 1e6 * frames / 48000.;
                    }
                    std::ranges::sort(times);
                    std::cout << sizeof(T) * 8 << ',' << count << ',' << (1u << level) << ',' << frames << ',' << moving
                              << ',' << total / times.size() << ',' << times[41] << ',' << times.back()
                              << ',' << misses << ',' << sizeof(Bank<T>) << ',' << checksum << '\n';
                }
}
}

int main(int argc, char**)
{
    if (argc == 2)
    {
        std::cout << "bits,branches,factor,frames,moving,mean_us,p95_us,max_us,deadline_misses,state_bytes,checksum\n";
        benchmark<float>();
        benchmark<double>();
        return allocations == 0 ? 0 : 1;
    }
    if (!curves<float>() || !curves<double>() || !nullsAndProjection<float>()
        || !nullsAndProjection<double>() || !combinationAndMatch() || !spectralAndLifecycle()) return 1;
    std::cout << "Six factors, seven modes, five placements, paired energy Match, exact latency and branch isolation passed\n";
}
