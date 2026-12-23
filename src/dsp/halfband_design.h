// The all-passes of an elliptic half-band filter.
#pragma once

#include <algorithm>
#include <cmath>
#include <numbers>
#include <vector>

namespace react2ap {

// After Valenzuela and Constantinides, "Digital signal processing schemes for efficient interpolation
// and decimation" (1983). The coefficients belong to the two paths in turn. `transition` is relative
// to the higher rate and `attenuation` in dB.
inline std::vector<double> designHalfbandAllpasses(double transition, double attenuation) {
    const double root = std::tan((1 - 2 * transition) * std::numbers::pi / 4);
    const double k = root * root;
    const double kk = std::pow(1 - k * k, 0.25);
    const double e = 0.5 * (1 - kk) / (1 + kk);
    const double e4 = e * e * e * e;
    const double q = e * (1 + e4 * (2 + e4 * (15 + 150 * e4)));
    const double power = std::pow(10, -attenuation / 10);
    const double a = power / (1 - power);
    int order = static_cast<int>(std::ceil(std::log(a * a / 16) / std::log(q)));
    order = std::max(5, order + 1 - order % 2);  // Odd, with an all-pass in each path.

    std::vector<double> coefficients;
    for (int c = 1; c <= (order - 1) / 2; ++c) {
        const double angle = c * std::numbers::pi / order;
        double above = 0, below = 0.5;
        for (int i = 0; i < 16; ++i) {
            const double sign = i % 2 == 0 ? 1 : -1;
            above += sign * std::pow(q, i * (i + 1)) * std::sin((2 * i + 1) * angle);
            if (i > 0) below += sign * std::pow(q, i * i) * std::cos(2 * i * angle);
        }
        const double w = std::pow(q, 0.25) * above / below;
        const double x = std::sqrt((1 - w * w * k) * (1 - w * w / k)) / (1 + w * w);
        coefficients.push_back((1 - x) / (1 + x));
    }
    return coefficients;
}

}  // namespace react2ap
