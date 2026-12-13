#include "SaturationBank.h"
#include <complex>
#include <iostream>
#include <memory>

namespace {
using namespace wfaw::saturation;
using wfaw::routing::Placement;
namespace tape = wfaw::tape;
constexpr auto tau = 2. * std::numbers::pi;

template<class T>
bool alignment()
{
    for (unsigned level = 0; level < wfaw::oversampling::levels; ++level)
    {
        const auto time = wfaw::oversampling::timing[level];
        wfaw::oversampling::Path<T> reference(level), adjusted(level, true);
        wfaw::oversampling::Delay<T, latency, 1> a, b;
        const auto correction = wfaw::oversampling::Path<T>::baseDelayReduction(level, true);
        T previous{}, peak{};
        unsigned peakAt{};
        for (unsigned i = 0; i < 870; ++i)
        {
            const auto v = i == 271 ? T(.125) : T(0);
            const auto direct = reference.tick(v, [](T x, unsigned) { return x; });
            const auto delayed = adjusted.tick(v, [&](T x, unsigned)
            {
                const auto p = previous;
                previous = x;
                return p;
            });
            const auto result = b.tick({delayed}, latency - time.latency - correction)[0];
            if (a.tick({direct}, latency - time.latency)[0] != result) return false;
            if (std::abs(result) > peak) { peak = std::abs(result); peakAt = i; }
        }
        if (peakAt != 271 + latency) return false;
    }
    return true;
}

template<class T>
bool stress()
{
    auto engine = std::make_unique<Bank<T>>();
    for (double rate : {44100., 48000., 96000., 192000., 384000.})
        for (unsigned level = 0; level < 6; ++level)
            for (auto model : {Model::tape8, Model::tape9})
                for (auto map : {tape::Mapping::tapeOnly, tape::Mapping::anchorC})
                {
                    Settings settings;
                    settings.level = level;
                    settings.regions[0] = {100, 2, 24, 1, model, Placement::stereo, true};
                    settings.regions[0].tapeOptions.mapping = map;
                    settings.regions[1] = {4500, 7, 24, .3f, model, Placement::side, true};
                    engine->prepare(rate, settings);
                    for (unsigned i = 0; i < 2000; ++i)
                    {
                        const auto v = i < 1024 ? T(0) : T(12. * std::sin(i * .21));
                        const auto input = i == 1200 ? std::numeric_limits<T>::infinity() : v;
                        const auto result = engine->tick({input, -v}, 2, false);
                        if (!std::isfinite(result[0]) || !std::isfinite(result[1])
                            || (i < 1024 && (result[0] != 0 || result[1] != 0))) return false;
                    }
                    settings.regions[0].enabled = false;
                    settings.regions[1].placement = Placement::right;
                    settings.regions[1].tapeOptions.architecture = tape::Architecture::native;
                    engine->select(settings);
                    for (unsigned i = 0; i < 3000; ++i)
                        if (!std::isfinite(engine->tick({T(.43), T(-.73)}, 2, false)[1])) return false;
                }
    return true;
}

struct Spectrum { double wanted{}, folded{}, fundamental{}, unselected{}, imd{}, peak{}, phase{}; };

Spectrum measure(Model model, unsigned level, tape::Architecture path, float center, float q,
                 float drive, bool clipped, bool twoTone, unsigned frequency, double amplitude = .25)
{
    auto engine = std::make_unique<Bank<double>>();
    Settings settings;
    settings.level = level;
    auto& region = settings.regions[center == 0 ? 0 : 1];
    region = {center > 0 ? center : 100.f, q, drive, 1, model, Placement::stereo, true};
    region.tapeOptions = {path, clipped ? tape::Mapping::anchorC : tape::Mapping::tapeOnly};
    engine->prepare(48000., settings);
    constexpr unsigned frames = 48000;
    const auto third = frequency * 3u;
    const auto foldedFrequency = third <= 24000 ? third : 48000 - third;
    std::array<std::complex<double>, 5> coefficients{};
    const std::array frequencies{frequency, foldedFrequency, 1370u, unsigned(std::abs(int(frequency * 2) - 1370)), third};
    double peak{};
    for (unsigned i = 0; i < frames + 6000; ++i)
    {
        const auto time = tau * i / 48000.;
        const auto x = amplitude * std::sin(time * frequency) + (twoTone ? .18 * std::sin(time * 1370) : 0.);
        const auto result = engine->tick({x, 0.}, 1, false)[0];
        if (i < 6000) continue;
        const auto phase = tau * (i - latency) / 48000.;
        peak = std::max(peak, std::abs(result));
        for (unsigned j = 0; j < frequencies.size(); ++j)
            if (frequencies[j] <= 24000) coefficients[j] += result * std::polar(1., -phase * frequencies[j]);
    }
    const auto bin = [&](unsigned index) { return 2. * std::abs(coefficients[index]) / frames; };
    return {bin(4), bin(1), bin(0), bin(2), bin(3), peak,
            std::arg(coefficients[0] * std::complex<double>{0., 1.})};
}

bool spectra()
{
    const auto native = measure(Model::tape9, 0, tape::Architecture::rateAware, 0, 2, 6, false, false, 9137);
    const auto aware = measure(Model::tape9, 4, tape::Architecture::rateAware, 0, 2, 6, false, false, 9137);
    const auto guarded = measure(Model::tape9, 4, tape::Architecture::guarded, 0, 2, 6, false, false, 9137);
    const auto quadratic = measure(Model::tape9, 4, tape::Architecture::quadratic, 0, 2, 6, false, false, 9137);
    if (!(native.folded > 1e-4 && aware.folded < native.folded && native.fundamental > 0.
          && aware.fundamental > 0. && std::abs(guarded.fundamental - quadratic.fundamental) > 1e-6)) return false;
    std::cout << "Tape9 9137 Hz +6 dB, gain dB native/rate-aware/guarded/quadratic: ";
    for (auto value : {native, aware, guarded, quadratic}) std::cout << 20. * std::log10(value.fundamental / .25) << ' ';
    std::cout << ", folded H3 native/aware: " << native.folded << '/' << aware.folded << '\n';
    const auto loud = measure(Model::tape9, 2, tape::Architecture::rateAware, 0, 2, 24, false, false, 12001, .95);
    const auto loudGuarded = measure(Model::tape9, 2, tape::Architecture::guarded, 0, 2, 24, false, false, 12001, .95);
    std::cout << "Tape9 bright loud input, original/guarded 4x fundamental: " << loud.fundamental << '/' << loudGuarded.fundamental << '\n';
    if (!(std::abs(loud.fundamental - loudGuarded.fundamental) > 1e-4)) return false;
    std::cout << "model,centrehz,q,clip,h3,other1370,imd,phase,peak\n";
    for (auto model : {Model::tape8, Model::tape9})
        for (unsigned center : {0, 100, 180, 1000, 4500, 9000})
            for (float q : {.7f, 8.f})
                for (bool clipped : {false, true})
                {
                    const auto value = measure(model, 2, tape::Architecture::rateAware,
                                               float(center), q, 12, clipped, true, center ? center : 100);
                    if (!(value.peak > .05 && value.peak < 1.5 && value.fundamental > .05)) return false;
                    std::cout << unsigned(model) << ',' << center << ',' << q << ',' << clipped << ','
                              << value.wanted << ',' << value.unselected << ',' << value.imd << ','
                              << value.phase << ',' << value.peak << '\n';
                }
    return true;
}

bool transient()
{
    auto engine = std::make_unique<Bank<double>>();
    constexpr unsigned end = 9200;
    std::array<double, 22000> guitar{};
    for (unsigned i = 2500; i < end; ++i)
    {
        const auto n = double(i - 2500);
        const auto decay = std::exp(-std::fmod(n, 1370.) / 240.);
        const auto level = i < 5400 ? .08 : .64;
        guitar[i] = level * decay * (.57 * std::sin(n * tau * 180. / 48000.)
            + .26 * std::sin(n * tau * 4500. / 48000.) + .13 * std::cos(n * tau * 927. / 48000.));
    }
    std::cout << "transient,model,centre,q,drive,map,quiet_rms,loud_rms,ringdown_samples\n";
    for (auto model : {Model::tape8, Model::tape9})
        for (auto center : {0, 180, 4500})
            for (float q : {.7f, 8.f})
                for (auto mapping : {tape::Mapping::tapeOnly, tape::Mapping::unityClip,
                                     tape::Mapping::proportional, tape::Mapping::tapeFirst})
                    for (float drive : {0.f, 12.f, 24.f})
                    {
                        Settings settings;
                        settings.level = 2;
                        auto& region = settings.regions[center ? 1 : 0];
                        region = {center ? float(center) : 180.f, q, drive, 1, model, Placement::stereo, true};
                        region.tapeOptions.mapping = mapping;
                        engine->prepare(48000., settings);
                        std::array<double, 2> error{};
                        std::array<unsigned, 2> count{};
                        unsigned lastTail{};
                        for (unsigned i = 0; i < guitar.size(); ++i)
                        {
                            const auto y = engine->tick({guitar[i], 0.}, 1, false)[0];
                            const auto dry = i < latency ? 0. : guitar[i - latency];
                            const auto residual = y - dry;
                            if (!std::isfinite(residual)) return false;
                            if (i >= end + latency)
                            {
                                if (std::abs(residual) > 1e-5) lastTail = i - end - latency;
                            }
                            else if (i >= 2500 + latency)
                            {
                                const auto bin = i < 5400 + latency ? 0u : 1u;
                                error[bin] += residual * residual;
                                ++count[bin];
                            }
                        }
                        std::cout << "transient," << unsigned(model) << ',' << center << ',' << q << ','
                                  << drive << ',' << unsigned(mapping) << ',' << std::sqrt(error[0] / count[0]) << ','
                                  << std::sqrt(error[1] / count[1]) << ',' << lastTail << '\n';
                    }
    return true;
}

bool matchRange()
{
    constexpr unsigned frames = 96000;
    Match match;
    match.prepare(48000.);
    match.arm();
    match.start();
    for (unsigned i = 0; i < frames; ++i)
    {
        const auto x = .4 * std::sin(i * .125);
        match.tick({x, x}, {std::pow(10., -27. / 20.) * x, std::pow(10., -27. / 20.) * x}, 2);
    }
    if (match.status != MatchStatus::matched || std::abs(match.held - 27.) > 1e-10) return false;
    match.start();
    for (unsigned i = 0; i < frames; ++i)
    {
        const auto x = .4 * std::sin(i * .125);
        match.tick({x, x}, {.01 * x, .01 * x}, 2);
    }
    if (match.status != MatchStatus::limited || match.held != 30.) return false;
    match.start();
    for (unsigned i = 0; i < frames; ++i) match.tick({1e-9, 0}, {1e-10, 0}, 1);
    if (match.status != MatchStatus::insufficient || match.held != 30.) return false;
    match.start();
    match.tick({std::numeric_limits<double>::quiet_NaN(), 0}, {.1, 0}, 1);
    if (match.status != MatchStatus::invalidData || match.held != 30.) return false;
    match.start();
    for (unsigned i = 0; i < frames; ++i)
    {
        const auto x = .015 * std::sin(i * .125);
        match.tick({x, 0.}, {100. * x, 0.}, 1);
    }
    return match.status == MatchStatus::limited && match.held == -30.;
}

bool preparedNeutral()
{
    auto engine = std::make_unique<Bank<double>>();
    Settings settings;
    settings.level = 3;
    settings.neutral = settings.compensation = true;
    settings.regions[0] = {100, 2, 24, 1, Model::tape9, Placement::stereo, true};
    engine->restoreGain(30.);
    engine->prepare(384000., settings);
    for (unsigned i = 0; i < 4600; ++i)
    {
        const auto sample = [](unsigned n) { return .35 * std::sin(n * .039) + .21 * std::cos(n * .12); };
        const auto result = engine->tick({sample(i), -sample(i)}, 2, false);
        const auto delayed = i < latency ? 0. : sample(i - latency);
        if (result[0] != delayed || result[1] != -delayed) return false;
    }
    return true;
}
}

int main(int argc, char**)
{
    if (!alignment<float>() || !alignment<double>()) { std::cerr << "Clipper padding failed\n"; return 1; }
    if (!stress<float>() || !stress<double>()) { std::cerr << "Tape stress failed\n"; return 2; }
    if (!matchRange()) { std::cerr << "Held Match range failed\n"; return 3; }
    if (!preparedNeutral()) { std::cerr << "Prepared Neutral ramp leaked an active tape branch\n"; return 5; }
    if (argc == 1 && (!spectra() || !transient())) { std::cerr << "Tape spectrum or transient fixture failed\n"; return 4; }
    std::cout << "Delayed dry, clip absorption, multiple regions, 240 stress rows and held Match passed\n";
}
