#include "Oversampling.h"
#include <juce_dsp/juce_dsp.h>
#include <chrono>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <vector>

namespace {
using namespace wfaw::oversampling;
constexpr int blockSize = 128, period = 1024, repetitions = 12, impulseSize = 4096;
constexpr const char* names[]{"custom", "juce-fir-stock", "juce-iir-stock", "juce-fir-tailored", "juce-iir-tailored"};
enum class Shape { linear, soft, asym, clip };

template<class T>
T apply(T x, Shape shape) noexcept
{
    switch (shape)
    {
        case Shape::linear: return x;
        case Shape::soft: return std::tanh(T(16) * x);
        case Shape::asym: return std::tanh(T(16) * x + T(.35)) - std::tanh(T(.35));
        case Shape::clip: return std::clamp(T(16) * x, T(-1), T(1));
    }
    return x;
}

template<class T>
struct Candidate
{
    using Juce = juce::dsp::Oversampling<T>;

    Candidate(unsigned kind, unsigned level)
        : custom{Path<T>(level), Path<T>(level)}, factor(1u << level), latency(timing[level].latency)
    {
        if (kind == 0) return;
        const auto type = kind % 2 == 1 ? Juce::filterHalfBandFIREquiripple : Juce::filterHalfBandPolyphaseIIR;
        if (kind <= 2 || level == 0)
        {
            resampler = std::make_unique<Juce>(2, std::min(level, 4u), type, true, true);
            if (level == 5) resampler->addOversamplingStage(type, .10f, -50.f, .12f, -35.f);
        }
        else
        {
            resampler = std::make_unique<Juce>(2);
            resampler->clearOversamplingStages();
            resampler->setUsingIntegerLatency(true);
            constexpr std::array widths{.078f, .27f, .385f, .4425f, .47125f};
            constexpr std::array rejection{-120.f, -115.f, -110.f, -100.f, -90.f};
            for (unsigned stage = 0; stage < level; ++stage)
                resampler->addOversamplingStage(type, widths[stage], rejection[stage], widths[stage], rejection[stage]);
        }
        resampler->initProcessing(blockSize);
        if (resampler->getOversamplingFactor() != factor) std::abort();
        const auto reported = resampler->getLatencyInSamples();
        latency = static_cast<unsigned>(std::lround(reported));
        if (std::abs(reported - T(latency)) > T(1e-4) || latency > 1024) std::abort();
    }

    void reset(unsigned level)
    {
        delay = {};
        for (auto& path : custom) path = Path<T>(level);
        if (resampler) resampler->reset();
    }

    void process(juce::AudioBuffer<T>& input, juce::AudioBuffer<T>& output, Shape shape, bool residual)
    {
        auto out = juce::dsp::AudioBlock<T>(output);
        if (resampler)
        {
            auto hi = resampler->processSamplesUp(juce::dsp::AudioBlock<const T>(input));
            if (hi.getNumSamples() != out.getNumSamples() * factor) std::abort();
            for (unsigned channel = 0; channel < 2; ++channel)
                for (std::size_t n = 0; n < hi.getNumSamples(); ++n)
                {
                    auto& x = hi.getChannelPointer(channel)[n];
                    x = apply(x, shape) - (residual ? x : T(0));
                }
            resampler->processSamplesDown(out);
        }
        else
            for (unsigned channel = 0; channel < 2; ++channel)
                for (int n = 0; n < blockSize; ++n)
                    output.setSample(channel, n, custom[channel].tick(input.getSample(channel, n),
                        [shape, residual](T x, unsigned) { return apply(x, shape) - (residual ? x : T(0)); }));

        if (residual)
            for (int n = 0; n < blockSize; ++n)
            {
                const auto dry = delay.tick({input.getSample(0, n), input.getSample(1, n)}, latency);
                for (int channel = 0; channel < 2; ++channel) output.addSample(channel, n, dry[channel]);
            }
    }

    // Sample buffers for the JUCE stages, excluding implementation-private
    // coefficient/state allocations, alignment overhead and adapter buffers.
    unsigned stageBufferBytes(unsigned level) const noexcept
    {
        if (!resampler) return sizeof(custom);
        return 2u * blockSize * (level == 0 ? 1u : (2 * factor - 2)) * sizeof(T);
    }

    std::array<Path<T>, 2> custom;
    std::unique_ptr<Juce> resampler;
    Delay<T, 1024> delay;
    unsigned factor, latency;
};

template<class T>
bool run(const std::vector<std::vector<double>>& sources, std::ofstream& samples, std::ofstream& metadata)
{
    juce::AudioBuffer<T> input(2, blockSize), output(2, blockSize);
    const juce::ScopedNoDenormals noDenormals;
    for (unsigned kind = 0; kind < std::size(names); ++kind)
        for (unsigned level = 0; level < levels; ++level)
        {
            Candidate<T> candidate(kind, level);
            auto measure = [&](unsigned fixture, Shape shape, bool residual)
            {
                candidate.reset(level);
                const auto frames = fixture == 0 ? impulseSize : period * repetitions;
                const auto keep = fixture == 0 ? impulseSize : period;
                std::vector<double> result(keep);
                double milliseconds{};
                for (int position = 0; position < frames; position += blockSize)
                {
                    for (int n = 0; n < blockSize; ++n)
                    {
                        const auto i = position + n;
                        const auto a = fixture == 0 ? (i == 0 ? 1. : 0.) : sources[fixture - 1][i % period];
                        input.setSample(0, n, T(a));
                        input.setSample(1, n, T(a * -.9));
                    }
                    const auto begin = std::chrono::steady_clock::now();
                    candidate.process(input, output, shape, residual);
                    milliseconds += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count();
                    if (position >= frames - keep)
                        for (int n = 0; n < blockSize; ++n)
                            result[position - (frames - keep) + n] = output.getSample(0, n);
                }
                for (auto value : result)
                    if (!std::isfinite(value)) return false;
                samples.write(reinterpret_cast<const char*>(result.data()), std::streamsize(keep * sizeof(double)));
                metadata << sizeof(T) * 8 << ',' << names[kind] << ',' << candidate.factor << ',' << candidate.latency
                         << ',' << candidate.stageBufferBytes(level) << ',' << fixture << ',' << int(shape) << ','
                         << residual << ',' << keep << ',' << milliseconds * 48000 / frames << '\n';
                return true;
            };
            if (!measure(0, Shape::linear, false) || !measure(0, Shape::linear, true)) return false;
            for (unsigned fixture = 1; fixture <= sources.size(); ++fixture)
                for (const auto shape : {Shape::soft, Shape::asym, Shape::clip})
                    for (const auto residual : {false, true})
                        if (!measure(fixture, shape, residual)) return false;
        }
    return true;
}
}

int main(int argc, char** argv)
{
    if (argc != 4) return 1;
    std::ifstream input(argv[1], std::ios::binary);
    std::vector sources(4, std::vector<double>(period));
    for (auto& source : sources)
        input.read(reinterpret_cast<char*>(source.data()), period * sizeof(double));
    std::ofstream samples(argv[2], std::ios::binary), metadata(argv[3]);
    metadata << "precision,design,factor,latency,stage_buffer_bytes,fixture,shape,residual,count,ms_per_second\n";
    if (!input || !samples || !metadata || !run<float>(sources, samples, metadata)
        || !run<double>(sources, samples, metadata)) return 1;
    return samples && metadata ? 0 : 1;
}
