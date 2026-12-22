// The Kaiser window for FIR designs.
#pragma once

#include <cmath>

namespace react2ap {

// The modified Bessel function of order 0.
inline double besselI0(double x) {
    double sum = 1, term = 1;
    for (int i = 1; term > sum * 1e-17; ++i) {
        term *= (x / (2 * i)) * (x / (2 * i));
        sum += term;
    }
    return sum;
}

// `position` runs from -1 to 1 over the window, which is 1 in the middle.
inline double kaiserWindow(double beta, double position) {
    return besselI0(beta * std::sqrt(1 - position * position)) / besselI0(beta);
}

}  // namespace react2ap
