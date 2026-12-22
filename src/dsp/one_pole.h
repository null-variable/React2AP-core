// A topology-preserving first-order low-pass. The input minus its output is the matching high-pass.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <numbers>

namespace react2ap {

struct OnePole {
    float state = 0;

    static float coefficient(double hz, double sampleRate) {
        const double g = std::tan(std::numbers::pi * std::min(hz / sampleRate, 0.49));
        return static_cast<float>(g / (1 + g));
    }

    // How long it takes to fall by `decibels`.
    static int64_t decaySamples(double hz, double sampleRate, double decibels) {
        return static_cast<int64_t>(
            std::ceil(decibels / 20 * std::numbers::ln10 * sampleRate / (2 * std::numbers::pi * hz)));
    }

    float lowpass(float input, float coefficient) {
        const float step = (input - state) * coefficient;
        const float low = state + step;
        state = low + step;
        return low;
    }
};

}  // namespace react2ap
