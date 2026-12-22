// Topology-preserving state variable filter. It stays stable while its coefficients are
// interpolated, unlike a direct-form biquad.
#pragma once

#include <algorithm>
#include <cmath>
#include <numbers>

namespace react2ap {

struct SvfCoefficients {
    float k = 0, a1 = 0, a2 = 0, a3 = 0;

    // k is 1/Q.
    static SvfCoefficients make(double frequency, double k, double sampleRate) {
        const double g = std::tan(std::numbers::pi * std::min(frequency, sampleRate * 0.49) / sampleRate);
        const double a1 = 1 / (1 + g * (g + k));
        return {static_cast<float>(k), static_cast<float>(a1), static_cast<float>(g * a1), static_cast<float>(g * g * a1)};
    }

    static SvfCoefficients blend(const SvfCoefficients& a, const SvfCoefficients& b, float t) {
        return {a.k + (b.k - a.k) * t, a.a1 + (b.a1 - a.a1) * t, a.a2 + (b.a2 - a.a2) * t, a.a3 + (b.a3 - a.a3) * t};
    }
};

class Svf {
public:
    struct Output {
        float low, band, high;
    };

    void reset() { state1 = state2 = 0; }

    void scale(float factor) {
        state1 *= factor;
        state2 *= factor;
    }

    Output process(float input, const SvfCoefficients& c) {
        const float v3 = input - state2;
        const float band = c.a1 * state1 + c.a2 * v3;
        const float low = state2 + c.a2 * state1 + c.a3 * v3;
        state1 = 2 * band - state1;
        state2 = 2 * low - state2;
        return {low, band, input - c.k * band - low};
    }

private:
    float state1 = 0, state2 = 0;
};

}  // namespace react2ap
