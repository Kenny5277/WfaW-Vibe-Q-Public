#pragma once

#include "FilterDesign.h"
#include <array>
#include <utility>

namespace wfaw::saturation {

enum class Model : std::uint8_t { neutral, symmetric, biased, plate, tape, dynamicTape, highRateTape, tape8, tape9 };
inline constexpr unsigned modelCount = 9;
inline constexpr bool airwindows(Model model) noexcept { return model == Model::tape8 || model == Model::tape9; }

inline bool asymmetric(Model model) noexcept { return model == Model::biased || model == Model::plate; }
inline bool dynamic(Model model) noexcept { return model == Model::dynamicTape || model == Model::highRateTape; }

// Cycles 2, 4 and 6. Values and analytic derivatives in driven coordinates.
inline std::pair<double, double> evaluate(unsigned curve, double x) noexcept
{
    if (curve < 2)
    {
        const auto value = std::tanh(x + (curve == 1 ? .55 : 0.));
        if (curve == 0) return {value, 1. - value * value};
        const auto centre = std::tanh(.55);
        const auto scale = 1. / (1. - centre * centre);
        return {(value - centre) * scale, (1. - value * value) * scale};
    }

    constexpr double bias = -1.5;
    const auto softplus = [](double z) noexcept { return std::max(z, 0.) + std::log1p(std::exp(-std::abs(z))); };
    const auto p0 = softplus(bias);
    const auto q0 = p0 * std::sqrt(p0);
    const auto slope = 1.5 * std::sqrt(p0) / ((1. + q0) * (1. + q0) * (1. + std::exp(-bias)));
    const auto at = x + bias;
    const auto power = softplus(at);
    const auto projected = power * std::sqrt(power);
    const auto exp = std::exp(-std::abs(at));
    const auto sigmoid = (at < 0. ? exp : 1.) / (1. + exp);
    return {(projected / (1. + projected) - q0 / (1. + q0)) / slope,
            1.5 * std::sqrt(power) * sigmoid / ((1. + projected) * (1. + projected) * slope)};
}

// Portable Cycle 6 Hermite interpolation. The cell just below zero is
// evaluated backwards from zero to preserve the origin in float.
template<class T>
class Curves
{
    using Polynomial = std::array<T, 4>;
    static constexpr int scale = 128, extent = 16, middle = scale * extent;
public:
    Curves() noexcept
    {
        for (unsigned model = 0; model < data.size(); ++model)
            for (int i = -middle; i < middle; ++i)
            {
                const auto [y, d] = evaluate(model, double(i) / scale);
                const auto [z, e] = evaluate(model, double(i + 1) / scale);
                data[model][i + middle] = segment(y, z, d / scale, e / scale);
                if (i == -1) beforeZero[model] = segment(z, y, -e / scale, -d / scale);
            }
    }

    T tick(unsigned curve, T x) const noexcept
    {
        if (!std::isfinite(x)) return T(0);
        if (x <= -extent || x >= extent) return T(evaluate(curve, x).first);
        const auto scaled = x * T(scale);
        auto index = static_cast<int>(scaled);
        if (T(index) > scaled) --index;
        const auto& c = index == -1 ? beforeZero[curve] : data[curve][index + middle];
        const auto f = index == -1 ? -scaled : scaled - T(index);
        return ((c[3] * f + c[2]) * f + c[1]) * f + c[0];
    }

private:
    static Polynomial segment(double a, double b, double da, double db) noexcept
    {
        const auto delta = b - a;
        return {T(a), T(da), T(3 * delta - 2 * da - db), T(-2 * delta + da + db)};
    }

    std::array<std::array<Polynomial, 2 * middle>, 3> data{};
    std::array<Polynomial, 3> beforeZero{};
};

struct FirstOrder
{
    struct Coefficients { double b0, b1, a1; };
    double memory{};
    double tick(double input, const Coefficients& c) noexcept
    {
        const auto output = c.b0 * input + memory;
        memory = c.b1 * input - c.a1 * output;
        return output;
    }
};

struct Rate
{
    explicit Rate(double fs) noexcept
    {
        // Bilinear transform of (w + 1.9*s) / (w + s), w = 2*pi*2400.
        const auto w = 2. * std::numbers::pi * 2400.;
        const auto k = 2. * fs;
        emphasis = {(w + 1.9 * k) / (w + k), (w - 1.9 * k) / (w + k), (w - k) / (w + k)};
        inverse = {1. / emphasis.b0, emphasis.a1 / emphasis.b0, emphasis.b1 / emphasis.b0};
        attack = -std::expm1(-1. / (fs * .002));
        release = -std::expm1(-1. / (fs * .060));
    }
    FirstOrder::Coefficients emphasis{}, inverse{};
    double attack{}, release{};
};

inline double envelope(double current, double driven, const Rate& rate) noexcept
{
    const auto power = driven * driven;
    return current + (power - current) * (power > current ? rate.attack : rate.release);
}

template<class T>
struct Shaper
{
    T residual(Model model, T input, T drive, double nativeEnergy, const Rate& rate, const Curves<T>& curves) noexcept
    {
        if (model == Model::neutral) return T(0);
        if (model <= Model::plate)
            return curves.tick(static_cast<unsigned>(model) - 1, input * drive) / drive - input;

        const auto weighted = pre.tick(input, rate.emphasis);
        const auto driven = weighted * drive;
        auto shaped = double(curves.tick(0, T(driven)));
        if (model == Model::highRateTape)
        {
            energy = envelope(energy, driven, rate);
            nativeEnergy = energy;
        }
        if (dynamic(model)) shaped /= std::sqrt(1. + .35 * nativeEnergy);
        return T(post.tick((shaped - driven) / drive, rate.inverse));
    }
    FirstOrder pre, post;
    double energy{};
};

class Extraction
{
public:
    void set(double frequency, double q, double rate) noexcept
    {
        const auto g = std::tan(std::numbers::pi * std::min(frequency, .45 * rate) / rate);
        damping = 1. / q;
        a = 1. / (1. + g * (g + damping));
        b = a * g;
        c = b * g;
    }

    double tick(double input) noexcept
    {
        const auto drive = input - s2;
        const auto band = a * s1 + b * drive;
        const auto low = s2 + b * s1 + c * drive;
        s1 = 2. * band - s1;
        s2 = 2. * low - s2;
        return damping * band;
    }

private:
    double a{1}, b{}, c{}, damping{1}, s1{}, s2{};
};

struct DcBlock
{
    double previous{}, output{};
    double tick(double input, double pole) noexcept
    {
        output = .5 * (1. + pole) * (input - previous) + pole * output;
        previous = input;
        return output;
    }
};

} // namespace wfaw::saturation
