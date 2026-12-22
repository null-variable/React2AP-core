#pragma once

#include <algorithm>

namespace react2ap {

// Lambert's continued fraction for tanh, within 1e-4. It reaches 1 at 4.97 and stays there.
inline float fastTanh(float input) {
    const float x = std::clamp(input, -4.97f, 4.97f);
    const float s = x * x;
    return x * (135135 + s * (17325 + s * (378 + s))) / (135135 + s * (62370 + s * (3150 + s * 28)));
}

}  // namespace react2ap
