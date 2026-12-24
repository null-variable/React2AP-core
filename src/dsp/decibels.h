// Conversions between levels and decibels. toDecibels and fromDecibels are fast enough for every sample
// and stay within 0.01 dB.
#pragma once

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>

namespace react2ap {

// Levels below -200 dB count as -200 dB.
inline float toDecibels(float level) {
    // Splits the level into 2^exponent and a rest between sqrt(1/2) and sqrt(2).
    const auto bits = std::bit_cast<int32_t>(std::max(level, 1e-10f));
    const int32_t exponent = (bits - 0x3f3504f3) >> 23;
    const float rest = std::bit_cast<float>(bits - exponent * (1 << 23));
    const float t = (rest - 1) / (rest + 1);
    const float square = t * t;
    const float log2 = static_cast<float>(exponent) + 2.88539008f * t * (1 + square * (1.0f / 3 + square * 0.2f));
    return log2 * 6.02059991f;
}

// Exactly 1 for 0 dB.
inline float fromDecibels(float decibels) {
    const float x = std::clamp(decibels * 0.166096405f, -126.0f, 126.0f);
    const float whole = std::floor(x + 0.5f);
    const float y = (x - whole) * 0.693147181f;
    const float rest = 1 + y * (1 + y * (0.5f + y * (1.0f / 6 + y * (1.0f / 24 + y * (1.0f / 120)))));
    return rest * std::bit_cast<float>((static_cast<int32_t>(whole) + 127) << 23);
}

// Exact, for settings that reach silence at -120 dB.
inline float toGain(double decibels) {
    return decibels <= -120 ? 0.0f : static_cast<float>(std::pow(10.0, decibels / 20));
}

}  // namespace react2ap
