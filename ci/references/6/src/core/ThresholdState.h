#pragma once

#include "SidechainState.h"

namespace wfaw::state8 {
inline constexpr std::size_t size = state7::size + dsp::bandCount;
using Bytes = std::array<std::uint8_t, size>;

inline std::optional<Bytes> encode(const state::Targets& targets) noexcept
{
    const auto base = state7::encode(targets);
    if (!base) return {};
    Bytes bytes{};
    std::copy(base->begin(), base->end(), bytes.begin());
    bytes[4] = 8;
    for (std::size_t i = 0; i < dsp::bandCount; ++i)
        bytes[state7::size + i] = static_cast<std::uint8_t>(targets.eq.bands[i].dynamics.direction);
    return bytes;
}

inline std::optional<state::Targets> decode(std::span<const std::uint8_t> bytes) noexcept
{
    if (bytes.size() != size) return state7::decode(bytes);
    if (bytes[4] != 8) return {};
    state7::Bytes prefix{};
    std::copy_n(bytes.begin(), prefix.size(), prefix.begin());
    prefix[4] = 7;
    auto targets = state7::decode(prefix);
    if (!targets) return {};
    for (std::size_t i = 0; i < dsp::bandCount; ++i)
    {
        const auto direction = static_cast<dsp::ThresholdDirection>(bytes[state7::size + i]);
        if (!dsp::validThresholdDirection(direction)) return {};
        targets->eq.bands[i].dynamics.direction = direction;
    }
    return targets;
}
} // namespace wfaw::state8
