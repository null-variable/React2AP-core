// Turns white noise into pink or brown noise of the same RMS level.
#pragma once

#include <array>
#include <cmath>
#include <cstddef>
#include <numbers>
#include <vector>

namespace react2ap {

class NoiseFilter {
public:
    // Real poles, and for pink noise zeros halfway between them, a factor of 5 apart. One more pole and
    // zero correct the slope near half the sample rate. Stays within 0.25 dB of the slope from 20 Hz to
    // 20 kHz. Above 1.5 MHz pink noise runs out of sections and flattens below 30 Hz.
    void prepare(bool isBrown, double sampleRate) {
        const auto place = [](double turns) { return std::exp(-2 * std::numbers::pi * turns); };
        std::vector<double> poles, zeros;
        if (isBrown) {
            poles = {-0.15, place(5 / sampleRate)};
            zeros = {-0.35};
        } else {
            poles = {-0.2};
            zeros = {-0.3};
            for (double turns = 0.14; poles.size() < sections; turns /= 5) {
                poles.push_back(place(turns));
                zeros.push_back(place(turns * std::sqrt(5.0)));
                if (turns * sampleRate < 8) break;
            }
        }

        // As a sum of one-pole filters, which also gives the energy of the impulse response.
        double through = isBrown ? 0 : 1;
        if (!isBrown)
            for (size_t i = 0; i < poles.size(); ++i) through *= zeros[i] / poles[i];
        std::vector<double> shares;
        for (size_t i = 0; i < poles.size(); ++i) {
            double share = 1;
            for (const double zero : zeros) share *= 1 - zero / poles[i];
            for (size_t j = 0; j < poles.size(); ++j)
                if (j != i) share /= 1 - poles[j] / poles[i];
            shares.push_back(share);
        }
        double energy = through * through;
        for (size_t i = 0; i < poles.size(); ++i) {
            energy += 2 * through * shares[i];
            for (size_t j = 0; j < poles.size(); ++j) energy += shares[i] * shares[j] / (1 - poles[i] * poles[j]);
        }

        const double scale = 1 / std::sqrt(energy);
        direct = static_cast<float>(through * scale);
        keep.fill(0);
        weight.fill(0);
        for (size_t i = 0; i < poles.size(); ++i) {
            keep[i] = static_cast<float>(poles[i]);
            weight[i] = static_cast<float>(shares[i] * scale);
        }
        reset();
    }

    void reset() { state.fill(0); }

    float next(float in) {
        for (size_t i = 0; i < sections; ++i) state[i] = in + keep[i] * state[i];
        std::array<float, sections / 2> pairs;
        for (size_t i = 0; i < pairs.size(); ++i)
            pairs[i] = weight[i] * state[i] + weight[i + pairs.size()] * state[i + pairs.size()];
        return direct * in + (pairs[0] + pairs[1]) + (pairs[2] + pairs[3]);
    }

private:
    static constexpr size_t sections = 8;

    float direct = 1;
    std::array<float, sections> keep{}, weight{}, state{};
};

}  // namespace react2ap
