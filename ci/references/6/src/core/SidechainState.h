#pragma once

#include "DynamicState.h"

namespace wfaw::state7 {
inline constexpr std::size_t size = state6::size + dsp::bandCount;
using Bytes = std::array<std::uint8_t, size>;

inline std::optional<Bytes> encode(const state::Targets& targets) noexcept
{
    const auto base = state6::encode(targets);
    if (!base) return {};
    Bytes bytes{};
    std::copy(base->begin(), base->end(), bytes.begin());
    bytes[4] = 7;
    for (std::size_t i = 0; i < dsp::bandCount; ++i)
    {
        const auto source = targets.eq.bands[i].detectorSource;
        if (!dsp::validDetectorSource(source)) return {};
        bytes[state6::size + i] = static_cast<std::uint8_t>(source);
    }
    return bytes;
}

inline std::optional<state::Targets> decode(std::span<const std::uint8_t> bytes) noexcept
{
    if (bytes.size() != size) return state6::decode(bytes);
    if (bytes[4] != 7) return {};
    state6::Bytes prefix{};
    std::copy_n(bytes.begin(), prefix.size(), prefix.begin());
    prefix[4] = 6;
    auto targets = state6::decode(prefix);
    if (!targets) return {};
    for (std::size_t i = 0; i < dsp::bandCount; ++i)
    {
        const auto source = static_cast<dsp::DetectorSource>(bytes[state6::size + i]);
        if (!dsp::validDetectorSource(source)) return {};
        targets->eq.bands[i].detectorSource = source;
    }
    return targets;
}
} // namespace wfaw::state7
