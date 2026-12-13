#include "EqEngine.h"

#include <fstream>
#include <iostream>

namespace {
using namespace wfaw;

template<class Sample>
bool render(std::ofstream& output, double rate, unsigned channels, bool dynamic, bool external)
{
    dsp::EqTargets targets;
    for (unsigned i = 0; i < dsp::bandCount; ++i)
        targets.bands[i] = {true, i % 4 != 0, {dsp::FilterShape(i % 5), 43. + i * 371.,
                            i % 2 ? 3. : -4., 1. + i % 4},
                            routing::Placement(i % 5), {dynamic, i % 2 ? -7. : 9., -55., 2., 51.}};
    if (external)
        for (auto& band : targets.bands) band.detectorSource = dsp::DetectorSource::external;
    dsp::EqEngine engine;
    gain::OutputGain trim;
    gain::AutoGainStage correction;
    if (!engine.prepare(rate, channels, targets) || !trim.prepare(rate, 3.5) || !correction.prepare(rate, -2.))
        return false;
    std::array<std::array<Sample, 512>, 2> data{};
    std::array<std::array<Sample, 512>, 2> auxiliary{};
    Sample* frames[]{data[0].data(), data[1].data()};
    std::size_t sample = 0;
    for (unsigned block = 0; block < 60; ++block)
    {
        const auto count = 1u + 71u * block % data[0].size();
        if (block % 3 == 0)
        {
            auto& target = targets.bands[block % dsp::bandCount];
            target.spec.frequencyHz = 80. + block * 53.;
            target.spec.gainDb = double(block) * .2 - 7.;
            target.spec.shape = dsp::FilterShape((block + 1) % 5);
            target.placement = routing::Placement((block + 2) % 5);
            target.dynamics.rangeDb = block % 2 ? -15. : 13.;
            target.enabled = !target.enabled;
            targets.bypass = block % 9 == 0;
            if (!engine.setTargets(targets)) return false;
            trim.setTarget(.25 * double(block) - 5.);
            correction.setTarget(.1 * double(block) - 3.);
        }
        for (std::size_t i = 0; i < count; ++i, ++sample)
        {
            const auto time = double(sample) / rate;
            constexpr auto tau = 2. * std::numbers::pi;
            data[0][i] = Sample(.22 * std::sin(tau * 117. * time) + .09 * std::cos(tau * 3221. * time));
            data[1][i] = Sample(.16 * std::cos(tau * 951. * time) - .11 * std::sin(tau * 330. * time));
            if (external)
            {
                auxiliary[0][i] = Sample(.1 * std::sin(tau * 223. * time));
                auxiliary[1][i] = Sample(-.08 * std::cos(tau * 702. * time));
            }
        }
        const dsp::SidechainInput<Sample> sidechain = !external || block % 6 == 0 ? dsp::SidechainInput<Sample>{}
            : dsp::SidechainInput<Sample>{auxiliary[0].data(), block % 6 < 3 ? nullptr : auxiliary[1].data()};
        if (!engine.process(frames, channels, count, &trim, &correction, sidechain)) return false;
        for (unsigned channel = 0; channel < channels; ++channel)
            output.write(reinterpret_cast<const char*>(frames[channel]), static_cast<std::streamsize>(count * sizeof(Sample)));
    }
    return bool(output);
}
}

int main(int argc, char** argv)
{
    if (argc != 2 && argc != 3) return 1;
    std::ofstream output(argv[1], std::ios::binary);
    for (double rate : {44100., 48000., 96000.})
        for (unsigned channels : {1u, 2u})
            for (bool dynamic : {false, true})
                if (!render<float>(output, rate, channels, dynamic, argc == 3)
                    || !render<double>(output, rate, channels, dynamic, argc == 3))
                    return 1;
    output.close();
    return output ? 0 : 1;
}
