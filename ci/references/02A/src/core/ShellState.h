#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <span>

namespace wfaw
{
using StateBytes = std::array<std::uint8_t, 6>;

constexpr StateBytes encodeBypass(bool bypassed) noexcept
{
    return { 'W', 'V', 'Q', 'S', 1, static_cast<std::uint8_t>(bypassed) };
}

constexpr std::optional<bool> decodeBypass(std::span<const std::uint8_t> bytes) noexcept
{
    if (bytes.size() != StateBytes{}.size() || bytes[5] > 1)
        return std::nullopt;

    const auto expected = encodeBypass(bytes[5] != 0);
    for (std::size_t i = 0; i < expected.size(); ++i)
        if (bytes[i] != expected[i])
            return std::nullopt;

    return bytes[5] != 0;
}
}
