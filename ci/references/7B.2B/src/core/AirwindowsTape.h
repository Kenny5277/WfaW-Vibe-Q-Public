#pragma once

// Tape 8 and Tape 9 DSP derived from Chris Johnson's Airwindows ToTape8
// and ToTape9. Copyright (c) 2018 Chris Johnson. MIT license, reproduced
// in third_party/airwindows/AIRWINDOWS-LICENSE.txt. Vibe Q adaptations
// and exact source identities are recorded in docs/PHASE_7B_TAPE_DIAGNOSTIC.md.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <numbers>
#include "AirwindowsTapeMath.h"

namespace wfaw::tape {

enum class Architecture : std::uint8_t { native, rateAware, guarded, quadratic, optimized };
enum class Mapping : std::uint8_t { tapeOnly, unityClip, proportional, tapeFirst, anchorA, anchorB, anchorC };

struct Options
{
    Architecture architecture{Architecture::rateAware};
    Mapping mapping{Mapping::tapeFirst};
    bool operator==(const Options&) const = default;

    bool valid() const noexcept
    {
        return architecture <= Architecture::optimized && mapping <= Mapping::anchorC;
    }
};

struct Stages
{
    double input{1.}, clip{1.};
};

inline bool clips(Mapping mapping) noexcept { return mapping != Mapping::tapeOnly; }

inline Stages gains(double db, Mapping mapping) noexcept
{
    if (mapping == Mapping::anchorA) return {4., 1.};
    if (mapping == Mapping::anchorB) return {1., 2.};
    if (mapping == Mapping::anchorC) return {4., 2.};
    if (db < 0.) return {std::pow(10., db / 20.), 1.};
    if (mapping == Mapping::proportional)
    {
        const auto output = std::exp2(std::min(db / 24., 1.));
        return {output * output, output};
    }
    if (mapping == Mapping::tapeFirst)
        return {std::exp2(std::min(db / 6., 2.)), std::exp2(std::clamp((db - 12.) / 12., 0., 1.))};
    return {std::min(4., std::pow(10., db / 20.)), 1.};
}

inline constexpr std::array<std::uint32_t, 2> seeds{0x12345678, 0x87654321};

class RollingCascade
{
public:
    void reset(unsigned depth, unsigned factor) noexcept
    {
        unsigned offset{};
        first = unsigned(windows.size());
        for (unsigned i = 0; i < windows.size(); ++i)
        {
            const auto nominal = 32u >> i;
            const auto size = depth >= nominal ? nominal * factor : 0u;
            windows[i] = {};
            windows[i].offset = offset;
            windows[i].size = size;
            windows[i].inverse = size == 0 ? 0. : 1. / size;
            if (size != 0) first = std::min(first, i);
            offset += size;
        }
    }

    double tick(double input) noexcept
    {
        for (auto i = first; i < windows.size(); ++i)
        {
            auto& window = windows[i];
            auto& previous = storage[window.offset + window.position];
            window.sum += input - (window.full ? previous : 0.);
            previous = input;
            if (++window.position == window.size)
            {
                window.position = 0;
                window.full = true;
            }
            // Every window length is a power of two, so this reciprocal is exact.
            input = window.sum * window.inverse;
        }
        return input;
    }

private:
    struct Window
    {
        unsigned offset{}, size{}, position{};
        bool full{};
        double sum{}, inverse{};
    };
    std::array<Window, 5> windows{};
    std::array<double, (32 + 16 + 8 + 4 + 2) * 32> storage{};
    unsigned first{unsigned(windows.size())};
};

class Lane
{
public:
    // At 1x and before normalization, this implements the flutter-off
    // upstream stages. The Vibe Q signal path omits noise injection/dither.
    void prepare(int version, double baseRate, unsigned oversampling, Architecture style,
                 double head, double bias, std::uint32_t seed) noexcept
    {
        model = version;
        architecture = style;
        fast = style == Architecture::optimized ? transfer : nullptr;
        factor = oversampling;
        random = seed;
        const auto rate = baseRate * factor;
        const auto scale = rate / 44100.;
        nativeScale = baseRate / 44100.;
        spacing = std::clamp(unsigned(scale), 1u, 16u);
        const auto depth = std::clamp(unsigned(2. * nativeScale), 2u, 32u);
        pre.reset(depth, factor);
        post.reset(depth, factor);
        dark.fill(0.);
        phase = 0;
        const auto coefficient = [&](double value)
        {
            const auto native = std::min(value / nativeScale, 1.);
            return factor == 1 ? native : -std::expm1(std::log1p(-native) / factor);
        };
        dubly = coefficient(.5);
        dublyMemory = 1. - dubly;
        const auto saturatedAdjust = std::log1p(255.) / 2.40823996531;
        saturatedMagnitude = 1. / saturatedAdjust;
        midCoefficient = coefficient(.5 * .618 + .382);
        subCoefficient = coefficient(std::sin(head * std::numbers::pi) * .008);
        decay = std::pow(.999, 1. / factor);
        headDrive = head * .1 / scale;
        headMix = head * .5;
        headDecay = .0618 / std::sqrt(scale);
        headA.prepare(68.75, rate);
        headB.prepare(68.75 * .9375, rate);
        biasEnabled = std::abs(bias) > .001;
        underBias = bias > 0. ? 0. : std::pow(bias, 4.) * .25 / scale;
        auto threshold = (bias < 0. ? 1. : std::pow(1. - bias, 3.)) / scale;
        for (auto position = thresholds.rbegin(); position != thresholds.rend(); ++position)
        {
            *position = threshold;
            threshold *= 1.6180339887498948482;
        }
        biasHistory.fill(0.);
        encode = {};
        decode = {};
        mid = sub = hysteresis = bump = last = 0.;
        positive = negative = false;
        pristine = true;
    }

    bool skipPristineZeros(unsigned samples) noexcept
    {
        if (!pristine) return false;
        if (model == 9)
            for (unsigned i = 0; i < samples; ++i) advanceRandom();
        return true;
    }

    double tick(double input, Stages gains, bool clipped) noexcept
    {
        // A newly prepared zero lane has no recursive tail. Advance the clip
        // RNG even before its first nonzero sample. Zero-filled circular
        // histories are independent of their initial rotor positions.
        if (input == 0. && skipPristineZeros(1)) return 0.;
        pristine = false;
        auto x = encode.tick<false>(input * gains.input, dubly, dublyMemory, saturatedMagnitude, fast);
        if (biasEnabled)
        {
            for (std::size_t n = 0; n < thresholds.size(); ++n)
            {
                auto& previous = biasHistory[n];
                if (underBias > 0.)
                {
                    const auto centre = previous / .975;
                    const auto share = std::abs(x - centre) / underBias;
                    if (share < 1.) x = x * share + centre * (1. - share);
                }
                x = std::clamp(x, previous - thresholds[n], previous + thresholds[n]);
                previous = x * .975;
            }
        }
        double bumpInput{};
        if (model == 8)
        {
            mid = mid * (1. - midCoefficient) + x * midCoefficient;
            auto low = mid;
            const auto high = x - mid;
            if (subCoefficient > 0.)
            {
                sub = sub * (1. - subCoefficient) + low * subCoefficient;
                low -= sub;
            }
            constexpr auto quarterTurn = 1.57079633;
            const auto angle = std::clamp(low, -quarterTurn, quarterTurn);
            if (low != 0.) low = fast ? detail::tapeSine(angle) : std::sin(angle);
            const auto highAngle = std::min(std::abs(high) * quarterTurn, quarterTurn);
            const auto thin = high == 0. ? 0. : fast ? detail::tapeOneMinusCosine(highAngle) : 1. - std::cos(highAngle);
            x = low + (high - std::copysign(thin, high));
            bumpInput = low;
        }
        else
        {
            const auto hysteresisMix = 1. - std::abs(x);
            hysteresis = std::clamp(hysteresis + (x * std::abs(x)) / factor, -.011449, .011449) * decay;
            x += hysteresis * (hysteresisMix * hysteresisMix * .012);
            const auto average = pre.tick(x);
            const auto slew = std::min(std::abs(dark[phase] - x) * .12 * nativeScale, 1.);
            auto brightness = 1. - (1. - slew * 1. - slew);
            if (architecture == Architecture::guarded) brightness = std::min(brightness, 1.);
            if (architecture == Architecture::quadratic) brightness = 2. * slew - slew * slew;
            dark[phase] = average;
            if (++phase == factor) phase = 0;
            x = polynomial(x * (1. - brightness) + average * brightness);
            const auto filtered = post.tick(x);
            x = x * (1. - brightness) + filtered * brightness;
            bumpInput = x;
        }
        if (headMix > 0.)
        {
            bump += bumpInput * headDrive;
            bump -= bump * bump * bump * headDecay;
            x += headB.tick(headA.tick(bump)) * headMix;
        }
        x = decode.tick<true>(x, dubly, dublyMemory, saturatedMagnitude, fast);
        if (clipped) x = clip(x * gains.clip);
        if (model == 9) advanceRandom();
        return x;
    }

private:
    void advanceRandom() noexcept
    {
        random ^= random << 13;
        random ^= random >> 17;
        random ^= random << 5;
    }

    struct Dubly
    {
        double low{}, prior{}, envelope{1.};
        template<bool inverse>
        double tick(double x, double coefficient, double memory, double saturatedMagnitude,
                    const detail::DublyTransfer* fast) noexcept
        {
            low = low * memory + x * coefficient;
            const auto upper = x - low;
            auto high = upper * (inverse ? 2.628 : 2.848) + prior;
            prior = upper * (inverse ? 1.372 : 1.152);
            high = std::clamp(high, -1., 1.);
            auto magnitude = std::abs(high);
            if (magnitude > 0.)
            {
                if (magnitude == 1.) magnitude = saturatedMagnitude;
                else if (fast) magnitude = fast->tick(magnitude);
                else
                {
                    const auto adjust = std::log1p(255. * magnitude) / 2.40823996531;
                    if (adjust > 0.) magnitude /= adjust;
                }
                envelope = envelope * memory + magnitude * coefficient;
                x += (high * envelope) * (inverse ? -1. : 1.);
            }
            return x;
        }
    };

    struct Bandpass
    {
        void prepare(double hz, double rate) noexcept
        {
            constexpr auto q = .6180339887498948482;
            const auto k = std::tan(std::numbers::pi * hz / rate);
            const auto norm = 1. / (1. + k / q + k * k);
            a = k / q * norm;
            b1 = 2. * (k * k - 1.) * norm;
            b2 = (1. - k / q + k * k) * norm;
            s1 = s2 = 0.;
        }
        double tick(double x) noexcept
        {
            const auto y = x * a + s1;
            s1 = -y * b1 + s2;
            s2 = -x * a - y * b2;
            return y;
        }
        double a{}, b1{}, b2{}, s1{}, s2{};
    };

    static double polynomial(double x) noexcept
    {
        x = std::clamp(x, -2.305929007734908, 2.305929007734908);
        const auto square = x * x;
        auto power = x * square;
        x -= power / 6.;
        power *= square;
        x += power / 69.;
        power *= square;
        x -= power / 2530.08;
        power *= square;
        x += power / 224985.6;
        power *= square;
        return x - power / 9979200.0f;
    }

    double clip(double x) noexcept
    {
        if (model == 8)
        {
            x = std::clamp(x, -4., 4.);
            if (positive) last = x < last ? .7058208 + x * .2609148 : .2491717 + last * .7390851;
            positive = x > .9549925859;
            if (positive) x = .7058208 + last * .2609148;
            if (negative) last = x > last ? -.7058208 + x * .2609148 : -.2491717 + last * .7390851;
            negative = x < -.9549925859;
            if (negative) x = -.7058208 + last * .2609148;
            const auto output = last;
            last = x;
            return output;
        }
        if (positive || negative || std::abs(x) > .9085097)
        {
            const auto noise = 1. - (double(random) / std::numeric_limits<std::uint32_t>::max()) * .076;
            if (positive) last = x < last ? .9085097 * noise + x * (1. - noise) : .94;
            positive = x > .9085097;
            if (positive) x = .9085097 * noise + last * (1. - noise);
            if (negative) last = x > last ? -.9085097 * noise + x * (1. - noise) : -.94;
            negative = x < -.9085097;
            if (negative) x = -.9085097 * noise + last * (1. - noise);
        }
        // The descending upstream copies propagate each current value to every
        // tap. Keep their resulting one-sample delay, sum and peak explicitly.
        const auto bound = .94 / (1. + std::abs(last - x) * 1.3986013);
        const auto output = std::clamp(last, -bound, bound);
        last = x;
        if (positive || negative)
        {
            for (unsigned i = 0; i < spacing; ++i) last += x;
            last /= spacing;
        }
        return output;
    }

    RollingCascade pre, post;
    std::array<double, 32> dark{};
    std::array<double, 9> biasHistory{}, thresholds{};
    Bandpass headA, headB;
    Dubly encode, decode;
    // Bank lanes are constructed before processing starts, including the
    // first use of the shared read-only coefficient table.
    const detail::DublyTransfer* transfer{&detail::dublyTransfer()};
    const detail::DublyTransfer* fast{};
    int model{8};
    Architecture architecture{};
    unsigned spacing{1}, factor{1}, phase{};
    std::uint32_t random{seeds[0]};
    double nativeScale{}, dubly{}, dublyMemory{}, saturatedMagnitude{}, midCoefficient{}, subCoefficient{}, decay{};
    double headDrive{}, headMix{}, headDecay{}, underBias{};
    double mid{}, sub{}, hysteresis{}, bump{}, last{};
    bool biasEnabled{}, positive{}, negative{}, pristine{true};
};

} // namespace wfaw::tape
