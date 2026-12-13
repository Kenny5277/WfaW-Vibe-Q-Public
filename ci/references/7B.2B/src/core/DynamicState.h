#pragma once

#include "EqState.h"

namespace wfaw::state6 {
// Keep the validated schema 5 record as the prefix, with the new version byte.
inline constexpr std::size_t dynamicSlotSize = 1 + 4 * sizeof(double);
inline constexpr std::size_t size = state::stateSize + dsp::bandCount * dynamicSlotSize;
using Bytes = std::array<std::uint8_t, size>;
using Targets = state::Targets;

inline std::optional<Bytes> encode(const Targets& targets) noexcept
{
    const auto base = state::encode(targets);
    if (!base) return std::nullopt;
    Bytes bytes{};
    std::copy(base->begin(), base->end(), bytes.begin());
    bytes[4] = 6;
    for (std::size_t i = 0; i < dsp::bandCount; ++i)
    {
        const auto& dynamics = targets.eq.bands[i].dynamics;
        if (!dsp::validDynamics(dynamics)) return std::nullopt;
        const auto offset = state::stateSize + i * dynamicSlotSize;
        bytes[offset] = dynamics.enabled ? 1 : 0;
        state::putDouble(bytes, offset + 1, dynamics.rangeDb);
        state::putDouble(bytes, offset + 9, dynamics.thresholdDb);
        state::putDouble(bytes, offset + 17, dynamics.attackMs);
        state::putDouble(bytes, offset + 25, dynamics.releaseMs);
    }
    return bytes;
}

inline std::optional<Targets> decode(std::span<const std::uint8_t> bytes) noexcept
{
    if (bytes.size() != size) return state::decode(bytes);
    if (bytes[4] != 6) return std::nullopt;
    state::Bytes prefix{};
    std::copy_n(bytes.begin(), prefix.size(), prefix.begin());
    prefix[4] = 5;
    auto targets = state::decode(prefix);
    if (!targets) return std::nullopt;
    for (std::size_t i = 0; i < dsp::bandCount; ++i)
    {
        const auto offset = state::stateSize + i * dynamicSlotSize;
        if (bytes[offset] > 1) return std::nullopt;
        auto& dynamics = targets->eq.bands[i].dynamics;
        dynamics = {bytes[offset] != 0, state::getDouble(bytes, offset + 1),
                    state::getDouble(bytes, offset + 9), state::getDouble(bytes, offset + 17),
                    state::getDouble(bytes, offset + 25)};
        if (!dsp::validDynamics(dynamics)) return std::nullopt;
    }
    return targets;
}
} // namespace wfaw::state6
