#pragma once

#include <cmath>

namespace react2ap {

// Keeps feedback loops bounded. Leaves everything up to +6 dBFS alone and bends louder samples towards 3.
inline float softLimit(float x) {
    const float size = std::fabs(x);
    return size <= 2 ? x : std::copysign(2 + std::tanh(size - 2), x);
}

}  // namespace react2ap
