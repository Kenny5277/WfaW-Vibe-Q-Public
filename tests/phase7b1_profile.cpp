#include "TapePerformanceFixtures.h"
#include <chrono>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <memory>
#include <string_view>
#include <xmmintrin.h>

namespace {
using namespace wfaw;
using namespace wfaw::tape_performance;
constexpr unsigned repeats = 63;
volatile double sink{};

void selectOptimized(saturation::Settings& settings, bool enabled)
{
#if WFAW_OPTIMIZED_PROFILE
    if (enabled)
        for (auto& region : settings.regions)
            if (saturation::airwindows(region.model) && region.tapeOptions.architecture == tape::Architecture::rateAware)
                region.tapeOptions.architecture = tape::Architecture::optimized;
#else
    (void) settings;
    (void) enabled;
#endif
}

template<class Callback>
void timed(Callback callback, unsigned frames, double rate)
{
    std::array<double, repeats> measurements{};
    const auto warm = (4000 + frames - 1) / frames;
    double sum{};
    unsigned missed{};
    for (unsigned block = 0; block < warm + repeats; ++block)
    {
        const auto begin = std::chrono::steady_clock::now();
        const auto value = callback(block);
        const auto elapsed = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - begin).count();
        sink = value;
        if (block < warm) continue;
        measurements[block - warm] = elapsed;
        sum += elapsed;
        missed += elapsed > frames * 1.e6 / rate;
    }
    std::ranges::sort(measurements);
    std::cout << sum / repeats << ',' << measurements[repeats / 2] << ',' << measurements[59]
              << ',' << measurements.back() << ',' << missed << ',' << repeats << '\n';
}

template<class T>
void bankRow(saturation::Settings settings, unsigned count, unsigned source, unsigned frames, double rate,
             unsigned channels, bool move, const char* name, bool optimized, bool requestMatch = false)
{
    selectOptimized(settings, optimized);
    auto bank = std::make_unique<saturation::Bank<T>>();
    bank->restoreGain(2.15);
    bank->prepare(rate, settings);
    if (requestMatch) bank->requestMatch();
    std::array<std::array<T, 2>, 16384> audio{};
    for (unsigned n = 0; n < audio.size(); ++n)
        audio[n] = {T(signal(n, 0, source)), channels == 1 ? T(0) : T(signal(n, 1, source))};
    std::cout << name << ',' << sizeof(T) * 8 << ',' << channels << ',' << rate << ',' << frames << ',' << count
              << ',' << (1u << settings.level) << ',' << source << ',' << move << ',';
    timed([&](unsigned block)
    {
        if (move)
        {
            for (unsigned region = 0; region < count; ++region)
            {
                auto& slot = settings.regions[region];
                slot.frequency = 100.f + 345.f * region + float((block * 173) % 6910);
                slot.q = .65f + .2f * ((region + block) % 29);
                slot.mix = float((region + block) % 11) * .1f;
                slot.driveDb = 6.f + float((region + block) % 24);
                if (block % 17 == 0) slot.enabled = !slot.enabled;
                if (block % 23 == 0 && region > 0) slot.placement = routing::Placement(1 + (region + block) % 4);
            }
            bank->select(settings);
        }
        std::array<T, 2> output{};
        for (unsigned frame = 0; frame < frames; ++frame)
            output = bank->tick(audio[(block * frames + frame) & (audio.size() - 1)], channels, true);
        return double(output[0]) + output[1];
    }, frames, rate);
}

void components(bool optimized)
{
    constexpr unsigned frames = 128, level = 2, factor = 4;
    std::array<double, 16384> audio{};
    for (unsigned n = 0; n < audio.size(); ++n) audio[n] = signal(n, 0, 3);
    const auto component = [&](const char* name, unsigned samplesPerFrame, auto operation)
    {
        std::cout << name << ",64,1,48000,128,1,4,3,0,";
        timed([&](unsigned block)
        {
            double result{};
            for (unsigned n = 0; n < frames * samplesPerFrame; ++n)
                result += operation(audio[(block * frames + n) & (audio.size() - 1)]);
            return result;
        }, frames, 48000.);
    };
    oversampling::Path<double> path(level, true);
    component("fir-identity", 1, [&](double x) { return path.tick(x, [](double v, unsigned){ return v; }); });
    for (int model : {8, 9})
    {
        tape::Lane lane;
        saturation::Settings settings;
        settings.regions[0].model = saturation::Model::tape8;
        selectOptimized(settings, optimized);
        lane.prepare(model, 48000., factor, settings.regions[0].tapeOptions.architecture, 0., 0., tape::seeds[0]);
        const auto gains = tape::gains(18., tape::Mapping::tapeFirst);
        component(model == 8 ? "tape8-lane" : "tape9-lane", factor, [&](double x) { return lane.tick(x, gains, true); });
    }
    saturation::Extraction extraction;
    extraction.set(3390, 1, 48000);
    component("tpt", 1, [&](double x) { return extraction.tick(x); });
    oversampling::Delay<double, saturation::latency, 1> delay;
    saturation::DcBlock dc;
    const auto pole = std::exp(-2. * std::numbers::pi * 5. / 48000.);
    component("dc-delay", 1, [&](double x) { return delay.tick({dc.tick(x, pole)}, saturation::latency)[0]; });
    component("dubly-law", 2 * factor, [](double x)
    {
        const auto magnitude = std::abs(x);
        return magnitude / (std::log1p(255. * magnitude) / 2.40823996531);
    });
    component("tape8-trig", factor, [](double x)
    {
        return std::sin(x) + std::cos(std::abs(x) * 1.57079633);
    });
}

template<class T>
void scenarios(bool full, bool optimized)
{
    for (unsigned source : {0, 1, 2, 3, 4})
        for (unsigned count : {0, 1, 2, 3})
        {
            auto settings = ownerThreeStage();
            for (unsigned i = count; i < 3; ++i) settings.regions[i].enabled = false;
            bankRow<T>(settings, count, source, 128, 48000., 2, false, "owner", optimized);
        }
    auto settings = ownerThreeStage();
    bankRow<T>(settings, 3, 3, 128, 48000., 2, true, "owner", optimized);
    bankRow<T>(settings, 3, 3, 128, 48000., 2, false, "match-capture", optimized, true);
    settings.compensation = false;
    bankRow<T>(settings, 3, 3, 128, 48000., 2, false, "compensation-off", optimized);
    settings.compensation = true;
    for (auto& region : settings.regions) region.mix = 0;
    bankRow<T>(settings, 3, 3, 128, 48000., 2, false, "mix-zero", optimized);
    if (!full) return;
    for (unsigned count : {0, 1, 2, 3, 5, 9})
        for (unsigned level = 0; level < 6; ++level)
            for (unsigned frames : {32, 128, 512})
                for (auto mode : {saturation::Model::tape8, saturation::Model::tape9, saturation::Model::neutral})
                {
                    if (count == 0 && mode != saturation::Model::neutral) continue;
                    auto mix = ownerThreeStage(level);
                    for (unsigned i = 0; i < saturation::regionCount; ++i)
                    {
                        mix.regions[i].enabled = i < count;
                        if (i > 2) mix.regions[i].frequency = 380.f * i;
                        if (mode != saturation::Model::neutral) mix.regions[i].model = mode;
                        else if (i > 2) mix.regions[i].model = i % 2 ? saturation::Model::tape9 : saturation::Model::tape8;
                    }
                    bankRow<T>(mix, count, 3, frames, 48000., 2, false,
                        mode == saturation::Model::tape8 ? "tape8" : mode == saturation::Model::tape9 ? "tape9" : "mixed", optimized);
                }
    for (double rate : {44100., 96000.})
        for (unsigned channels : {1u, 2u})
            bankRow<T>(ownerThreeStage(), 3, 3, 128, rate, channels, true, "rate-and-motion", optimized);
}

template<class T>
bool render(std::ostream& output, bool optimized)
{
    auto bank = std::make_unique<saturation::Bank<T>>();
    for (double rate : {44100., 48000., 96000., 192000., 384000.})
        for (unsigned level = 0; level < 6; ++level)
            for (unsigned channels : {1u, 2u})
                for (auto mapping : {tape::Mapping::tapeOnly, tape::Mapping::tapeFirst, tape::Mapping::anchorC})
                {
                    auto settings = ownerThreeStage(level);
                    settings.regions[0].tapeOptions.mapping = mapping;
                    settings.regions[1].tapeOptions.mapping = mapping;
                    settings.regions[2].tapeOptions.mapping = mapping;
                    settings.regions[3] = {185, 3, 10, .7f, saturation::Model::biased, routing::Placement::stereo, true};
                    selectOptimized(settings, optimized);
                    bank->restoreGain(2.15);
                    bank->prepare(rate, settings);
                    for (unsigned n = 0; n < 8000; ++n)
                    {
                        if (n >= 1600 && n < 3400 && n % 17 == 0)
                        {
                            settings.regions[1].frequency = 300.f + float(n - 1600) * 2.4f;
                            settings.regions[1].q = .6f + .003f * (n - 1600);
                            settings.regions[1].driveDb = 12.f + .007f * (n - 1600);
                            settings.regions[1].mix = .35f + .00025f * (n - 1600);
                            bank->select(settings);
                        }
                        if (n == 3400 || n == 5900)
                        {
                            settings.regions[1].placement = n == 3400 ? routing::Placement::side : routing::Placement::stereo;
                            settings.regions[2].model = n == 3400 ? saturation::Model::tape9 : saturation::Model::tape8;
                            settings.regions[0].mix = n == 3400 ? 0.f : 1.f;
                            settings.regions[2].tapeOptions.architecture = n == 3400 ? tape::Architecture::native
                                : tape::Architecture::quadratic;
                            bank->select(settings);
                        }
                        const auto x = [&](unsigned channel)
                        {
                            if (n < 650 || n >= 6900) return T(0);
                            if (n == 4101 && channel == 0) return std::numeric_limits<T>::infinity();
                            if (n >= 4900 && n < 5400) return T(signal(n, channel, 2));
                            return T(signal(n, channel, n < 2000 ? 3 : 0));
                        };
                        const auto frame = bank->tick({x(0), channels == 1 ? T(0) : x(1)}, channels, true);
                        if (!std::isfinite(frame[0]) || !std::isfinite(frame[1])) return false;
                        output.write(reinterpret_cast<const char*>(frame.data()), sizeof(frame));
                    }
                }
    return bool(output);
}

bool mathOracle()
{
#if WFAW_OPTIMIZED_PROFILE
    auto ratioError = 0., sineError = 0., cosineError = 0.;
    for (unsigned i = 0; i <= 262144; ++i)
    {
        const auto x = double(i) / 262144;
        const auto magnitude = x * x * x;
        const auto theta = 1.57079633 * x;
        ratioError = std::max(ratioError, std::abs(tape::detail::dublyTransfer().tick(magnitude)
            - tape::detail::DublyTransfer::exact(magnitude)));
        sineError = std::max(sineError, std::abs(tape::detail::tapeSine(theta) - std::sin(theta)));
        cosineError = std::max(cosineError, std::abs(tape::detail::tapeOneMinusCosine(theta) - (1. - std::cos(theta))));
    }
    std::cout << "Dubly magnitude maximum error " << ratioError << "\nSine maximum error " << sineError
              << "\nOne-minus-cosine maximum error " << cosineError << '\n';
    return ratioError <= 2e-13 && sineError <= 5e-16 && cosineError <= 5e-16;
#else
    return true;
#endif
}
}

int main(int argc, char** argv)
{
    const auto option = argc >= 2 ? std::string_view(argv[1]) : std::string_view{};
    const auto full = option == "--full" || option == "--optimized-full";
    const auto optimized = option == "--optimized" || option == "--optimized-full" || option == "--render-optimized";
    const auto originalFlags = _mm_getcsr();
    _mm_setcsr(originalFlags | 0x8040u);
    if (option == "--math") return mathOracle() ? 0 : 1;
    if (argc == 3 && (option == "--render" || option == "--render-optimized"))
    {
        std::ofstream output(argv[2], std::ios::binary);
        const auto qualified = output && render<float>(output, optimized) && render<double>(output, optimized);
        _mm_setcsr(originalFlags);
        return qualified ? 0 : 1;
    }
    std::cout << std::setprecision(10)
              << "scenario,bits,channels,rate,frames,branches,factor,source,moving,mean_us,median_us,p95_us,max_us,misses,samples\n";
    components(optimized);
    scenarios<float>(full, optimized);
    scenarios<double>(full, optimized);
    _mm_setcsr(originalFlags);
}
