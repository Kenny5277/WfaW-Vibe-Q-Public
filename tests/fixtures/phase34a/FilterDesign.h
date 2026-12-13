#pragma once
// Frozen Phase 3.4A test oracle. Keep distinct from the production header.

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstdint>
#include <limits>
#include <numbers>
#include <optional>

// Independent static filter design; no JUCE or runtime allocation.
// Reference: Robert Bristow-Johnson, Audio EQ Cookbook,
// https://www.w3.org/TR/audio-eq-cookbook/ (mathematical filter prototypes).
namespace wfaw::dsp {
enum class FilterShape : std::uint8_t { bell=0, lowShelf=1, highShelf=2, lowCut=3, highCut=4 };
struct BandSpec {
    FilterShape shape = FilterShape::bell;
    double frequencyHz = 1000.0;
    double gainDb = 0.0;
    double q = 1.0;
};
struct BiquadCoefficients {
    double b0=1.0, b1=0.0, b2=0.0, a1=0.0, a2=0.0;
    [[nodiscard]] bool isIdentity() const noexcept {
        return b0==1.0 && b1==0.0 && b2==0.0 && a1==0.0 && a2==0.0;
    }
    [[nodiscard]] bool stable() const noexcept {
        // Strict Schur/Jury inequalities for z^2 + a1*z + a2.
        return std::isfinite(b0) && std::isfinite(b1) && std::isfinite(b2)
            && std::isfinite(a1) && std::isfinite(a2)
            && std::abs(a2)<1.0 && (1.0+a1+a2)>0.0 && (1.0-a1+a2)>0.0;
    }
};
struct DesignedFilter {
    BiquadCoefficients coefficients;
    double effectiveFrequencyHz;
};
// Provisional explicit design domain, wider than the six required test rates.
[[nodiscard]] inline bool supportedSampleRate(double fs) noexcept {
    return std::isfinite(fs) && fs>=8000.0 && fs<=384000.0;
}
[[nodiscard]] inline std::optional<DesignedFilter> design(const BandSpec& spec, double fs) noexcept {
    if (!supportedSampleRate(fs) || !std::isfinite(spec.frequencyHz) || spec.frequencyHz<10.0 || spec.frequencyHz>30000.0
        || !std::isfinite(spec.gainDb) || spec.gainDb < -30.0 || spec.gainDb>30.0
        || !std::isfinite(spec.q) || spec.q<0.1 || spec.q>24.0) return std::nullopt;
    const auto f=std::min(spec.frequencyHz,0.49*fs);
    if (spec.shape==FilterShape::bell || spec.shape==FilterShape::lowShelf || spec.shape==FilterShape::highShelf) {
        if (spec.gainDb==0.0) return DesignedFilter{{},f};
    }
    // Prewarped bilinear transform of N2*s^2+N1*s+N0 / D2*s^2+D1*s+D0.
    // s = (1-z^-1)/(k*(1+z^-1)), k = tan(pi*f/fs).
    const double k=std::tan(std::numbers::pi_v<double>*f/fs), k2=k*k;
    const double A=std::pow(10.0,spec.gainDb/40.0);
    const double sqrt2=std::numbers::sqrt2_v<double>;
    double n2=0,n1=0,n0=0,d2=0,d1=0,d0=0;
    switch(spec.shape) {
      case FilterShape::bell:
        n2=n0=d2=d0=1.0; n1=A/spec.q; d1=1.0/(A*spec.q); break;
      case FilterShape::lowShelf: {
        const double beta=std::sqrt(2.0*A);
        n2=A; n1=A*beta; n0=A*A; d2=A; d1=beta; d0=1.0;
        break;
      }
      case FilterShape::highShelf: {
        const double beta=std::sqrt(2.0*A);
        n2=A*A; n1=A*beta; n0=A; d2=1.0; d1=beta; d0=A; break;
      }
      case FilterShape::lowCut: n2=1; d2=d0=1; d1=sqrt2; break;
      case FilterShape::highCut: n0=1; d2=d0=1; d1=sqrt2; break;
      default: return std::nullopt;
    }
    const double a0=d2+d1*k+d0*k2;
    BiquadCoefficients c{(n2+n1*k+n0*k2)/a0, 2*(n0*k2-n2)/a0,
        (n2-n1*k+n0*k2)/a0, 2*(d0*k2-d2)/a0, (d2-d1*k+d0*k2)/a0};
    if (!c.stable()) return std::nullopt;
    return DesignedFilter{c,f};
}
// Evaluate exactly the stored normalized coefficients, not an idealized prototype.
// The common z^-1 factor cancels. Use half-angle forms near DC/Nyquist.
[[nodiscard]] inline std::optional<std::complex<double>> response(const BiquadCoefficients& c, double f, double fs) noexcept {
    if (!supportedSampleRate(fs) || !std::isfinite(f) || f<0 || f>fs*0.5 || !c.stable()) return std::nullopt;
    const double half=std::numbers::pi_v<double>*f/fs;
    const double sn=f==fs*0.5 || f==0.0 ? 0.0 : std::sin(2.0*half);
    const auto poly=[&](double p0,double p1,double p2) noexcept {
        const double sum=p0+p2;
        const double h=f<=fs*0.25 ? std::sin(half) : std::cos(half);
        const double real=f<=fs*0.25 ? (sum+p1)-2*sum*h*h : (p1-sum)+2*sum*h*h;
        // Force exact endpoints (cos(pi/2) is not exactly zero).
        return std::complex<double>{f==fs*0.5 ? p1-sum : real,(p0-p2)*sn};
    };
    const auto v=poly(c.b0,c.b1,c.b2)/poly(1.0,c.a1,c.a2);
    if (!std::isfinite(v.real()) || !std::isfinite(v.imag())) return std::nullopt;
    return v;
}
} // namespace wfaw::dsp
