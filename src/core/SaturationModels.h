#pragma once

#include "FilterDesign.h"
#include <array>
#include <utility>

namespace wfaw::saturation {

enum class Model : std::uint8_t { neutral, symmetric, biased, plate, tape, dynamicTape, highRateTape, tape8, tape9, rect = 9, fuzz = 10 };
inline constexpr unsigned modelCount = 11;
inline constexpr bool aggressive(Model m) noexcept { return m == Model::rect || m == Model::fuzz; }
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
        if (model == Model::neutral || aggressive(model)) return T(0); // Stateful paths run separately.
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

// Exact average of a clipped line over a sample interval. The lost triangles
// are measured from their own knee. Equal endpoints never enter a division.
inline double clipMean(double x, double y, double lo, double hi) noexcept
{
    const auto a = std::min(x, y), b = std::max(x, y);
    if (b <= lo) return lo;
    if (a >= hi) return hi;
    if (a >= lo && b <= hi) return .5 * (a + b);
    if (a >= lo) return hi - .5 * (hi-a) * ((hi-a)/(b-a));
    if (b <= hi) return lo + .5 * (b-lo) * ((b-lo)/(b-a));
    return lo + (hi-lo) * ((b - .5*(lo+hi))/(b-a));
}

struct EvenHighPass
{
    double band{}, low{};
    double tick(double x, double g) noexcept
    {
        constexpr auto k = std::numbers::sqrt2;
        const double hp = (x - low - (k+g)*band) / (1. + g*(k+g));
        const double bp = band + g*hp;
        band += 2.*g*hp;
        low += 2.*g*bp;
        return hp;
    }
};

struct FuzzStage
{
    DcBlock coupling;
    double previous{};
    double tick(double from, double to, double pole) noexcept
    {
        const double v = 4. * coupling.tick(clipMean(from, to, -.35, 1.), pole);
        const auto result = clipMean(previous, v, -1., .7);
        previous = v;
        return result;
    }
};

struct Distortion
{
    EvenHighPass hp;
    FuzzStage positive, negative;
    DcBlock linear;
    double last{}, priorLinear{}, pole{};

    static double cutoff(double hz, double rate) noexcept
    {
        return std::tan(std::numbers::pi * std::clamp(hz, 1., .45*rate) / rate);
    }

    void reset(double rate) noexcept
    {
        *this = {};
        pole = std::exp(-2.*std::numbers::pi*30./rate);
    }

    // RECT amount reaches .466 at +12 dB. Fade the entire difference at the
    // bottom of the range so the fixed gain of two cannot clip at minimum.
    static double amount(double db) noexcept
    {
        return db <= 12. ? .466 * ((db+36.)/48.) : .466 + .234 * ((db-12.)/18.);
    }

    double rect(double input, double amountValue, double g) noexcept
    {
        const double a = last, b = 2.*input;
        last = b;
        const double odd = clipMean(a, b, -1., 1.);
        const double even = clipMean(a, b, 0., 1.) + clipMean(-a, -b, 0., 1.);
        const double m = std::clamp(amountValue, 0., .7);
        const double colour = hp.tick(even, g) * (m / (1.-m));
        return .5 * (std::min(1., m/.233) * (odd - .5*(a+b)) + colour);
    }

    double fuzz(double input, double gain, double g) noexcept
    {
        const double a = last, b = gain*input;
        last = b;
        const auto plus = positive.tick(a,b,pole), minus = negative.tick(-a,-b,pole);
        const double even = hp.tick(.5*(plus+minus),g);
        // Linear companion traverses BOTH interval averages and the same DC
        // pole. In the unclipped range the difference is exactly zero.
        const double v = 4.*linear.tick(.5*(a+b),pole);
        const double reference = .5*(priorLinear+v);
        priorLinear = v;
        constexpr auto minimum = .015849; // Includes float rounding at -36 dB
        const double fade = std::clamp((gain-minimum)/(.1-minimum), 0., 1.);
        return fade * (.5*(plus-minus) - reference + even) / (4.*gain);
    }
};

} // namespace wfaw::saturation
