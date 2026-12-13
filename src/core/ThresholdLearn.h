#pragma once

#include "EqEngine.h"
#include <atomic>
#include <bit>
#include <limits>

namespace wfaw::learn {

inline bool eligible(const dsp::BandTarget& band, unsigned channels, unsigned auxChannels = 0) noexcept
{
    return dsp::active(band) && dsp::dynamicShape(band.spec.shape)
        && band.dynamics.enabled && band.dynamics.rangeDb != 0.
        && (band.detectorSource == dsp::DetectorSource::external
            ? (auxChannels == 2 || (auxChannels == 1 && band.placement != routing::Placement::side))
            : (channels == 2 || (channels == 1 && routing::monoActive(band.placement))));
}

inline std::optional<double> threshold(double meanPower, dsp::ThresholdDirection direction = dsp::ThresholdDirection::above) noexcept
{
    if (!(meanPower > 0.) || !std::isfinite(meanPower)) return {};
    return std::clamp(10. * std::log10(meanPower) + (direction == dsp::ThresholdDirection::below ? -3. : 3.), -100., 0.);
}

class Statistics
{
public:
    static constexpr unsigned frameCount = 200;
    void add(double power, bool measureQuietPercentile = false) noexcept
    {
        if (frames == frameCount) return;
        ++frames;
        if (std::isfinite(power) && power >= 1e-8 && power <= 1e6)
        {
            ++active;
            sum += power;
            if (measureQuietPercentile)
            {
                const int bucket = static_cast<int>(std::floor(10. * std::log10(power)));
                ++levels[static_cast<std::size_t>(std::clamp(bucket, -80, 60) + 80)];
            }
        }
    }
    unsigned count() const noexcept { return frames; }
    bool complete() const noexcept { return frames == frameCount; }
    double mean() const noexcept { return complete() && active >= 50 ? sum / active : 0.; }
    float belowThreshold() const noexcept
    {
        const auto candidate = threshold(mean(), dsp::ThresholdDirection::below);
        if (!candidate) return std::numeric_limits<float>::quiet_NaN();
        const unsigned rank = (35 * (active - 1)) / 100;
        unsigned cumulative = 0;
        for (std::size_t i = 0; i < levels.size(); ++i)
        {
            cumulative += levels[i];
            if (cumulative > rank)
                return static_cast<float>(std::clamp(std::min(*candidate, static_cast<double>(i) - 79.), -100., 0.));
        }
        return std::numeric_limits<float>::quiet_NaN();
    }

private:
    double sum = 0.;
    unsigned frames = 0, active = 0;
    std::array<std::uint8_t, 141> levels{};
};

// Each packet fits in one lock-free atomic. The request belongs to the message
// thread, with conditional invalidation allowed by parameter/lifecycle callbacks.
// The audio owner writes only its local accumulator and the tagged result.
class Capture
{
    static_assert(std::atomic<std::uint64_t>::is_always_lock_free);
public:
    using Ticket = std::uint64_t;
    Ticket start(unsigned slot, dsp::ThresholdDirection direction = dsp::ThresholdDirection::above) noexcept
    {
        const auto token = (++sequence << 32) | slot | (direction == dsp::ThresholdDirection::below ? 32u : 0u);
        request.store(token);
        return token;
    }
    Ticket current() const noexcept { return request.load(); }
    static unsigned slot(Ticket ticket) noexcept { return static_cast<unsigned>(ticket & 31u); }
    static bool below(Ticket ticket) noexcept { return (ticket & 32u) != 0; }
    static std::optional<double> estimate(Ticket ticket, float measured) noexcept
    {
        if (!below(ticket)) return threshold(measured);
        return std::isfinite(measured) ? std::optional<double>{measured} : std::nullopt;
    }
    void cancel() noexcept { request.store(0); }
    void cancel(Ticket ticket) noexcept { request.compare_exchange_strong(ticket, 0); }
    bool claim(Ticket ticket) noexcept { return ticket != 0 && request.compare_exchange_strong(ticket, 0); }

    std::optional<float> result(Ticket ticket) const noexcept
    {
        const auto packet = completed.load();
        if (ticket == 0 || current() != ticket || (packet >> 32) != (ticket >> 32)) return {};
        return std::bit_cast<float>(static_cast<std::uint32_t>(packet));
    }

    float progress(Ticket ticket) const noexcept
    {
        const auto packet = publishedFrames.load();
        return ticket && current() == ticket && (packet >> 32) == (ticket >> 32)
            ? static_cast<float>(static_cast<std::uint32_t>(packet)) / Statistics::frameCount : 0.f;
    }

    bool beginBlock(Ticket ticket, double rate) noexcept
    {
        if (ticket == 0 || !dsp::supportedSampleRate(rate)) return false;
        if (working != ticket)
        {
            working = ticket;
            sampleRate = rate;
            processed = 0;
            stats = {};
            validReading = true;
        }
        return !stats.complete();
    }
    bool usesExternal(const dsp::EqEngine& engine) const noexcept
    {
        return engine.targets().bands[slot(working)].detectorSource == dsp::DetectorSource::external;
    }
    std::size_t untilReading() const noexcept
    {
        if (stats.complete()) return std::numeric_limits<std::size_t>::max();
        return static_cast<std::size_t>(std::llround(sampleRate * (stats.count() + 1) / 100.)) - processed;
    }
    void advance(std::size_t count, const dsp::EqEngine& engine, bool valid) noexcept
    {
        if (stats.complete()) return;
        const bool reading = count == untilReading();
        processed += count;
        validReading &= valid;
        if (!reading) return;
        stats.add(validReading ? engine.learningDetectorPower(slot(working)) : 0., below(working));
        validReading = true;
        publishedFrames.store((working & 0xffffffff00000000ULL) | stats.count());
        if (stats.complete())
        {
            const auto measured = below(working) ? stats.belowThreshold() : static_cast<float>(stats.mean());
            completed.store((working & 0xffffffff00000000ULL) | std::bit_cast<std::uint32_t>(measured));
        }
    }

private:
    std::atomic<Ticket> request{0}, completed{0}, publishedFrames{0};
    std::uint64_t sequence = 0;
    Ticket working = 0;
    double sampleRate = 0.;
    std::size_t processed = 0;
    Statistics stats;
    bool validReading = true;
};
} // namespace wfaw::learn
