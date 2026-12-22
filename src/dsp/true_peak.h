// Finds peaks between samples by interpolating four times, as in ITU-R BS.1770-4 annex 2.
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <numbers>

#include "dsp/kaiser.h"

namespace react2ap {

// Accurate up to 0.45 times the sample rate. Four points per sample alone would miss up to 0.6 dB
// there, so a parabola through the points around each maximum finds its real height.
class TruePeakDetector {
public:
    // A peak between two samples matters to both of them. The peak around the sample `delay` samples
    // ago is the largest of the last `spread` + 1 results.
    static constexpr int delay = 17;
    static constexpr int spread = 2;

    TruePeakDetector() {
        for (size_t phase = 0; phase < 4; ++phase) {
            std::array<double, length> wanted{};
            double sum = 0;
            for (size_t i = 0; i < length; ++i) {
                const double offset = static_cast<double>(i) - (half - 1) - static_cast<double>(phase) / 4;
                const double angle = std::numbers::pi * offset;
                wanted[i] = (offset == 0 ? 1 : std::sin(angle) / angle) * kaiserWindow(4.55, offset / half);
                sum += wanted[i];
            }
            for (size_t i = 0; i < length; ++i) taps[i][phase] = static_cast<float>(wanted[i] / sum);
        }
    }

    void reset() {
        history = {};
        position = 0;
        before = last = 0;
    }

    float next(float sample) {
        history[position] = history[position + length] = sample;
        position = (position + 1) % length;
        const float* from = history.data() + position;  // Oldest first.

        // Four sums side by side, because each addition has to wait for the one before it.
        std::array<std::array<float, 4>, 4> sums{};
        for (size_t i = 0; i < length; i += 4)
            for (size_t k = 0; k < 4; ++k)
                for (size_t phase = 0; phase < 4; ++phase) sums[k][phase] += taps[i + k][phase] * from[i + k];

        std::array<float, 6> points{before, last};
        for (size_t phase = 0; phase < 4; ++phase)
            points[phase + 2] = (sums[0][phase] + sums[1][phase]) + (sums[2][phase] + sums[3][phase]);
        before = points[4];
        last = points[5];

        std::array<float, 4> heights;
        for (size_t k = 0; k < 4; ++k)
            heights[k] = std::max(std::fabs(points[k + 2]), heightOf(points[k], points[k + 1], points[k + 2]));
        const float peak = std::max(std::max(heights[0], heights[1]), std::max(heights[2], heights[3]));
        return peak;
    }

private:
    static constexpr int half = 16;
    static constexpr size_t length = 2 * half;

    // The height of the maximum or minimum at the middle point, or 0 if there is none.
    static float heightOf(float left, float middle, float right) {
        const float sign = middle < 0 ? -1.0f : 1.0f;
        const float size = middle * sign, a = left * sign, b = right * sign;
        const float bend = 2 * size - a - b;
        if (a > size || b > size || bend <= 0) return 0;
        return size + (b - a) * ((b - a) / bend) / 8;
    }

    std::array<std::array<float, 4>, length> taps;
    std::array<float, 2 * length> history{};  // Everything twice, so that a window never wraps.
    size_t position = 0;
    float before = 0, last = 0;  // The last two points.
};

}  // namespace react2ap
