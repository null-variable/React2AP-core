// Band-pass filters at logarithmic distances, calculated four at a time.
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstddef>
#include <numbers>

#include "dsp/svf.h"

namespace react2ap {

// One value for each of four bands. Loops over them compile to SIMD instructions.
using Lanes = std::array<float, 4>;

// Two state variable filters in a row for each of four bands.
struct BandCoefficients {
    struct Stage {
        Lanes gain{}, a1{}, a2{}, a3{};  // The gain belongs to the input, so that the states stay near the level of the sound.
    };
    std::array<Stage, 2> stages;

    static BandCoefficients blend(const BandCoefficients& a, const BandCoefficients& b, float t) {
        BandCoefficients out;
        for (size_t s = 0; s < 2; ++s)
            for (const auto part : {&Stage::gain, &Stage::a1, &Stage::a2, &Stage::a3})
                for (size_t i = 0; i < 4; ++i) {
                    const float from = (a.stages[s].*part)[i];
                    (out.stages[s].*part)[i] = from + ((b.stages[s].*part)[i] - from) * t;
                }
        return out;
    }
};

class BandFilters {
public:
    void reset() { states = {}; }

    Lanes process(float input, const BandCoefficients& c) {
        Lanes x;
        x.fill(input);
        for (size_t s = 0; s < 2; ++s) {
            const auto& stage = c.stages[s];
            auto& [state1, state2] = states[s];
            for (size_t i = 0; i < 4; ++i) {
                const float v3 = x[i] * stage.gain[i] - state2[i];
                const float band = stage.a1[i] * state1[i] + stage.a2[i] * v3;
                const float low = state2[i] + stage.a2[i] * state1[i] + stage.a3[i] * v3;
                state1[i] = 2 * band - state1[i];
                state2[i] = 2 * low - state2[i];
                x[i] = band;
            }
        }
        return x;
    }

private:
    struct State {
        Lanes first{}, second{};
    };
    std::array<State, 2> states;
};

struct BandLayout {
    static constexpr size_t maxBands = 40;

    size_t count = 16;  // A multiple of 4.
    double lowest = 100, highest = 8000;  // The centres of the outer bands in Hz.
    double sampleRate = 48000;

    double step() const { return std::pow(highest / lowest, 1.0 / static_cast<double>(count - 1)); }
    double centre(size_t band) const { return lowest * std::pow(step(), static_cast<double>(band)); }
};

struct BandDesign {
    std::array<BandCoefficients, BandLayout::maxBands / 4> groups;
    double decaySamples = 0;  // The time in which the slowest band falls to 1/e.
};

// At a `width` of 1 neighbours meet at -3 dB. `shift` moves all centres by a factor. `whiten` makes white
// noise with an RMS of 1 equally loud in all bands.
inline BandDesign designBands(const BandLayout& layout, double width, double shift, bool whiten) {
    // A Chebyshev low-pass with 0.5 dB of ripple and -3 dB at 1. Unlike a Butterworth filter it leaves
    // some room below -24 dB at the distance of two bands, where the bilinear transform takes a little.
    constexpr std::complex<double> prototype{-0.49226, 0.6934};

    BandDesign design;
    const double rate = layout.sampleRate;
    const double half = std::pow(layout.step(), width / 2);
    for (size_t band = 0; band < layout.count; ++band) {
        const double wanted = layout.centre(band) * shift;
        const double centre = std::min(wanted, 0.45 * rate);
        const double lower = std::tan(std::numbers::pi * centre / half / rate);
        const double upper = std::tan(std::numbers::pi * std::min(centre * half, 0.49 * rate) / rate);
        const double middle = std::sqrt(lower * upper);
        const std::complex<double> pole = prototype * (upper - lower);
        const std::complex<double> root = std::sqrt(pole * pole - 4 * middle * middle);

        const double gain = std::abs(prototype) * (upper - lower) / middle;
        // Bands that a shift moves out of the audible range fade out.
        double extra = std::clamp((0.45 - wanted / rate) / 0.05, 0.0, 1.0);
        if (whiten) extra /= std::sqrt(2 * centre * (half - 1 / half) / rate);
        for (size_t s = 0; s < 2; ++s) {
            const std::complex<double> place = (s == 0 ? pole + root : pole - root) / 2.0;
            const double g = std::abs(place);
            const double k = -2 * place.real() / g;
            const double a1 = 1 / (1 + g * (g + k));
            auto& stage = design.groups[band / 4].stages[s];
            const size_t lane = band % 4;
            stage.gain[lane] = static_cast<float>(s == 0 ? gain * extra : gain);
            stage.a1[lane] = static_cast<float>(a1);
            stage.a2[lane] = static_cast<float>(g * a1);
            stage.a3[lane] = static_cast<float>(g * g * a1);
            design.decaySamples = std::max(design.decaySamples, 1 / (-2 * place.real()));
        }
    }
    return design;
}

}  // namespace react2ap
