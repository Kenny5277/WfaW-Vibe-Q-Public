#include "SidechainState.h"
#include "ThresholdLearn.h"
#include <iostream>
#include <stdexcept>

namespace {
using namespace wfaw;
void require(bool condition, const char* message)
{
    if (!condition) throw std::runtime_error(message);
}

template<typename Sample>
void verify(double rate, unsigned mainChannels, unsigned auxChannels, routing::Placement placement)
{
    dsp::BandTarget band{true, true, {dsp::FilterShape::bell, 1000, 0, 6}, placement,
                         {true, -8, -40, 4, 50}, dsp::DetectorSource::external};
    dsp::EqTargets targets;
    targets.bands[0] = band;
    dsp::EqEngine effect, internal;
    require(effect.prepare(rate, mainChannels, targets), "external prepare");
    targets.bands[0].detectorSource = dsp::DetectorSource::internal;
    if (auxChannels == 1) targets.bands[0].placement = routing::Placement::stereo;
    require(internal.prepare(rate, auxChannels, targets), "reference prepare");
    constexpr std::size_t capacity = 257;
    std::array<Sample, capacity> left{}, right{}, keyL{}, keyR{}, refL{}, refR{};
    Sample* main[]{left.data(), right.data()};
    Sample* reference[]{refL.data(), refR.data()};
    dsp::SidechainInput<Sample> sidechain{keyL.data(), auxChannels == 2 ? keyR.data() : nullptr};
    std::size_t cursor = 0;
    for (unsigned block = 0; block < 160; ++block)
    {
        const auto count = 113u + block % 145u;
        for (unsigned i = 0; i < count; ++i, ++cursor)
        {
            const auto time = double(cursor) / rate;
            keyL[i] = refL[i] = static_cast<Sample>(.28 * std::sin(2 * std::numbers::pi * 1000 * time));
            keyR[i] = refR[i] = static_cast<Sample>(.16 * std::sin(2 * std::numbers::pi * 1000 * time + .65));
            left[i] = right[i] = 0; // external-only audio cannot leak into main
        }
        require(effect.process(main, mainChannels, count, nullptr, nullptr, sidechain)
                && internal.process(reference, auxChannels, count), "external processing");
        require(std::all_of(left.begin(), left.end(), [](auto value) { return value == 0; })
                && std::all_of(right.begin(), right.end(), [](auto value) { return value == 0; }), "sidechain leaked to main");
    }
    if (auxChannels == 1 && placement == routing::Placement::side)
        require(effect.dynamicDb(0) == 0. && effect.detectorDb(0) <= -200., "mono excited Side detector");
    else
    {
        require(std::abs(effect.detectorDb(0) - internal.detectorDb(0)) < 1e-10
                && std::abs(effect.dynamicDb(0) - internal.dynamicDb(0)) < 1e-10, "sidechain calibration differs");
        const auto externalThreshold = learn::threshold(effect.learningDetectorPower(0));
        const auto internalThreshold = learn::threshold(internal.learningDetectorPower(0));
        require(externalThreshold && internalThreshold && std::abs(*externalThreshold - *internalThreshold) < 1e-10,
                "equivalent detector powers produced different Learn thresholds");
    }
    const auto previous = effect.dynamicDb(0);
    left.fill(Sample(.1));
    right.fill(Sample(.1));
    require(effect.process(main, mainChannels, 1), "aux deactivation");
    require(std::abs(effect.dynamicDb(0) - previous) < .02 && effect.detectorDb(0) <= -200.,
            "aux deactivation kept stale detector or jumped in gain");
    for (int i = 0; i < 250; ++i)
    {
        left.fill(Sample(.1));
        right.fill(Sample(.1));
        require(effect.process(main, mainChannels, capacity), "missing sidechain");
    }
    require(std::abs(effect.dynamicDb(0)) < .001, "missing aux did not release");
}

void verifyState()
{
    state::Targets targets;
    auto& band = targets.eq.bands[0];
    band.present = true;
    band.dynamics.thresholdDb = -41.125;
    band.detectorSource = dsp::DetectorSource::external;
    const auto current = state7::encode(targets);
    require(current && current->size() == state6::size + 24, "schema 7 size");
    const auto restored = state7::decode(*current);
    require(restored && dsp::sameTarget(band, restored->eq.bands[0]), "schema 7 recall");
    const auto prior = state6::encode(targets);
    const auto migrated = state7::decode(*prior);
    require(migrated && migrated->eq.bands[0].detectorSource == dsp::DetectorSource::internal
            && migrated->eq.bands[0].dynamics.thresholdDb == -41.125, "schema 6 migration lost the learned threshold");
    auto malformed = *current;
    malformed[state6::size] = 2;
    require(!state7::decode(malformed), "invalid detector-source ordinal accepted");
}

void verifyMixedSources()
{
    constexpr double rate = 48000.;
    constexpr unsigned frames = 256;
    dsp::EqTargets setup;
    setup.bands[0] = {true, true, {dsp::FilterShape::bell, 30, 0, 24}, routing::Placement::stereo,
                      {true, -8, -38, 4, 50}, dsp::DetectorSource::external};
    setup.bands[1] = {true, true, {dsp::FilterShape::highShelf, 3000, 0, 1}, routing::Placement::mid,
                      {true, 6, -45, 4, 50}};
    dsp::EqEngine effect;
    require(effect.prepare(rate, 2, setup), "mixed source prepare");
    std::array<double, frames> left{}, right{}, key{};
    double* main[]{left.data(), right.data()};
    std::size_t sample = 0;
    const auto render = [&](unsigned blocks, double hz, bool burst)
    {
        double deepestCut = 0.;
        for (unsigned block = 0; block < blocks; ++block)
        {
            for (unsigned i = 0; i < frames; ++i, ++sample)
            {
                const double time = double(sample) / rate;
                left[i] = right[i] = .25 * std::sin(2. * std::numbers::pi * 6000. * time);
                const auto envelope = burst ? std::exp(-double(block * frames + i) / (.06 * rate)) : 1.;
                key[i] = .32 * envelope * std::sin(2. * std::numbers::pi * hz * time);
            }
            require(effect.process(main, 2, frames, nullptr, nullptr, {key.data(), nullptr}), "mixed source processing");
            deepestCut = std::min(deepestCut, effect.dynamicDb(0));
        }
        return deepestCut;
    };
    render(150, 60., false);
    const auto offFrequency = effect.detectorDb(0);
    const auto internalBoost = effect.dynamicDb(1);
    require(internalBoost > 5.9, "internal shelf did not boost");
    require(render(35, 30., true) < -2., "kick-like burst missed the external Bell");
    render(150, 30., false);
    require(effect.detectorDb(0) > offFrequency + 10. && effect.dynamicDb(0) < -7.5,
            "narrow external Bell lacked selectivity or cut");
    require(std::abs(effect.dynamicDb(1) - internalBoost) < .001, "external source changed the internal band's modulation");
    key.fill(std::numeric_limits<double>::quiet_NaN());
    for (unsigned i = 0; i < 150; ++i)
    {
        left.fill(.05); right.fill(.05);
        require(effect.process(main, 2, frames, nullptr, nullptr, {key.data(), nullptr}), "invalid key rejected main audio");
    }
    require(effect.stats().invalidInput == 0 && effect.stats().invalidSidechain == frames * 150
            && std::abs(effect.dynamicDb(0)) < .001, "invalid key poisoned detector or main histories");

    setup.bands[0].detectorSource = dsp::DetectorSource::internal;
    dsp::EqEngine silentBus, liveBus;
    require(silentBus.prepare(rate, 2, setup) && liveBus.prepare(rate, 2, setup), "all internal prepare");
    std::array<double, frames> referenceL{}, referenceR{};
    double* reference[]{referenceL.data(), referenceR.data()};
    for (unsigned block = 0; block < 60; ++block)
    {
        for (unsigned i = 0; i < frames; ++i, ++sample)
        {
            const auto time = double(sample) / rate;
            left[i] = referenceL[i] = .2 * std::sin(2. * std::numbers::pi * 30. * time);
            right[i] = referenceR[i] = .3 * std::sin(2. * std::numbers::pi * 6000. * time);
            key[i] = std::cos(2. * std::numbers::pi * 30. * time);
        }
        require(silentBus.process(reference, 2, frames)
                && liveBus.process(main, 2, frames, nullptr, nullptr, {key.data(), nullptr})
                && left == referenceL && right == referenceR, "active auxiliary changed the all-Internal audio path");
    }
}
}

int main()
{
    try
    {
        verifyState();
        verifyMixedSources();
        for (const double rate : {44100., 48000., 96000.})
            for (unsigned main : {1u, 2u})
                for (unsigned auxiliary : {1u, 2u})
                    for (auto placement : {routing::Placement::stereo, routing::Placement::left,
                                           routing::Placement::right, routing::Placement::mid, routing::Placement::side})
                    {
                        verify<float>(rate, main, auxiliary, placement);
                        verify<double>(rate, main, auxiliary, placement);
                    }
        std::cout << "120 external source calibration, Learn power, no leak and safe release cases passed\n";
    }
    catch (const std::exception& error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
