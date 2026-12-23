// Splits a signal into two copies that are 90 degrees apart, for shifting frequencies.
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <vector>

#include "dsp/halfband_design.h"

namespace react2ap {

// A half-band low-pass moved up by a quarter of the sample rate lets only positive frequencies pass.
// Its two paths of all-passes then give the real and the imaginary part.
class Hilbert {
public:
    struct Output {
        double real = 0, imaginary = 0;
    };

    // Works from `lowest` Hz up to the same distance from half the sample rate.
    void prepare(double sampleRate, double lowest) {
        for (auto& path : paths) path = {};
        const auto coefficients = designHalfbandAllpasses(2 * lowest / sampleRate, attenuation);
        for (size_t i = 0; i < coefficients.size(); ++i) paths[i % 2].coefficients.push_back(coefficients[i]);
        for (auto& path : paths)
            for (auto& memory : path.memory) memory.assign(2 * path.coefficients.size(), 0.0);
        const double slowest = *std::max_element(coefficients.begin(), coefficients.end());
        ringing = 2 * std::log(1e8) / -std::log(slowest);
        longestDelay = 0;
        for (const auto& path : paths) {
            double delay = 1;
            for (const double a : path.coefficients) delay += 2 * (1 + a) / (1 - a);
            longestDelay = std::max(longestDelay, delay);
        }
        reset();
    }

    void reset() {
        for (auto& path : paths)
            for (auto& memory : path.memory) std::fill(memory.begin(), memory.end(), 0.0);
        late = 0;
        turn = 0;
    }

    Output process(double input) {
        const Output out{paths[0].run(input, turn), late};
        late = paths[1].run(input, turn);
        turn = 1 - turn;
        return out;
    }

    // How long the filter rings, in samples.
    double decay() const { return ringing; }
    // The longest delay of any frequency, in samples. The lowest and the highest have it.
    double delay() const { return longestDelay; }

private:
    static constexpr double attenuation = 80;

    // The poles lie so close to the unit circle that single precision would be heard.
    struct Path {
        std::vector<double> coefficients;
        std::array<std::vector<double>, 2> memory;  // Every section only looks two samples back.

        double run(double value, size_t half) {
            auto& m = memory[half];
            for (size_t s = 0; s < coefficients.size(); ++s) {
                const double next = coefficients[s] * (value + m[2 * s + 1]) - m[2 * s];
                m[2 * s] = value;
                m[2 * s + 1] = next;
                value = next;
            }
            return value;
        }
    };

    std::array<Path, 2> paths;
    double late = 0;
    size_t turn = 0;
    double ringing = 0;
    double longestDelay = 0;
};

}  // namespace react2ap
