#include "Oversampling.h"

#include <chrono>
#include <complex>
#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <new>
#include <numbers>
#include <string_view>
#include <vector>

namespace {
thread_local bool watching{};
thread_local unsigned allocations{};
}

void* operator new(std::size_t size)
{
    if (watching) ++allocations;
    if (auto* p = std::malloc(std::max(size, std::size_t(1)))) return p;
    throw std::bad_alloc{};
}
void* operator new[](std::size_t size) { return ::operator new(size); }
void operator delete(void* p) noexcept { std::free(p); }
void operator delete[](void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }
void operator delete[](void* p, std::size_t) noexcept { std::free(p); }

namespace {
using namespace wfaw::oversampling;
constexpr double tau = 2 * std::numbers::pi;

template<class T>
T shape(T input, T drive, unsigned, unsigned) noexcept
{
    return std::tanh(drive * input);
}

template<std::size_t N>
std::vector<double> expand(const std::array<double, N>& unique)
{
    std::vector<double> filter(4 * N - 1);
    for (std::size_t j = 0; j < N; ++j)
        filter[2 * j] = filter[filter.size() - 1 - 2 * j] = unique[j];
    filter[filter.size() / 2] = 0.5;
    return filter;
}

const std::array filters{expand(detail::stage1), expand(detail::stage2), expand(detail::stage3),
                         expand(detail::stage4), expand(detail::stage5)};

// Independent causal oracle. Explicit zero insertion, ordinary convolution
// and even-index selection use neither the production polyphase nor its delays.
std::vector<double> convolve(const std::vector<double>& x, const std::vector<double>& h, double scale)
{
    std::vector<double> y(x.size());
    for (std::size_t n = 0; n < x.size(); ++n)
        for (std::size_t j = 0; j < h.size() && j <= n; ++j)
            y[n] += h[j] * scale * x[n - j];
    return y;
}

std::vector<double> reference(const std::vector<double>& input, unsigned level, bool nonlinear)
{
    auto x = input;
    double delay = 0;
    for (unsigned j = 0; j < level; ++j)
    {
        std::vector<double> inserted(2 * x.size());
        for (std::size_t i = 0; i < x.size(); ++i) inserted[2 * i] = x[i];
        x = convolve(inserted, filters[j], 2.);
        delay += double(filters[j].size() - 1) / double(2u << j);
    }
    const auto factor = 1u << level;
    const auto latency = std::ceil(delay);
    if (nonlinear)
    {
        for (std::size_t i = 0; i < x.size(); ++i)
        {
            const auto time = double(i) / factor - delay / 2.;
            // Same physical ramp as a 1 to 32 target at source sample 200.
            const auto drive = 1. + 31. * std::clamp((time - 199.) / 240., 0., 1.);
            x[i] = std::tanh(drive * x[i] + .35) - std::tanh(.35) - x[i];
        }
    }
    const auto pad = std::size_t((latency - delay) * factor);
    if (pad)
    {
        std::move_backward(x.begin(), x.end() - pad, x.end());
        std::fill_n(x.begin(), pad, 0.);
    }
    for (auto j = level; j > 0; --j)
    {
        const auto filtered = convolve(x, filters[j - 1], 1.);
        x.resize(x.size() / 2);
        for (std::size_t i = 0; i < x.size(); ++i) x[i] = filtered[2 * i];
    }
    if (nonlinear)
    {
        const auto padding = sessionLatency - std::size_t(latency);
        for (auto i = x.size(); i-- > 0;)
        {
            const auto mix = i >= sessionLatency ? std::min(double(i - sessionLatency + 1) / 240., 1.) : 0.;
            x[i] = (i >= sessionLatency ? input[i - sessionLatency] : 0.)
                 + (i >= padding ? x[i - padding] * mix : 0.);
        }
    }
    return x;
}

bool filtersPass()
{
    constexpr std::array bandEdges{20. / 48., .46 / 2., .46 / 4., .46 / 8., .46 / 16.};
    for (unsigned stage = 0; stage < filters.size(); ++stage)
    {
        const auto& filter = filters[stage];
        double ripple = 0, stop = 0;
        for (unsigned i = 0; i <= 1024; ++i)
        {
            const auto omega = tau * 0.5 * bandEdges[stage] * i / 1024;
            double pass = 0, reject = 0;
            for (std::size_t j = 0; j < filter.size(); ++j)
            {
                const auto centered = double(j) - double(filter.size() - 1) / 2;
                pass += filter[j] * std::cos(omega * centered);
                reject += filter[j] * std::cos((std::numbers::pi - omega) * centered);
            }
            ripple = std::max(ripple, std::abs(std::abs(pass) - 1.));
            stop = std::max(stop, std::abs(reject));
        }
        std::cout << "Stage " << stage + 1 << ", " << filter.size()
                  << " taps, ripple " << ripple << ", stopband peak " << stop << '\n';
        if (ripple > 2e-5 || stop > 2e-5) return false;
        double dc = 0;
        for (const auto tap : filter) dc += tap;
        if (std::abs(dc - 1.) > 1e-14) return false;
    }
    return true;
}

template<class T>
bool verify()
{
    constexpr auto tolerance = std::is_same_v<T, float> ? 8e-6 : 1e-12;
    std::vector<double> impulse(512), signal(1200);
    impulse[0] = 1.;
    for (std::size_t i = 0; i < signal.size(); ++i)
        signal[i] = double(T(.35 * std::sin(i * .49) + .21 * std::cos(i * 2.82)));

    for (unsigned level = 0; level < levels; ++level)
    {
        const auto linear = reference(impulse, level, false);
        const auto nonlinear = reference(signal, level, true);
        Path<T> path(level);
        Session<T> active, neutral, zeroMix;
        active.prepare(48000., level);
        neutral.prepare(48000., level);
        zeroMix.prepare(48000., level);
        unsigned peak{}, count{};
        T peakValue{};
        double maxImpulse{}, maxControl{};
        watching = true;
        for (unsigned i = 0; i < impulse.size(); ++i)
        {
            const auto actual = path.tick(T(impulse[i]), [&](T v, unsigned index)
            {
                if (index != count % timing[level].factor) std::abort();
                ++count;
                return v;
            });
            if (std::abs(actual) > peakValue) { peak = i; peakValue = std::abs(actual); }
            maxImpulse = std::max(maxImpulse, std::abs(actual - linear[i]));
        }
        for (unsigned i = 0; i < signal.size(); ++i)
        {
            const auto input = std::array{T(signal[i]), T(0)};
            const auto drive = i < 200 ? T(1) : T(32);
            const auto actual = active.tick(input, 2, drive, T(1), [](T v, T d, unsigned, unsigned)
            {
                return std::tanh(v * d + T(.35)) - std::tanh(T(.35));
            });
            const auto dry = i < sessionLatency ? T(0) : T(signal[i - sessionLatency]);
            if (actual[1] != 0 || neutral.tick(input, 1, drive, T(1),
                    [](T v, T, unsigned, unsigned) { return v; })[0] != dry
                || zeroMix.tick(input, 1, drive, T(0), shape<T>)[0] != dry) return false;
            maxControl = std::max(maxControl, std::abs(actual[0] - nonlinear[i]));
        }
        watching = false;
        std::cout << sizeof(T) * 8 << "-bit " << timing[level].factor << "x: peak " << peak
                  << ", impulse error " << maxImpulse << ", control error " << maxControl << '\n';
        if (count != impulse.size() * timing[level].factor || peak != timing[level].latency
            || maxImpulse > tolerance || maxControl > tolerance || allocations != 0) return false;
    }
    return true;
}

template<class T>
bool transitions()
{
    constexpr unsigned rate = 48000, change = 800, fade = rate / 50;
    for (unsigned from = 0; from < levels; ++from)
        for (unsigned to = 0; to < levels; ++to)
        {
            if (from == to) continue;
            Session<T> switched, original, target;
            switched.prepare(rate, from);
            original.prepare(rate, from);
            target.prepare(rate, to);
            const auto start = change + timing[to].warmup + sessionLatency - timing[to].latency;
            watching = true;
            for (unsigned i = 0; i < start + fade + 40; ++i)
            {
                const auto input = std::array{T(.4 * std::sin(.77 * i)), T(.3 * std::cos(2.42 * i))};
                const auto drive = T(1. + 12. * std::abs(std::sin(i * .003)));
                if (i == change)
                {
                    switched.request(to);
                    switched.request(levels + 1);
                }
                const auto a = original.tick(input, 2, drive, T(.7), shape<T>);
                const auto b = target.tick(input, 2, drive, T(.7), shape<T>);
                const auto y = switched.tick(input, 2, drive, T(.7), shape<T>);
                const auto weight = i < start ? T(0) : std::min(T(i - start) / T(fade - 1), T(1));
                for (unsigned c = 0; c < 2; ++c)
                    if (std::abs(y[c] - std::lerp(a[c], b[c], weight)) > std::numeric_limits<T>::epsilon() * 4)
                        return false;
            }
            watching = false;
            if (switched.activeLevel() != to || allocations != 0) return false;
        }
    Session<T> rapid;
    rapid.prepare(48000, 5);
    rapid.request(3);
    for (unsigned i = 0; i < 3500; ++i)
    {
        if (i > 0 && i < 1200) rapid.request(i % levels);
        if (i == 1200) rapid.request(1);
        const auto value = rapid.tick({i == 2 ? std::numeric_limits<T>::infinity() : T(.25), T(0)},
                                      2, T(4), T(.5), shape<T>);
        if (!std::isfinite(value[0]) || value[1] != 0) return false;
    }
    return rapid.activeLevel() == 1;
}

template<class T>
void benchmark()
{
    std::cout << sizeof(T) * 8 << "-bit session bytes " << sizeof(Session<T>) << '\n';
    for (unsigned rate : {44100, 48000, 96000, 192000, 384000})
        for (unsigned level = 0; level < levels; ++level)
            for (unsigned channels : {1u, 2u})
            {
                const auto frames = rate / 12;
                Session<T> path;
                path.prepare(rate, level);
                std::vector<std::array<T, 2>> input(frames);
                for (unsigned i = 0; i < frames; ++i)
                    input[i] = {T(.5 * std::sin(tau * 997 * i / rate)), T(.4 * std::cos(tau * 7030 * i / rate))};
                double checksum{};
                std::array<double, 3> times{};
                for (auto& time : times)
                {
                    const auto begin = std::chrono::steady_clock::now();
                    for (const auto value : input)
                        checksum += path.tick(value, channels, T(4), T(.5), shape<T>)[0];
                    time = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count();
                }
                std::ranges::sort(times);
                std::cout << sizeof(T) * 8 << ',' << rate << ',' << channels << ',' << timing[level].factor
                          << ',' << times[1] * rate / frames << ',' << checksum << '\n';
            }
}
}

int main(int argc, char** argv)
{
    std::cout << std::setprecision(9);
    if (argc == 2 && std::string_view(argv[1]) == "--benchmark")
    {
        std::cout << "precision,rate,channels,factor,median_ms_per_audio_second,checksum\n";
        benchmark<float>();
        benchmark<double>();
        return 0;
    }
    if (!filtersPass() || !verify<float>() || !verify<double>()
        || !transitions<float>() || !transitions<double>())
    {
        std::cerr << "Oversampling oracle failed\n";
        return 1;
    }
    std::cout << "60 directed transitions, exact neutral and zero-mix nulls, zero observed C++ new/new[] calls\n";
}
