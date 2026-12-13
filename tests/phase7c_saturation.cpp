#include "SaturationBank.h"

#include <array>
#include <cmath>
#include <complex>
#include <iostream>
#include <limits>
#include <memory>
#include <numbers>
#include <type_traits>

namespace {
using namespace wfaw::saturation;

enum class Scenario { wet, dry, unityHeld, scaledHeld, neutral };

template<class T>
constexpr double curveTolerance = std::is_same_v<T, float> ? 1e-6 : 1e-9;

template<class T>
bool exactCurve()
{
    const auto curves = std::make_unique<Curves<T>>();
    if (curves->tick(0, T(0)) != T(0)
        || std::abs(curves->tick(0, T(1e-7)) / T(1e-7) - 1.) >= 1e-5) return false;
    double peakError{};
    const auto compare = [&](T input)
    {
        const auto expected = std::tanh(double(input));
        const auto actual = double(curves->tick(0, input));
        peakError = std::max(peakError, std::abs(actual - expected));
        return std::isfinite(actual) && std::abs(actual - expected) < curveTolerance<T>;
    };
    for (int i = -50000; i <= 50000; ++i)
        if (!compare(T(i * .00037))) return false;
    for (T boundary : {T(-16), T(-1. / 128.), T(0), T(1. / 128.), T(16)})
        if (!compare(boundary)
            || !compare(std::nextafter(boundary, std::numeric_limits<T>::lowest()))
            || !compare(std::nextafter(boundary, std::numeric_limits<T>::max()))) return false;
    if (!compare(std::numeric_limits<T>::lowest()) || !compare(std::numeric_limits<T>::max())
        || curves->tick(0, std::numeric_limits<T>::infinity()) != T(0)
        || curves->tick(0, std::numeric_limits<T>::quiet_NaN()) != T(0)) return false;
    std::cout << sizeof(T) * 8 << "-bit symmetric table vs exact tanh, peak error " << peakError << '\n';
    return true;
}

template<class T>
bool bankContract(double rate, unsigned level, unsigned channels)
{
    using Frame = typename Bank<T>::Frame;
    static_assert(latency == 138 && unsigned(Model::symmetric) == 1);
    auto bank = std::make_unique<Bank<T>>();
    Settings settings;
    settings.level = level;
    auto& global = settings.regions[0];
    global.enabled = true;
    global.model = Model::symmetric;
    global.driveDb = 18.f;
    constexpr unsigned endOfSignal = 3200;
    constexpr unsigned freshSilence = 256;
    const auto source = [&](unsigned i)
    {
        if (i < freshSilence || i >= endOfSignal) return Frame{};
        return Frame{T(.55 * std::sin(i * .07)), channels == 2 ? T(.37 * std::cos(i * .09)) : T(0)};
    };

    for (auto scenario : {Scenario::wet, Scenario::dry, Scenario::unityHeld, Scenario::scaledHeld, Scenario::neutral})
    {
        const auto wet = scenario == Scenario::wet;
        settings.neutral = scenario == Scenario::neutral;
        global.mix = wet || settings.neutral ? 1.f : 0.f;
        settings.compensation = !wet && scenario != Scenario::dry;
        const auto heldDb = scenario == Scenario::unityHeld ? 0. : 6.;
        const auto scale = scenario == Scenario::scaledHeld ? std::pow(10., heldDb / 20.) : 1.;
        const auto drive = double(T(std::pow(10., global.driveDb / 20.)));
        bank->restoreGain(heldDb);
        bank->prepare(rate, settings);
        bool audible{};
        for (unsigned i = 0; i < endOfSignal + 1024; ++i)
        {
            const auto actual = bank->tick(source(i), channels, false);
            const auto dry = i < latency ? Frame{} : source(i - latency);
            for (unsigned channel = 0; channel < channels; ++channel)
            {
                if (!std::isfinite(actual[channel])) return false;
                if (!wet && actual[channel] != T(double(dry[channel]) * scale)) return false;
                if (wet && (i < freshSilence || i >= endOfSignal + 768) && actual[channel] != T(0)) return false;
                if (wet && i >= 2800 && i < endOfSignal)
                {
                    audible |= std::abs(actual[channel] - dry[channel]) > T(.02);
                    if (level == 0)
                    {
                        const auto expected = std::tanh(double(dry[channel]) * drive) / drive;
                        if (std::abs(double(actual[channel]) - expected) >= 2. * curveTolerance<T>) return false;
                    }
                }
            }
        }
        if (wet && !audible) return false;
        if (bank->held() != heldDb || bank->activeLevel() != level) return false;
    }
    return true;
}

template<class T>
bool run()
{
    if (!exactCurve<T>())
    {
        std::cerr << "Exact tanh curve reference failed at " << sizeof(T) * 8 << " bits\n";
        return false;
    }
    for (double rate : {44100., 48000., 96000.})
        for (unsigned level = 0; level < 6; ++level)
            for (unsigned channels : {1u, 2u})
                if (!bankContract<T>(rate, level, channels))
                {
                    std::cerr << "Phase 7C bank contract failed at " << rate << " Hz, level " << level
                              << ", " << channels << " channels, " << sizeof(T) * 8 << " bits\n";
                    return false;
                }
    return true;
}

bool coherentReference()
{
    constexpr double turn = 2. * std::numbers::pi;
    constexpr unsigned period = 48; // 1 kHz spacing at 48 kHz.
    constexpr unsigned fundamental = 17;
    constexpr unsigned fold = 3;   // Third harmonic at 51 kHz folds to 3 kHz at 1x.
    const auto drive = std::pow(10., 18. / 20.);
    const auto excitation = [&](double position) { return .27 * std::sin(turn * fundamental * position / period); };
    using Bin = std::complex<double>;
    using Projection = std::array<Bin, 2>;
    const auto add = [&](Projection& bins, double sample, double position)
    {
        bins[0] += sample * std::polar(1., -turn * fundamental * position / period);
        bins[1] += sample * std::polar(1., -turn * fold * position / period);
    };
    const auto exact = [&](unsigned factor)
    {
        Projection bins{};
        const auto count = period * factor;
        for (unsigned i = 0; i < count; ++i)
        {
            const auto position = double(i) / factor;
            add(bins, std::tanh(excitation(position) * drive) / drive, position);
        }
        for (auto& bin : bins) bin *= 2. / count;
        return bins;
    };
    const auto reference64 = exact(64);
    const auto reference128 = exact(128);
    const auto reference256 = exact(256);
    const auto sampled = exact(1);
    // Two refinement steps must agree on both bins in this coherent fixture.
    constexpr double convergenceLimit = 3.162277660168379e-6; // -110 dBFS.
    for (unsigned bin = 0; bin < sampled.size(); ++bin)
        if (std::abs(reference64[bin] - reference128[bin]) >= convergenceLimit
            || std::abs(reference128[bin] - reference256[bin]) >= convergenceLimit) return false;
    if (std::abs(reference256[0]) < .02 || std::abs(reference256[1]) >= convergenceLimit
        || std::abs(sampled[1]) <= .005) return false;

    auto bank = std::make_unique<Bank<double>>();
    Settings settings;
    settings.regions[0].enabled = true;
    settings.regions[0].driveDb = 18.f;
    const auto render = [&](unsigned level)
    {
        constexpr unsigned start = 4800;
        constexpr unsigned count = 4800;
        settings.level = level;
        bank->prepare(48000., settings);
        Projection bins{};
        for (unsigned i = 0; i < start + count; ++i)
        {
            const auto sample = bank->tick({excitation(i), 0.}, 1, false)[0];
            if (i >= start) add(bins, sample, i - latency);
        }
        for (auto& bin : bins) bin *= 2. / count;
        return bins;
    };
    const auto one = render(0);
    const auto high = render(5);
    std::cout << "Coherent wanted 17 kHz and folded 3 kHz peak: 1x " << std::abs(one[0]) << '/'
              << std::abs(one[1]) << ", 32x " << std::abs(high[0]) << '/' << std::abs(high[1]) << '\n';
    // A peak projection can bound the time-domain approximation error by twice its absolute bound.
    const auto projectionError = 4. * curveTolerance<double>;
    return std::abs(one[0] - sampled[0]) < projectionError
        && std::abs(one[1] - sampled[1]) < projectionError
        && std::abs(high[0]) > .02 && std::abs(high[1]) < std::abs(one[1]) * .01;
}
}

int main()
{
    if (!run<float>() || !run<double>()) return 1;
    std::cout << "72 bank configurations checked for dry, held gain, Neutral and wet recovery\n";
    if (!coherentReference())
    {
        std::cerr << "Coherent wanted harmonic or folded-bin reference failed\n";
        return 2;
    }
}
