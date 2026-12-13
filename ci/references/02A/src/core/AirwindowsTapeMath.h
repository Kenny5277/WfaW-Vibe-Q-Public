#pragma once

#include <array>
#include <bit>
#include <cmath>
#include <cstdint>

namespace wfaw::tape::detail {

// Approximate the complete Dubly magnitude law. The axis 1 + 255*m
// has 64 segments per octave so that each fit covers a comparable
// relative interval from the small-signal limit to full scale.
class DublyTransfer
{
public:
    DublyTransfer() noexcept
    {
        std::size_t bin{};
        for (auto octave = 0u; octave < 8; ++octave)
            for (auto segment = 0u; segment < 64; ++segment)
            {
                const auto step = double(1u << octave) / 64.;
                const auto begin = double(1u << octave) + segment * step;
                std::array<double, 6> difference{};
                for (auto point = 0u; point < difference.size(); ++point)
                    difference[point] = exact((begin + step * point / 5. - 1.) / 255.);
                auto factorial = 1.;
                auto& coefficients = table[bin++];
                for (auto order = 0u; order < difference.size(); ++order)
                {
                    if (order) factorial *= order;
                    coefficients[order] = difference[0] / factorial;
                    for (auto i = 0u; i + order + 1 < difference.size(); ++i)
                        difference[i] = difference[i + 1] - difference[i];
                }
            }
    }

    static double exact(double magnitude) noexcept
    {
        if (magnitude == 0.) return 2.40823996531 / 255.;
        return magnitude / (std::log1p(255. * magnitude) / 2.40823996531);
    }

    double tick(double magnitude) const noexcept
    {
        const auto axis = 1. + 255. * magnitude;
        if (axis >= 256.) return atOne;
        constexpr auto bitsPerBin = 46u;
        constexpr auto binSize = std::uint64_t(1) << bitsPerBin;
        const auto bits = std::bit_cast<std::uint64_t>(axis);
        const auto bin = (bits >> bitsPerBin) - (1023u << 6);
        const auto point = double(bits & (binSize - 1)) * (5. / binSize);
        const auto& c = table[bin];
        return c[0] + point * (c[1] + (point - 1.) * (c[2] + (point - 2.) * (c[3]
            + (point - 3.) * (c[4] + (point - 4.) * c[5]))));
    }

private:
    std::array<std::array<double, 6>, 8 * 64> table{};
    const double atOne = exact(1.);
};

inline const DublyTransfer& dublyTransfer() noexcept
{
    static const DublyTransfer transfer;
    return transfer;
}

// Taylor remainder is bounded on the existing Tape 8 clamp interval
// |x| <= 1.57079633. Evaluate the difference from 1 without cancellation.
template<std::size_t N>
inline double horner(double x, const std::array<double, N>& coefficients) noexcept
{
    auto value = coefficients.back();
    for (auto i = N - 1; i > 0; --i) value = coefficients[i - 1] + x * value;
    return value;
}

inline double tapeSine(double x) noexcept
{
    constexpr std::array coefficients{1., -1./6., 1./120., -1./5040., 1./362880.,
        -1./39916800., 1./6227020800., -1./1307674368000., 1./355687428096000.,
        -1./121645100408832000., 1./51090942171709440000.};
    return x * horner(x * x, coefficients);
}

inline double tapeOneMinusCosine(double x) noexcept
{
    constexpr std::array coefficients{.5, -1./24., 1./720., -1./40320., 1./3628800.,
        -1./479001600., 1./87178291200., -1./20922789888000., 1./6402373705728000.,
        -1./2432902008176640000., 1./1124000727777607680000.};
    const auto square = x * x;
    return square * horner(square, coefficients);
}

} // namespace wfaw::tape::detail
