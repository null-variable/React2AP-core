// The shapes of slow oscillators, from -1 to 1. `x` counts periods and has to lie between 0 and 1.
#pragma once

#include <cmath>
#include <numbers>

namespace react2ap {

inline double fraction(double x) { return x - std::floor(x); }

inline double sineWave(double x) { return std::sin(2 * std::numbers::pi * x); }

inline double triangleWave(double x) { return x < 0.25 ? 4 * x : x < 0.75 ? 2 - 4 * x : 4 * x - 4; }

// A sine for audio, which compilers can turn into vector code. Off by less than 1e-6 for the `x` between
// 0 and 1, and takes any other `x` that fits an int.
inline float fastSine(float x) {
    const float around = x - static_cast<float>(static_cast<int>(x + std::copysign(0.5f, x)));  // From -0.5 to 0.5.
    const float quarter = 0.25f - std::fabs(std::fabs(around) - 0.25f);
    const float angle = 2 * std::numbers::pi_v<float> * quarter;
    const float s = angle * angle;
    const float sine =
        angle * (1 + s * (-1.0f / 6 + s * (1.0f / 120 + s * (-1.0f / 5040 + s * (1.0f / 362880 - s / 39916800)))));
    return std::copysign(sine, around);
}

}  // namespace react2ap
