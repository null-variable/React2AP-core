// Doubles and halves the sample rate. Oversampling chains one of these for each factor of two.
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <numbers>
#include <vector>

#include "dsp/aligned_buffer.h"
#include "dsp/kaiser.h"

namespace react2ap {

// A half-band low-pass splits into two paths that run at the lower rate, one for the even and one
// for the odd samples of the higher rate. In minimum phase both are chains of first-order
// all-passes; in linear phase one is a symmetric FIR and the other a plain delay.
class Halfband {
public:
    // `passband` is the highest frequency to keep, relative to the higher rate and below 0.25.
    // Everything above 0.5 - passband is attenuated by at least 100 dB.
    void prepare(bool linearPhase, double passband, int maxFrames) {
        paths = {};
        if (linearPhase) designFir(0.5 - 2 * passband);
        else designAllpasses(0.5 - 2 * passband);
        for (auto& channel : memory)
            for (size_t i = 0; i < channel.size(); ++i) channel[i].assign(paths[i % 2].memorySize(maxFrames), 0.0f);
        for (auto& buffer : scratch) buffer.assign(static_cast<size_t>(maxFrames), 0.0f);
    }

    void reset() {
        for (auto& channel : memory)
            for (auto& m : channel) std::fill(m.begin(), m.end(), 0.0f);
    }

    // Of going up and down again, in samples of the higher rate. At 0 Hz for minimum phase.
    double delay() const { return roundTrip; }
    // How long going up and down rings after that, in samples of the lower rate.
    double decay() const { return ringing; }

    // Writes 2 * frames samples.
    void up(size_t channel, const float* input, float* output, int frames) {
        float* a = scratch[0].data();
        float* b = scratch[1].data();
        paths[0].run(memory[channel][0], input, a, frames);
        paths[1].run(memory[channel][1], input, b, frames);
        for (int i = 0; i < frames; ++i) {
            output[2 * i] = a[i];
            output[2 * i + 1] = b[i];
        }
    }

    // Reads 2 * frames samples.
    void down(size_t channel, const float* input, float* output, int frames) {
        float* a = scratch[0].data();
        float* b = scratch[1].data();
        float* even = scratch[2].data();
        float* odd = scratch[3].data();
        for (int i = 0; i < frames; ++i) {
            even[i] = input[2 * i];
            odd[i] = input[2 * i + 1];
        }
        paths[0].run(memory[channel][2], odd, a, frames);
        paths[1].run(memory[channel][3], even, b, frames);
        for (int i = 0; i < frames; ++i) output[i] = 0.5f * (a[i] + b[i]);
    }

private:
    // In dB. The Kaiser formulas are estimates and miss by several dB for short filters.
    static constexpr double allpassAttenuation = 106;
    static constexpr double firAttenuation = 112;

    struct Path {
        std::vector<float> allpasses;
        std::vector<float> taps;
        int delay = 0;  // Used when there is nothing else.

        size_t history() const { return taps.empty() ? static_cast<size_t>(delay) : taps.size() - 1; }
        size_t memorySize(int maxFrames) const {
            return allpasses.empty() ? history() + static_cast<size_t>(maxFrames) : 2 * allpasses.size();
        }

        void run(AlignedBuffer& m, const float* input, float* output, int frames) const {
            if (!allpasses.empty()) {
                for (int i = 0; i < frames; ++i) {
                    float value = input[i];
                    for (size_t s = 0; s < allpasses.size(); ++s) {
                        const float next = allpasses[s] * (value - m[2 * s + 1]) + m[2 * s];
                        m[2 * s] = value;
                        m[2 * s + 1] = next;
                        value = next;
                    }
                    output[i] = value;
                }
                return;
            }
            const size_t past = history();
            float* now = m.data() + past;
            std::copy_n(input, frames, now);
            if (taps.empty()) {
                std::copy_n(m.data(), frames, output);
            } else {
                std::fill_n(output, frames, 0.0f);
                for (size_t t = 0; t < taps.size(); ++t) {
                    const float* from = now - t;
                    const float tap = taps[t];
                    for (int i = 0; i < frames; ++i) output[i] += tap * from[i];
                }
            }
            std::copy_n(m.data() + frames, past, m.data());
        }
    };

    // An elliptic half-band filter, after Valenzuela and Constantinides, "Digital signal processing
    // schemes for efficient interpolation and decimation" (1983).
    void designAllpasses(double transition) {
        const double root = std::tan((1 - 2 * transition) * std::numbers::pi / 4);
        const double k = root * root;
        const double kk = std::pow(1 - k * k, 0.25);
        const double e = 0.5 * (1 - kk) / (1 + kk);
        const double e4 = e * e * e * e;
        const double q = e * (1 + e4 * (2 + e4 * (15 + 150 * e4)));
        const double power = std::pow(10, -allpassAttenuation / 10);
        const double a = power / (1 - power);
        int order = static_cast<int>(std::ceil(std::log(a * a / 16) / std::log(q)));
        order = std::max(5, order + 1 - order % 2);  // Odd, with an all-pass in each path.

        double slowest = 0;
        roundTrip = 0;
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
            const double coefficient = (1 - x) / (1 + x);
            paths[c % 2 == 1 ? 0 : 1].allpasses.push_back(static_cast<float>(coefficient));
            roundTrip += 2 * (1 - coefficient) / (1 + coefficient);
            slowest = std::max(slowest, coefficient);
        }
        ringing = 2 * std::log(1e8) / -std::log(slowest);
    }

    // A sinc with a Kaiser window. Every second tap is zero, apart from the one in the middle.
    void designFir(double transition) {
        const int length = static_cast<int>(std::ceil((firAttenuation - 7.95) / (14.36 * transition))) + 1;
        const int half = length / 4 + 1;  // The full filter has 4 * half - 1 taps.
        const double beta = 0.1102 * (firAttenuation - 8.7);
        std::vector<double> wanted;
        double sum = 0;
        for (int i = 0; i < 2 * half; ++i) {
            const double n = 2 * i - (2 * half - 1);
            const double position = n / (2 * half);
            const double window = kaiserWindow(beta, position);
            wanted.push_back(std::sin(std::numbers::pi * n / 2) / n * window);
            sum += wanted.back();
        }
        for (const double tap : wanted) paths[0].taps.push_back(static_cast<float>(tap / sum));
        paths[1].delay = half - 1;
        roundTrip = 4 * half - 3;
        ringing = 2 * half;
    }

    std::array<Path, 2> paths;
    std::array<std::array<AlignedBuffer, 4>, 2> memory;  // For each channel: two paths up, two down.
    std::array<AlignedBuffer, 4> scratch;
    double roundTrip = 0;
    double ringing = 0;
};

}  // namespace react2ap
