// The part of the reverb that rings: four all-pass stages, then a feedback delay network of eight
// lines, or for springs a short loop per channel with a dispersive all-pass chain.
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <vector>

#include "dsp/delay_line.h"
#include "dsp/one_pole.h"
#include "engine/block.h"

namespace react2ap {

struct ReverbAlgorithm {
    std::array<double, 8> lines;      // In ms, at a size of 100 %. Springs use the first two.
    std::array<double, 4> diffusers;  // In ms.
    double highDecay;                 // The decay time far above `damping`, relative to `decay`.
    bool spring;
};

// In the option order of the algorithm setting. Changing a number needs a new block version.
inline constexpr std::array<ReverbAlgorithm, 4> reverbAlgorithms{{
    {{23.1, 27.7, 31.3, 35.9, 39.7, 44.3, 48.1, 53.9}, {1.7, 2.9, 4.3, 6.1}, 0.3, false},
    {{61.0, 68.9, 74.3, 82.7, 89.1, 97.3, 104.9, 113.3}, {3.1, 4.7, 6.9, 9.7}, 0.2, false},
    {{13.7, 17.9, 21.1, 24.7, 29.3, 33.1, 37.3, 41.9}, {1.3, 2.3, 3.7, 5.3}, 0.4, false},
    {{37.1, 41.3, 0, 0, 0, 0, 0, 0}, {1.1, 1.9, 2.9, 4.3}, 0.4, true},
}};

// The settings at one grid point.
struct ReverbValues {
    double size = 0, decay = 1, lowDecay = 100, damping = 20000, diffusion = 0, modulation = 0;
    double freeze = 0;  // From 0 to 1. At 1 nothing enters and nothing is lost.

    bool operator==(const ReverbValues&) const = default;
};

class ReverbTank {
public:
    using Pair = std::array<float, 2>;

    void prepare(double rate) {
        sampleRate = rate;
        for (auto& line : lines) line.prepare(static_cast<int>(std::ceil(toSamples(longestLine + maxDepth))) + 4, 1);
        for (auto& stage : diffusers)
            stage.prepare(static_cast<int>(std::ceil(toSamples(longestDiffuser * rightShift))) + 1, 1);
        stretch = std::max(1, static_cast<int>(std::lround(rate / (2 * springTop))));
        chain.assign(static_cast<size_t>(stretch) * chainStages, {});
        approach = 1 - std::exp(-controlInterval / (sizeSeconds * rate));
        lowpassCoefficient = OnePole::coefficient(springCutoff, rate);
    }

    void reset(size_t index, const ReverbValues& wanted, int64_t clock) {
        for (auto& line : lines) line.reset();
        for (auto& stage : diffusers) stage.reset();
        lowFilters = highFilters = {};
        inputFilters = {};
        std::fill(chain.begin(), chain.end(), Pair{});
        chainPosition = 0;
        settle(index, wanted, clock);
    }

    // Jumps to the values without clearing the sound. Only for a tank that is still silent.
    void settle(size_t index, const ReverbValues& wanted, int64_t clock) {
        algorithm = &reverbAlgorithms[index];
        for (size_t s = 0; s < 4; ++s)
            diffuserAges[s] = {wholeSamples(algorithm->diffusers[s]), wholeSamples(algorithm->diffusers[s] * rightShift)};
        for (size_t i = 0; i < count(); ++i) positions[i] = target(i, wanted.size);
        values = wanted;
        start = end = pointFor(wanted);
        delayStart = delayEnd = delaysFor(clock);
        steady = true;
    }

    // Call at every grid point with the values of the next one.
    void startSegment(const ReverbValues& wanted, int64_t clock) {
        bool changed = !(wanted == values);
        for (size_t i = 0; i < count(); ++i) {
            const double distance = target(i, wanted.size) - positions[i];
            if (distance == 0) continue;
            changed = true;
            // At most half a sample per sample, so a new size bends the pitch instead of clicking.
            positions[i] = std::fabs(distance) < 0.01
                               ? target(i, wanted.size)
                               : positions[i] + std::clamp(distance * approach, -0.5 * controlInterval, 0.5 * controlInterval);
        }
        values = wanted;
        start = end;
        if (changed) end = pointFor(wanted);
        steady = !changed;
        delayStart = delayEnd;
        delayEnd = delaysFor(clock);
    }

    // `at` counts from the last grid point.
    Pair process(const Pair& input, int at) {
        const float t = static_cast<float>(at) / static_cast<float>(controlInterval);
        if (!steady) between(t);
        const Point& p = steady ? end : current;
        const Pair diffused = diffuse(input, p);
        return algorithm->spring ? runSpring(diffused, p, t) : runNetwork(diffused, p, t);
    }

    int64_t tailSamples() const {
        double slowest = 0, trip = 0;
        for (size_t i = 0; i < count(); ++i) {
            const double longest = positions[i] + chainDelay() * slowestShare;
            slowest = std::max(slowest, longest / (positions[i] + chainDelay()));
            trip = std::max(trip, longest);
        }
        double samples = 2 * values.decay * std::max(1.0, values.lowDecay / 100) * sampleRate * slowest;
        samples += trip + toSamples(maxDepth);
        for (const auto& ages : diffuserAges) samples += ages[1];
        return static_cast<int64_t>(std::ceil(samples));
    }

private:
    static constexpr double longestLine = 113.3, longestDiffuser = 9.7;
    static constexpr double rightShift = 1.09;  // The right diffusers are a little longer.
    static constexpr double maxDepth = 0.4;     // Of the modulation, in ms.
    static constexpr double sizeSeconds = 0.2;
    static constexpr double lowCrossover = 250;
    static constexpr double maxDiffusion = 0.75;
    // Springs carry sound up to `springTop`, and the frequencies just below it arrive last.
    static constexpr double springTop = 4500, springCutoff = 4000;
    static constexpr size_t chainStages = 40;
    static constexpr float chainCoefficient = 0.6f;
    static constexpr double slowestShare = 4;  // (1 + a) / (1 - a): the longest delay over the mean one.

    // Everything that is interpolated between grid points.
    struct Point {
        std::array<float, 8> gain{}, low{}, high{};  // low and high are relative to gain.
        std::array<float, 4> diffusion{};
        float input = 0, lowCoefficient = 0, highCoefficient = 0;
    };

    double toSamples(double milliseconds) const { return milliseconds * sampleRate / 1000; }
    int wholeSamples(double milliseconds) const {
        return std::max(1, static_cast<int>(std::lround(toSamples(milliseconds))));
    }
    size_t count() const { return algorithm->spring ? 2 : 8; }
    double chainDelay() const { return algorithm->spring ? static_cast<double>(chain.size()) : 0; }

    // Whole samples, so that resting lines need no interpolation, which would dull a frozen sound.
    double target(size_t line, double size) const {
        return std::round(toSamples(algorithm->lines[line]) * (0.3 + 0.7 * size / 100));
    }

    // The gain that makes a loop of `samples` fall by 60 dB in `seconds`.
    double loss(double samples, double seconds) const { return std::pow(10.0, -3 * samples / (seconds * sampleRate)); }

    Point pointFor(const ReverbValues& v) const {
        Point p;
        double mean = 0;
        for (size_t i = 0; i < count(); ++i) {
            const double trip = positions[i] + chainDelay();
            mean += trip / static_cast<double>(count());
            const auto held = [&](double seconds) {
                const double gain = loss(trip, seconds);
                return gain + (1 - gain) * v.freeze;
            };
            const double gain = held(v.decay);
            p.gain[i] = static_cast<float>(gain);
            p.low[i] = static_cast<float>(held(v.decay * v.lowDecay / 100) / gain);
            p.high[i] = static_cast<float>(held(v.decay * algorithm->highDecay) / gain);
        }
        // Diffusers must not ring longer than the reverb.
        for (size_t s = 0; s < 4; ++s)
            p.diffusion[s] = static_cast<float>(
                std::min(maxDiffusion * v.diffusion / 100, loss(diffuserAges[s][1], v.decay * 0.5)));
        // Steady noise comes out about as loud as it went in, whatever the decay.
        const double gain = loss(mean, v.decay);
        p.input = static_cast<float>(std::sqrt(1 - gain * gain) * (algorithm->spring ? 1 : 0.5) * (1 - v.freeze));
        p.lowCoefficient = OnePole::coefficient(lowCrossover, sampleRate);
        p.highCoefficient = OnePole::coefficient(v.damping, sampleRate);
        return p;
    }

    std::array<double, 8> delaysFor(int64_t clock) const {
        auto delays = positions;
        const double depth = toSamples(maxDepth) * values.modulation / 100 * (1 - values.freeze);
        if (depth == 0) return delays;
        const double seconds = static_cast<double>(clock) / sampleRate;
        for (size_t i = 0; i < count(); ++i) {
            const auto n = static_cast<double>(i);
            delays[i] += depth * std::sin(2 * std::numbers::pi * ((0.31 + 0.13 * n) * seconds + n / 8));
        }
        return delays;
    }

    void between(float t) {
        const auto blend = [t](float a, float b) { return a + (b - a) * t; };
        for (size_t i = 0; i < 8; ++i) {
            current.gain[i] = blend(start.gain[i], end.gain[i]);
            current.low[i] = blend(start.low[i], end.low[i]);
            current.high[i] = blend(start.high[i], end.high[i]);
        }
        for (size_t s = 0; s < 4; ++s) current.diffusion[s] = blend(start.diffusion[s], end.diffusion[s]);
        current.input = blend(start.input, end.input);
        current.lowCoefficient = blend(start.lowCoefficient, end.lowCoefficient);
        current.highCoefficient = blend(start.highCoefficient, end.highCoefficient);
    }

    Pair diffuse(Pair x, const Point& p) {
        for (size_t s = 0; s < 4; ++s) {
            Pair written;
            for (size_t c = 0; c < 2; ++c) {
                const float old = diffusers[s].at(c, diffuserAges[s][c]);
                written[c] = x[c] - p.diffusion[s] * old;
                x[c] = old + p.diffusion[s] * written[c];
            }
            diffusers[s].push(written);
        }
        return x;
    }

    // The end of one line. The caller applies `gain` to what goes back in, but not to the output,
    // so that a short decay does not make the first pass quieter.
    float readLine(size_t i, const Point& p, float t) {
        const double delay = delayStart[i] + (delayEnd[i] - delayStart[i]) * static_cast<double>(t);
        float x = lines[i / 2].interpolated(i % 2, delay);
        x += (p.low[i] - 1) * lowFilters[i].lowpass(x, p.lowCoefficient);
        x += (1 - p.high[i]) * (highFilters[i].lowpass(x, p.highCoefficient) - x);
        return x;
    }

    Pair runNetwork(const Pair& input, const Point& p, float t) {
        std::array<float, 8> x;
        for (size_t i = 0; i < 8; ++i) x[i] = readLine(i, p, t);
        const Pair output{x[0] - x[2] + x[4] - x[6], x[1] - x[3] + x[5] - x[7]};
        for (size_t i = 0; i < 8; ++i) x[i] *= p.gain[i];
        for (size_t half = 1; half < 8; half *= 2)  // Hadamard matrix.
            for (size_t i = 0; i < 8; ++i)
                if ((i & half) == 0) {
                    const float a = x[i], b = x[i + half];
                    x[i] = a + b;
                    x[i + half] = a - b;
                }
        constexpr float scale = 0.35355339f;
        for (size_t i = 0; i < 4; ++i)
            lines[i].push({x[2 * i] * scale + input[0] * p.input, x[2 * i + 1] * scale + input[1] * p.input});
        return output;
    }

    Pair runSpring(Pair input, const Point& p, float t) {
        Pair x{readLine(0, p, t), readLine(1, p, t)};
        for (size_t s = 0; s < chainStages; ++s) {
            auto& state = chain[s * static_cast<size_t>(stretch) + static_cast<size_t>(chainPosition)];
            for (size_t c = 0; c < 2; ++c) {
                const float written = x[c] - chainCoefficient * state[c];
                x[c] = state[c] + chainCoefficient * written;
                state[c] = written;
            }
        }
        chainPosition = chainPosition + 1 == stretch ? 0 : chainPosition + 1;
        for (size_t c = 0; c < 2; ++c)
            for (auto& filter : inputFilters[c]) input[c] = filter.lowpass(input[c], lowpassCoefficient);
        constexpr float straight = 0.9f, crossed = 0.43588989f;  // A rotation, so nothing is lost.
        const Pair kept{x[0] * p.gain[0], x[1] * p.gain[1]};
        lines[0].push({straight * kept[0] - crossed * kept[1] + input[0] * p.input,
                       crossed * kept[0] + straight * kept[1] + input[1] * p.input});
        return x;
    }

    const ReverbAlgorithm* algorithm = &reverbAlgorithms[0];
    double sampleRate = 48000;
    double approach = 1;
    ReverbValues values;
    Point start, end, current;
    bool steady = true;  // start and end are equal.
    std::array<double, 8> positions{}, delayStart{}, delayEnd{};  // In samples.
    std::array<DelayLine, 4> lines;  // Two lines each.
    std::array<OnePole, 8> lowFilters, highFilters;
    std::array<DelayLine, 4> diffusers;
    std::array<std::array<int, 2>, 4> diffuserAges{};
    std::vector<Pair> chain;  // `stretch` samples for each stage.
    int stretch = 1, chainPosition = 0;
    std::array<std::array<OnePole, 2>, 2> inputFilters;
    float lowpassCoefficient = 0;
};

}  // namespace react2ap
