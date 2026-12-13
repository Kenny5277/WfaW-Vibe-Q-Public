#pragma once

#include "RoutingMorph.h"
#include <cstddef>

namespace wfaw::dsp {
enum class DetectorSource : std::uint8_t { internal, external };

constexpr bool validDetectorSource(DetectorSource source) noexcept
{
    return source == DetectorSource::internal || source == DetectorSource::external;
}

template <typename Sample>
struct SidechainInput
{
    const Sample* left{};
    const Sample* right{};

    unsigned channels() const noexcept { return left ? (right ? 2u : 1u) : 0u; }
    SidechainInput offset(std::size_t n) const noexcept
    {
        return {left ? left + n : nullptr, right ? right + n : nullptr};
    }
    routing::Pair at(std::size_t n, bool& valid) const noexcept
    {
        const auto l = left ? static_cast<double>(left[n]) : 0.;
        const auto r = right ? static_cast<double>(right[n]) : 0.;
        // A bad auxiliary sample is silence for the detector alone.
        valid = std::isfinite(l) && std::isfinite(r) && std::abs(l) <= 1e100 && std::abs(r) <= 1e100;
        return valid ? routing::Pair{l, r} : routing::Pair{0., 0.};
    }
};

inline routing::Projection sidechainProjection(routing::Placement placement, unsigned channels,
                                               routing::Projection stereoProjection) noexcept
{
    if (channels == 2) return stereoProjection;
    return {channels == 1 && placement != routing::Placement::side ? 1. : 0., 0., 0.};
}
} // namespace wfaw::dsp
