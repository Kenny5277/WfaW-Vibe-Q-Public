#include "ThresholdLearn.h"
#include <iostream>
#include <stdexcept>

namespace {
using namespace wfaw;
void require(bool passed, const char* message)
{
    if (!passed) throw std::runtime_error(message);
}

double measure(double rate, unsigned channels, dsp::BandTarget band, double signalHz,
               double amplitude, bool partitioned, bool sparse = false)
{
    dsp::EqEngine engine;
    dsp::EqTargets setup;
    setup.bands[0] = band;
    setup.bands[1] = {true, true, {dsp::FilterShape::bell, 8100, 20, 1}};
    require(engine.prepare(rate, channels, setup), "learn engine prepare");
    learn::Capture learn;
    const auto ticket = learn.start(0);
    require(learn.beginBlock(ticket, rate), "learn capture startup");
    std::array<double, 512> left{}, right{};
    double* data[]{left.data(), right.data()};
    std::size_t sample = 0;
    while (!learn.result(ticket))
    {
        const auto count = std::min(partitioned ? 109 + sample % 403 : 512, learn.untilReading());
        for (std::size_t n = 0; n < count; ++n, ++sample)
        {
            const double seconds = sample / rate;
            left[n] = (sparse && seconds < 1.15 ? 0. : amplitude)
                * std::sin(2. * std::numbers::pi * signalHz * seconds);
            right[n] = band.placement == routing::Placement::side ? -left[n] : left[n];
        }
        require(engine.process(data, channels, count), "learn engine processing");
        learn.advance(count, engine, true);
    }
    const auto result = learn::threshold(*learn.result(ticket));
    require(sample == static_cast<std::size_t>(std::llround(rate * 2.)), "capture duration");
    const auto next = learn.start(0);
    require(!learn.result(ticket) && !learn.result(next), "stale capture after supersession");
    learn.cancel(next);
    require(!learn.claim(next), "canceled ticket could commit");
    return result.value_or(-1000.);
}
}

int main()
{
    try
    {
        learn::Statistics samples;
        for (int i = 0; i < 200; ++i)
            samples.add(i < 49 ? .01 : std::numeric_limits<double>::quiet_NaN());
        require(!learn::threshold(samples.mean()), "insufficient or invalid readings");
        for (const double rate : {44100., 48000., 96000.})
        {
            for (const auto placement : {routing::Placement::stereo, routing::Placement::left,
                                        routing::Placement::right, routing::Placement::mid, routing::Placement::side})
            {
                dsp::BandTarget band{true, true, {dsp::FilterShape::bell, 1000, 0, 2},
                                     placement, {true, -8, -24, 10, 100}};
                const auto normal = measure(rate, 2, band, 1000, .1, false);
                require(normal == measure(rate, 2, band, 1000, .1, true), "partition changed Learn");
                band.spec.gainDb = 12.;
                const auto loud = measure(rate, 2, band, 1000, .2, true);
                require(std::abs(loud - normal - 20. * std::log10(2.)) < 1e-5, "input level or static gain calibration");
                require(measure(rate, 2, band, 1000, 0., true) == -1000., "silence qualified");
                require(measure(rate, 2, band, 1000, .1, true, true) > normal - 2., "sparse signal too diluted");
                require(learn::eligible(band, 1) == routing::monoActive(placement), "mono eligibility");
            }
            for (const auto shape : {dsp::FilterShape::lowShelf, dsp::FilterShape::highShelf})
            {
                const dsp::BandTarget band{true, true, {shape, 1000, 0, 1},
                    routing::Placement::mid, {true, -8, -24, 10, 100}};
                const bool low = shape == dsp::FilterShape::lowShelf;
                const auto pass = measure(rate, 1, band, low ? 200 : 5000, .2, true);
                const auto reject = measure(rate, 1, band, low ? 5000 : 200, .2, true);
                require(pass > reject + 15., "shelf Learn selectivity");
            }
            const dsp::BandTarget bass{true, true, {dsp::FilterShape::bell, 30, 0, 24},
                                      routing::Placement::mid, {true, -8, -24, 10, 100}};
            require(measure(rate, 1, bass, 30, .2, true) > measure(rate, 1, bass, 60, .2, true) + 10.,
                    "low-frequency Bell Learn selectivity");
            require(measure(rate, 1, bass, 30, 1e-7, true) == -1000., "very quiet signal qualified");
        }
        std::cout << "Phase 5D threshold capture boundaries, level shifts, routing, sparse activity and selectivity passed\n";
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
