// Filters whose magnitude follows the analog prototype up to high frequencies, without the squeeze
// near Nyquist that the bilinear transform causes. One side of the transfer function is known (poles
// mapped with exp(s), or zeros on the unit circle) and the other is solved from the magnitude wanted
// at 0 Hz and two more frequencies. Those frequencies were picked by measuring the error over the
// whole range of settings: below a quarter of Nyquist it stays within 0.1 dB.
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <numbers>

#include "dsp/svf.h"

namespace react2ap {

// (n0 + n1 s + n2 s^2) / (d0 + d1 s + d2 s^2), with s = 1j at the filter's frequency.
struct AnalogSection {
    double n0 = 1, n1 = 0, n2 = 0;
    double d0 = 1, d1 = 1, d2 = 1;

    double power(double ratio) const {
        const std::complex<double> s(0, ratio);
        return std::norm((n0 + s * (n1 + s * n2)) / (d0 + s * (d1 + s * d2)));
    }
};

// A state variable filter and the weights of its three outputs. Any biquad can be written this way.
struct SectionCoefficients {
    SvfCoefficients svf;
    float low = 0, band = 0, high = 1;

    // The gain squared where sin^2 of half the angle is `x`.
    double power(double x) const {
        const double g = static_cast<double>(svf.a3) / static_cast<double>(svf.a2);
        const double cross = g * g * x * (1 - x);
        const double n = static_cast<double>(low) * g * g * (1 - x) - static_cast<double>(high) * x;
        const double d = g * g * (1 - x) - x;
        const double b = static_cast<double>(band), k = static_cast<double>(svf.k);
        return (n * n + b * b * cross) / (d * d + k * k * cross);
    }

    static SectionCoefficients blend(const SectionCoefficients& a, const SectionCoefficients& b, float t) {
        return {SvfCoefficients::blend(a.svf, b.svf, t), a.low + (b.low - a.low) * t, a.band + (b.band - a.band) * t,
                a.high + (b.high - a.high) * t};
    }
};

struct Biquad {
    double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0;

    // `angle` is in radians per sample.
    double power(double angle) const {
        const auto z = std::polar(1.0, -angle);
        return std::norm((b0 + z * (b1 + z * b2)) / (1.0 + z * (a1 + z * a2)));
    }

    Biquad inverse() const { return {1 / b0, a1 / b0, a2 / b0, b1 / b0, b2 / b0}; }

    Biquad scaled(double gain) const { return {b0 * gain, b1 * gain, b2 * gain, a1, a2}; }

    // How long the slowest pole takes to fall by 160 dB: to silence, with room for a 40 dB resonance.
    double decaySamples() const {
        const double discriminant = a1 * a1 - 4 * a2;
        const double radius =
            discriminant < 0 ? std::sqrt(a2) : (std::fabs(a1) + std::sqrt(discriminant)) / 2;
        return radius <= 0 ? 0 : std::log(1e8) / -std::log(radius);
    }

    SectionCoefficients toSection() const {
        const double atZero = 1 + a1 + a2;
        const double atNyquist = 1 - a1 + a2;
        const double g = std::sqrt(atZero / atNyquist);
        const double k = 2 * (1 - a2) / (atNyquist * g);
        const double c = 1 / (1 + g * (g + k));
        return {{static_cast<float>(k), static_cast<float>(c), static_cast<float>(g * c), static_cast<float>(g * g * c)},
                static_cast<float>((b0 + b1 + b2) / atZero),
                static_cast<float>(2 * (b0 - b2) / (atNyquist * g)),
                static_cast<float>((b0 - b1 + b2) / atNyquist)};
    }
};

namespace filter_design {

inline constexpr double pi = std::numbers::pi;

// c0 + c1 z^-1 + c2 z^-2
struct Polynomial {
    double c0 = 1, c1 = 0, c2 = 0;

    double power(double angle) const {
        const auto z = std::polar(1.0, -angle);
        return std::norm(c0 + z * (c1 + z * c2));
    }
};

inline Biquad divide(const Polynomial& n, const Polynomial& d, double gain = 1) {
    const double scale = gain / d.c0;
    return {n.c0 * scale, n.c1 * scale, n.c2 * scale, d.c1 / d.c0, d.c2 / d.c0};
}

// The roots of p0 + p1 s + p2 s^2 mapped with exp(s).
inline Polynomial mapRoots(double p0, double p1, double p2, double angle) {
    const double center = angle * std::sqrt(p0 / p2);
    const double damping = p1 / (2 * std::sqrt(p0 * p2));
    const double decay = std::exp(-damping * center);
    if (damping <= 1)
        return {1, -2 * decay * std::cos(center * std::sqrt(1 - damping * damping)), decay * decay};
    const double spread = std::sqrt(damping * damping - 1);
    return {1, -(std::exp((spread - damping) * center) + std::exp((-spread - damping) * center)), decay * decay};
}

inline double position(double angle) {
    const double s = std::sin(angle / 2);
    return s * s;
}

struct Match {
    Polynomial polynomial;
    bool exact = false;  // False when no real polynomial has the wanted power; the result is then the closest.
};

// The minimum-phase polynomial with the given power at 0 Hz and at two angles. Its power is
// p0 (1 - x) + p1 x + 4 p2 x (1 - x), with x = sin^2(angle / 2).
inline Match matchPower(double p0, double angle1, double power1, double angle2, double power2) {
    const double x1 = position(angle1), x2 = position(angle2);
    const double r1 = (power1 - p0 * (1 - x1)) / x1;
    const double r2 = (power2 - p0 * (1 - x2)) / x2;
    const double p2 = (r1 - r2) / (4 * (x2 - x1));
    const double p1 = r1 - 4 * p2 * (1 - x1);
    const double sum = std::sqrt(p0), difference = std::sqrt(std::max(0.0, p1));
    const double w = (sum + difference) / 2;
    const double inner = w * w + p2;
    const double c0 = (w + std::sqrt(std::max(0.0, inner))) / 2;
    return {{c0, (sum - difference) / 2, -p2 / (4 * c0)}, p1 > 0 && inner > 0};
}

// Mapped poles, zeros matched. For low-pass, band-pass and peak boosts.
inline Biquad matchZeros(const AnalogSection& analog, double angle) {
    const auto poles = mapRoots(analog.d0, analog.d1, analog.d2, angle);
    const auto wanted = [&](double at) { return analog.power(at / angle) * poles.power(at); };
    const double first = std::min(angle, 0.25 * pi), second = 0.5 * pi;
    return divide(matchPower(wanted(0), first, wanted(first), second, wanted(second)).polynomial, poles);
}

inline Biquad highpass(double k, double angle) {
    const AnalogSection analog{0, 0, 1, 1, k, 1};
    const Polynomial zeros{1, -2, 1};
    const auto wanted = [&](double at) { return zeros.power(at) / analog.power(at / angle); };
    const auto attempt = [&](double first, double second) {
        return matchPower(std::pow(angle, 4), first, wanted(first), second, wanted(second));
    };
    const double near = std::min(angle, 0.6 * pi);
    // A sharp resonance needs both points close to it.
    auto poles = attempt(near, near * (1 - 0.5 * std::clamp(k, 0.04, 1.0)));
    if (!poles.exact) poles = attempt(std::min(angle, 0.3 * pi), pi);
    if (poles.exact) return divide(zeros, poles.polynomial);

    const auto mapped = mapRoots(1, k, 1, angle);
    const double at = std::min(angle, 0.2 * pi);
    return divide(zeros, mapped, std::sqrt(mapped.power(at) / wanted(at)));
}

inline Biquad notch(double k, double angle) {
    const AnalogSection analog{1, 0, 1, 1, k, 1};
    const Polynomial zeros{1, -2 * std::cos(angle), 1};
    const auto wanted = [&](double at) {
        // Both sides are zero at the notch itself, so use the limit.
        if (std::fabs(at / angle - 1) < 1e-6) return std::pow(k * angle * std::sin(angle), 2);
        return zeros.power(at) / analog.power(at / angle);
    };
    const double first = std::min(angle, 0.2 * pi), second = 0.85 * pi;
    const auto poles = matchPower(zeros.power(0), first, wanted(first), second, wanted(second));
    if (poles.exact) return divide(zeros, poles.polynomial);
    const auto mapped = mapRoots(1, k, 1, angle);
    return divide(zeros, mapped, std::sqrt(mapped.power(0) / zeros.power(0)));
}

// `a` is the square root of the gain below the shelf. Cuts are the inverse of boosts.
inline Biquad lowshelf(double k, double a, double angle) {
    if (a < 1) return lowshelf(k, 1 / a, angle).inverse();
    const double root = std::sqrt(a);
    const AnalogSection analog{a * a, a * root * k, a, 1, root * k, a};
    const auto poles = mapRoots(analog.d0, analog.d1, analog.d2, angle);
    const auto wanted = [&](double at) { return analog.power(at / angle) * poles.power(at); };
    const auto attempt = [&](double first, double second) {
        return matchPower(wanted(0), first, wanted(first), second, wanted(second));
    };
    const double zero = angle * root;  // Where the zeros are.
    const double near = std::min(zero, 0.6 * pi);
    auto zeros = attempt(near, near * 0.7);
    if (!zeros.exact) zeros = attempt(std::min(zero, 0.3 * pi), pi);
    if (zeros.exact) return divide(zeros.polynomial, poles);
    const auto mapped = mapRoots(analog.n0, analog.n1, analog.n2, angle);
    return divide(mapped, poles, std::sqrt(wanted(0) / mapped.power(0)));
}

inline Biquad peak(double k, double a, double angle) {
    if (a < 1) return peak(k, 1 / a, angle).inverse();
    return matchZeros({1, k * a, 1, 1, k / a, 1}, angle);
}

// A first-order section with the power `wanted(ratio)`, matched at 0 Hz and two angles.
template <typename Power>
Biquad firstOrder(Power&& wanted, double angle) {
    const double first = std::min(angle, 0.25 * pi), second = 0.5 * pi;
    const double x1 = position(first), x2 = position(second);
    const double p0 = wanted(0.0), h1 = wanted(first / angle), h2 = wanted(second / angle);
    // The power is (p0 (1 - x) + p1 x) / ((1 - x) + q x).
    const double c1 = (h1 - p0) * (1 - x1) / x1, c2 = (h2 - p0) * (1 - x2) / x2;
    const double q = std::max(0.0, (c1 - c2) / (h2 - h1));
    const double p1 = std::max(0.0, c1 + h1 * q);
    const double sum = std::sqrt(p0), difference = std::sqrt(p1), root = std::sqrt(q);
    return {(sum + difference) / (1 + root), (sum - difference) / (1 + root), 0, (1 - root) / (1 + root), 0};
}

}  // namespace filter_design

enum class FilterType { lowpass, highpass, bandpass, notch, peak, lowshelf, highshelf, tilt, allpass, off };

// Which part of a stereo signal a filter changes. On mono, only `stereo` makes sense.
enum class FilterChannel { stereo, left, right, mid, side };

struct FilterShape {
    FilterType type = FilterType::lowpass;
    int order = 2;   // Used by low-pass and high-pass (6 dB per octave each) and all-pass (1 or 2).
    int stages = 1;  // How many equal all-passes follow each other.
    FilterChannel channel = FilterChannel::stereo;

    bool operator==(const FilterShape&) const = default;
};

struct FilterValues {
    double frequency = 1000, q = std::numbers::sqrt2 / 2, gain = 0;

    bool operator==(const FilterValues&) const = default;
};

struct FilterDesign {
    static constexpr int maxSections = 12;

    std::array<SectionCoefficients, maxSections> sections;
    int count = 0;
    double decaySamples = 0;

    void add(const Biquad& biquad) {
        sections[static_cast<size_t>(count++)] = biquad.toSection();
        decaySamples += biquad.decaySamples();
    }
};

inline FilterDesign designFilter(const FilterShape& shape, const FilterValues& values, double sampleRate) {
    namespace fd = filter_design;
    const double angle = 2 * fd::pi * std::min(values.frequency / sampleRate, 0.49);
    const double k = 1 / values.q;
    const double a = std::pow(10.0, values.gain / 40);
    FilterDesign out;
    switch (shape.type) {
        case FilterType::lowpass:
        case FilterType::highpass: {
            const bool low = shape.type == FilterType::lowpass;
            if (shape.order == 1) {
                out.add(fd::firstOrder(
                    [low](double ratio) { return (low ? 1 : ratio * ratio) / (1 + ratio * ratio); }, angle));
                break;
            }
            // Butterworth sections. `q` scales the last and sharpest one, which makes the gain at the
            // filter's frequency equal to `q` for every order.
            const int count = shape.order / 2;
            for (int i = count - 1; i >= 0; --i) {
                double sectionK = 2 * std::sin(fd::pi * (2 * i + 1) / (2 * shape.order));
                if (i == 0) sectionK *= k / std::numbers::sqrt2;
                out.add(low ? fd::matchZeros({1, 0, 0, 1, sectionK, 1}, angle) : fd::highpass(sectionK, angle));
            }
            break;
        }
        case FilterType::bandpass: out.add(fd::matchZeros({0, k, 0, 1, k, 1}, angle)); break;
        case FilterType::notch: out.add(fd::notch(k, angle)); break;
        case FilterType::peak: out.add(fd::peak(k, a, angle)); break;
        case FilterType::lowshelf: out.add(fd::lowshelf(k, a, angle)); break;
        // A high shelf is a gain and the opposite low shelf.
        case FilterType::highshelf: out.add(fd::lowshelf(k, 1 / a, angle).scaled(a * a)); break;
        case FilterType::tilt: {
            // A flat response has no unique solution, so stay a thousandth of a dB away from it.
            const double gain = std::fabs(values.gain) < 1e-3 ? 1e-3 : values.gain;
            const double g = std::pow(10.0, gain / 10);
            out.add(fd::firstOrder(
                [g](double ratio) { return (1 + g * ratio * ratio) / (g + ratio * ratio); }, angle));
            break;
        }
        case FilterType::allpass: {
            const double t = std::tan(angle / 2);
            const double c = (t - 1) / (t + 1);
            const double scale = 1 / (1 + t * (t + k));
            const double a1 = 2 * (t * t - 1) * scale, a2 = (1 + t * (t - k)) * scale;
            const Biquad section = shape.order == 1 ? Biquad{c, 1, 0, c, 0} : Biquad{a2, a1, 1, a1, a2};
            for (int i = 0; i < shape.stages; ++i) out.add(section);
            break;
        }
        case FilterType::off: break;
    }
    return out;
}

}  // namespace react2ap
