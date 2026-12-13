#include "AuditionMonitor.h"
#include "SpectrumAnalyzer.h"

#include <iostream>
#include <memory>
#include <stdexcept>

namespace {
using namespace wfaw;
using routing::Placement;
constexpr double rate = 48000.;
constexpr auto tau = 2. * std::numbers::pi_v<double>;

void require(bool condition, const char* message)
{
    if (!condition) throw std::runtime_error(message);
}

template<class Sample>
void auditionProjection(unsigned input, unsigned output, Placement placement)
{
    constexpr std::size_t frames = 480;
    using Monitor = audition::Monitor<Sample, frames>;
    Monitor monitor;
    require(monitor.prepare(rate, output), "prepare external monitor");
    const bool available = input == 2 || placement != Placement::side;
    require(monitor.setExternalTarget(input, output, 1000., 8., placement) == available, "audition source availability");
    std::array<Sample, frames> left{}, right{}, scL{}, scR{};
    Sample* data[]{left.data(), right.data()};
    const dsp::SidechainInput<Sample> aux{scL.data(), input == 2 ? scR.data() : nullptr};
    using Pair = routing::Pair;
    const Pair amplitude{.2, input == 2 ? -.1 : .2};
    Pair projected = routing::applyProjection(routing::projection(placement), {}, amplitude);
    if (output == 1)
    {
        double mono = .5 * (projected.l + projected.r);
        if (placement == Placement::left) mono = amplitude.l;
        if (placement == Placement::right) mono = amplitude.r;
        if (placement == Placement::side) mono = .5 * (amplitude.l - amplitude.r);
        projected = {mono, 0.};
    }
    double phase = 0.;
    for (unsigned block = 0; block < 30; ++block)
    {
        for (std::size_t i = 0; i < frames; ++i, phase += 1.)
        {
            const auto time = phase / rate;
            scL[i] = static_cast<Sample>(amplitude.l * std::sin(tau * 1000. * time) + .05 * std::sin(tau * 8000. * time));
            scR[i] = static_cast<Sample>(amplitude.r * std::sin(tau * 1000. * time) + .07 * std::sin(tau * 8000. * time));
        }
        const auto copyL = scL, copyR = scR;
        const auto result = monitor.run(data, output, frames, [&] { left.fill(0); right.fill(0); }, aux);
        if (result != (available ? Monitor::Result::audition : Monitor::Result::normal))
        {
            std::cerr << "External audition input=" << input << " output=" << output
                      << " placement=" << static_cast<int>(placement) << " sampleBytes=" << sizeof(Sample)
                      << " block=" << block << " result=" << static_cast<int>(result)
                      << " requested=" << available << " active=" << monitor.active() << '\n';
            throw std::runtime_error("external audition lifecycle");
        }
        require(scL == copyL && scR == copyR, "monitor changed raw aux input");
    }
    const auto test = [&](const auto& audio, double expected, const char* channel)
    {
        double at1000 = 0., at8000 = 0., power = 0.;
        for (std::size_t i = 0; i < frames; ++i)
        {
            at1000 += audio[i] * std::sin(tau * 1000. * i / rate);
            at8000 += audio[i] * std::sin(tau * 8000. * i / rate);
            power += audio[i] * audio[i];
        }
        if (available)
        {
            const auto peak = 2. * at1000 / frames, offBand = 2. * at8000 / frames;
            if (std::abs(peak - expected) >= .0003 || std::abs(offBand) >= .001)
            {
                std::cerr << "External audition input=" << input << " output=" << output
                          << " placement=" << static_cast<int>(placement) << " sampleBytes=" << sizeof(Sample)
                          << " channel=" << channel << " expected=" << expected << " center=" << peak
                          << " offBand=" << offBand << '\n';
                throw std::runtime_error("external monitor projection or frequency selectivity");
            }
        }
        else
            require(power == 0., "unsupported mono side audition produced output");
    };
    test(left, projected.l, "left");
    if (output == 2) test(right, projected.r, "right");
    require(monitor.setTarget(false), "monitor release");
    monitor.run(data, output, frames, [&] { left.fill(Sample(.012)); right.fill(Sample(-.017)); }, aux);
    require(!monitor.active() && left.back() == Sample(.012), "monitor did not return smoothly to normal at 10 ms");
}

void spectrum()
{
    constexpr std::size_t frames = 1024, transformSize = 8192, targetBin = 253;
    auto ring = std::make_unique<analysis::TapRing<>>();
    auto analyzer = std::make_unique<analysis::SpectrumAnalyzer<>>(false);
    std::array<analysis::TapFrame, frames> captured{};
    std::array<double, frames> tone{}, other{};
    auto process = [&](std::size_t block, unsigned channels, bool silent)
    {
        for (std::size_t n = 0; n < frames; ++n)
        {
            tone[n] = silent ? 0. : .25 * std::sin(tau * targetBin * (block * frames + n) / transformSize);
            other[n] = channels == 1 ? -tone[n] : 0.;
        }
        const double* pointers[]{tone.data(), other.data()};
        ring->captureInput(pointers, channels, frames, rate);
        const auto count = ring->pop(captured);
        for (std::size_t i = 0; i < count; ++i) analyzer->feed(captured[i]);
        return count;
    };
    require(process(0, 1, false) == 0, "SC captured while off");
    ring->setCapture(true);
    for (std::size_t block = 0; block < 8; ++block)
        require(process(block, 1, false) == frames, "SC mono frames");
    const auto& spectrum = analyzer->snapshot();
    require(spectrum.valid && std::max_element(spectrum.pre.begin(), spectrum.pre.end()) - spectrum.pre.begin() == targetBin
        && std::abs(spectrum.pre[targetBin] - .0625) < 1e-8 && spectrum.post[targetBin] == 0., "mono calibrated SC peak");
    const auto source = spectrum.stream;
    ring->invalidate();
    require(ring->currentStream() != source, "SC stale stream remained current");
    process(8, 2, false);
    require(!spectrum.valid, "SC retained the old spectrum after a layout change");
    for (std::size_t block = 9; block < 16; ++block) process(block, 2, false);
    require(spectrum.valid && std::abs(spectrum.pre[targetBin] - .03125) < 1e-8, "SC stereo mean power");
    for (std::size_t block = 16; block < 60; ++block) process(block, 2, true);
    require(spectrum.valid && spectrum.pre[targetBin] < .003 && spectrum.pre[targetBin] > 0., "SC silent-bus release behavior");
    ring->setCapture(false);
    require(process(60, 2, false) == 0, "SC capture continued while disabled");
}
}

int main()
{
    try
    {
        for (unsigned input : {1u, 2u})
            for (unsigned output : {1u, 2u})
                for (auto placement : {Placement::stereo, Placement::left, Placement::right, Placement::mid, Placement::side})
                {
                    auditionProjection<float>(input, output, placement);
                    auditionProjection<double>(input, output, placement);
                }
        spectrum();
        std::cout << "40 external audition projections and calibrated SC peak, stereo mean, decay and generation passed\n";
    }
    catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
