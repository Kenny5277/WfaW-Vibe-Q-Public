#pragma once

#include "OversamplingCoefficients.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <limits>
#include <tuple>
#include <type_traits>

namespace wfaw::oversampling {

inline constexpr unsigned levels = 6;

struct Timing
{
    unsigned factor, upDelay, highPadding, latency, warmup;
};

inline constexpr auto timing = []
{
    std::array<Timing, levels> result{};
    constexpr std::array taps{255u, 31u, 15u, 11u, 11u};
    for (unsigned level = 0; level < levels; ++level)
    {
        const auto factor = 1u << level;
        unsigned delay = 0;
        for (unsigned stage = 0; stage < level; ++stage)
            delay += (taps[stage] - 1) * (factor >> (stage + 1));
        const auto latency = (delay + factor - 1) / factor;
        const auto pad = latency * factor - delay;
        // The entire causal round-trip impulse supports 2*delay+pad high-rate
        // samples behind the current sample. Session padding is added below.
        result[level] = {factor, delay / 2, pad, latency, (2 * delay + pad) / factor};
    }
    return result;
}();

inline constexpr unsigned sessionLatency = timing.back().latency;
static_assert(sessionLatency == 138 && timing.back().upDelay == 2195);

namespace detail {

// Each insertion duplicates one sample so a folded dot product sees a
// contiguous history even when the write head crosses the end of the ring.
template<class T, std::size_t Size>
class History
{
public:
    void push(T value) noexcept
    {
        head = head == 0 ? Size - 1 : head - 1;
        samples[head] = samples[head + Size] = value;
    }

    T at(std::size_t age) const noexcept { return samples[head + age]; }

private:
    std::array<T, 2 * Size> samples{};
    std::size_t head{};
};

template<class T, const auto& Coefficients>
class Halfband
{
    static constexpr auto half = Coefficients.size();

    static T dot(const History<T, 2 * half>& history) noexcept
    {
        T sum{};
        for (std::size_t tap = 0; tap < half; ++tap)
            sum += static_cast<T>(Coefficients[tap]) * (history.at(tap) + history.at(2 * half - 1 - tap));
        return sum;
    }

public:
    std::array<T, 2> up(T input) noexcept
    {
        interpolation.push(input);
        return {T(2) * dot(interpolation), interpolation.at(half - 1)};
    }

    T down(T even, T odd) noexcept
    {
        decimation.push(even);
        const auto result = dot(decimation) + T(0.5) * oddPhase.at(half - 1);
        oddPhase.push(odd);
        return result;
    }

private:
    History<T, 2 * half> interpolation, decimation;
    History<T, half> oddPhase;
};

template<class T>
T finiteAudio(T value) noexcept
{
    return std::isfinite(value) && (value == 0 || std::abs(value) >= std::numeric_limits<T>::min()) ? value : T{};
}

} // namespace detail

// A fixed-size delay with one common clock for all channels.
template<class T, unsigned Capacity, unsigned Channels = 2>
class Delay
{
public:
    std::array<T, Channels> tick(std::array<T, Channels> values, unsigned delay) noexcept
    {
        if (delay == 0) return values;
        const auto output = data[head];
        data[head] = values;
        if (++head == delay) head = 0;
        return output;
    }

private:
    std::array<std::array<T, Channels>, Capacity> data{};
    unsigned head{};
};

// Single-channel resampler. The operation receives the high-rate sample and
// its index within this base-rate frame, and returns what to downsample.
template<class T>
class Path
{
public:
    Path() noexcept = default;
    explicit Path(unsigned level, bool absorbProcessingSample = false) noexcept
        : level(level < levels ? level : 0), padding(paddingFor(this->level, absorbProcessingSample)) {}

    static constexpr unsigned baseDelayReduction(unsigned level, bool absorbProcessingSample) noexcept
    {
        return absorbProcessingSample && timing[level].highPadding == 0 ? 1u : 0u;
    }

    template<class Operation>
    T tick(T input, Operation&& operation) noexcept
    {
        unsigned index = 0;
        return resample<0>(input, index, operation);
    }

private:
    static constexpr unsigned paddingFor(unsigned level, bool absorb) noexcept
    {
        const auto time = timing[level];
        return absorb ? time.highPadding + baseDelayReduction(level, true) * time.factor - 1 : time.highPadding;
    }

    template<std::size_t Stage, class Operation>
    T resample(T input, unsigned& index, Operation& operation) noexcept
    {
        if constexpr (Stage < levels - 1)
        {
            if (Stage < level)
            {
                auto& stage = std::get<Stage>(stages);
                const auto pair = stage.up(input);
                const auto even = resample<Stage + 1>(pair[0], index, operation);
                const auto odd = resample<Stage + 1>(pair[1], index, operation);
                return stage.down(even, odd);
            }
        }
        return highDelay.tick({operation(input, index++)}, padding)[0];
    }

    std::tuple<detail::Halfband<T, detail::stage1>, detail::Halfband<T, detail::stage2>,
               detail::Halfband<T, detail::stage3>, detail::Halfband<T, detail::stage4>,
               detail::Halfband<T, detail::stage5>> stages;
    Delay<T, 1u << (levels - 1), 1> highDelay;
    unsigned level{}, padding{};
};

// One audio owner. The caller publishes configuration to that owner outside
// this class. The operation may be called for either path during a transition.
// Phase 6 qualifies memoryless operations with f(0)=0. A stateful operation
// needs its own path-owned state, warm-up bound and latency contract.
template<class T>
class Session
{
    static_assert(std::is_same_v<T, float> || std::is_same_v<T, double>);

public:
    void prepare(double rate, unsigned initialLevel = 0) noexcept
    {
        const auto validRate = std::isfinite(rate) ? std::clamp(rate, 8000., 384000.) : 48000.;
        fadeLength = static_cast<unsigned>(std::lround(validRate * 0.020));
        smoothing = T(1) / static_cast<T>(std::lround(validRate * 0.005));
        reset(initialLevel);
    }

    void reset(unsigned initialLevel = 0) noexcept
    {
        current = requested = initialLevel < levels ? initialLevel : 0;
        live = 0;
        paths[0].reset(current);
        paths[1].reset(0);
        warm = fade = 0;
        switching = false;
        dry = {};
        controls = {};
        drive = T(1);
        mix = T(0);
        for (unsigned i = 0; i <= sessionLatency; ++i) controls.push({drive, mix});
    }

    void request(unsigned level) noexcept
    {
        if (level < levels) requested = level;
    }

    unsigned activeLevel() const noexcept { return current; }

    template<class Shape>
    std::array<T, 2> tick(std::array<T, 2> input, unsigned channels,
                          T targetDrive, T targetMix, Shape&& shape) noexcept
    {
        if (channels != 1 && channels != 2) return input;
        if (!switching && requested != current)
        {
            auto& target = paths[1 - live];
            target.reset(requested);
            const auto time = timing[requested];
            warm = time.warmup + sessionLatency - time.latency;
            fade = 0;
            switching = true;
        }
        drive = approach(drive, targetDrive, T(1), T(32));
        mix = approach(mix, targetMix, T(0), T(1));
        controls.push({drive, mix});

        input[0] = detail::finiteAudio(input[0]);
        input[1] = channels == 2 ? detail::finiteAudio(input[1]) : T(0);
        auto output = dry.tick(input, sessionLatency);
        auto residual = paths[live].tick(input, channels, controls, shape);
        if (switching)
        {
            auto& target = paths[1 - live];
            const auto next = target.tick(input, channels, controls, shape);
            if (warm > 0) --warm;
            else
            {
                const auto weight = static_cast<T>(fade) / static_cast<T>(fadeLength - 1);
                for (unsigned channel = 0; channel < channels; ++channel)
                    residual[channel] = std::lerp(residual[channel], next[channel], weight);
                if (++fade == fadeLength)
                {
                    current = target.level;
                    live = 1 - live;
                    switching = false;
                }
            }
        }
        const auto alignedMix = controls.at(sessionLatency).mix;
        if (alignedMix != 0)
            for (unsigned channel = 0; channel < channels; ++channel)
                if (residual[channel] != 0) output[channel] += alignedMix * residual[channel];
        return output;
    }

private:
    struct Control { T drive, mix; };
    using Controls = detail::History<Control, sessionLatency + 1>;

    struct Branch
    {
        void reset(unsigned quality) noexcept
        {
            level = quality;
            channels = {Path<T>{quality}, Path<T>{quality}};
            padding = {};
        }

        template<class Shape>
        std::array<T, 2> tick(const std::array<T, 2>& input, unsigned count,
                              const Controls& control, Shape& shape) noexcept
        {
            const auto time = timing[level];
            std::array<T, 2> result{};
            for (unsigned channel = 0; channel < count; ++channel)
                result[channel] = channels[channel].tick(input[channel], [&](T value, unsigned index) noexcept
                {
                    // U is at least one base frame for every filtered factor.
                    const auto offset = time.upDelay - index;
                    const auto age = offset / time.factor;
                    const auto remainder = offset % time.factor;
                    auto alignedDrive = control.at(age).drive;
                    if (remainder != 0)
                        alignedDrive = std::lerp(alignedDrive, control.at(age + 1).drive,
                                                 T(remainder) / T(time.factor));
                    const auto delta = shape(value, alignedDrive, channel, time.factor) - value;
                    return detail::finiteAudio(delta);
                });
            return padding.tick(result, sessionLatency - time.latency);
        }

        std::array<Path<T>, 2> channels{};
        Delay<T, sessionLatency> padding;
        unsigned level{};
    };

    T approach(T currentValue, T target, T low, T high) const noexcept
    {
        if (!std::isfinite(target)) return currentValue;
        const auto step = (high - low) * smoothing;
        return currentValue + std::clamp(std::clamp(target, low, high) - currentValue, -step, step);
    }

    Controls controls;
    Delay<T, sessionLatency> dry;
    std::array<Branch, 2> paths;
    T drive{1}, mix{}, smoothing{T(1) / T(240)};
    unsigned fadeLength{960}, live{}, current{}, requested{}, warm{}, fade{};
    bool switching{};
};

} // namespace wfaw::oversampling
