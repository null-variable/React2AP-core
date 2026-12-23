// The shapes of slow oscillators, from -1 to 1. `x` counts periods and has to lie between 0 and 1.
#pragma once

#include <cmath>
#include <numbers>

namespace react2ap {

inline double fraction(double x) { return x - std::floor(x); }

inline double sineWave(double x) { return std::sin(2 * std::numbers::pi * x); }

inline double triangleWave(double x) { return x < 0.25 ? 4 * x : x < 0.75 ? 2 - 4 * x : 4 * x - 4; }

}  // namespace react2ap
