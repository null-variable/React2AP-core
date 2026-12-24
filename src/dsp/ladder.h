// A four-stage transistor ladder low-pass without a delay in its feedback loop. The input minus the
// feedback goes through tanh, which limits both the drive and the self-oscillation.
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstddef>
#include <cstdint>
#include <numbers>

#include "dsp/crossfade.h"
#include "dsp/fast_tanh.h"
#include "dsp/filter.h"
#include "engine/block.h"

namespace react2ap {

struct LadderValues {
    double frequency = 1000, q = std::numbers::sqrt2 / 2, drive = 0;  // The drive in dB.

    bool operator==(const LadderValues&) const = default;
};

class Ladder {
public:
    void prepare(double newSampleRate) {
        sampleRate = newSampleRate;
        slope.prepare(sampleRate);
    }

    // `steep` takes the sound after all four stages, 24 dB per octave, instead of after two.
    void reset(bool steep, const LadderValues& start) {
        states = {};
        slope.snap(steep ? 1 : 0);
        values = start;
        design = designFor(start);
    }

    // Takes the same arguments as Filter::process.
    void process(SegmentBuffer& audio, int channels, bool steep, const LadderValues& start, const LadderValues& end,
                 int phase, int count) {
        if (phase == 0) slope.request(steep ? 1 : 0);
        if (!(start == values)) {
            values = start;
            design = designFor(start);
        }
        const bool moving = !(start == end);
        const Design next = moving ? designFor(end) : design;
        for (int i = 0; i < count; ++i) {
            const auto now =
                moving ? blend(design, next, static_cast<float>(phase + i) / static_cast<float>(controlInterval)) : design;
            const float four = static_cast<float>(slope.source()) +
                               static_cast<float>(slope.target() - slope.source()) * slope.progress(i);
            for (size_t c = 0; c < static_cast<size_t>(channels); ++c) {
                float& sample = audio[c][static_cast<size_t>(i)];
                const auto out = step(states[c], sample, now);
                sample = out[0] + (out[1] - out[0]) * four;
            }
        }
        slope.advance(count);
        if (moving && phase + count == controlInterval) {
            values = end;
            design = next;
        }
    }

    int64_t tailSamples() const {
        // The poles of the analog ladder relative to its frequency, moved to the sample rate.
        const double g = static_cast<double>(design.g) / (1 - static_cast<double>(design.g));
        const double radius = std::pow(static_cast<double>(design.feedback), 0.25);
        double slowest = 0;
        for (const double angle : {std::numbers::pi / 4, 3 * std::numbers::pi / 4}) {
            const auto pole = g * (std::polar(radius, angle) - 1.0);
            slowest = std::max(slowest, std::abs((1.0 + pole) / (1.0 - pole)));
        }
        if (slowest >= 1) return infiniteTail;
        // Four equal poles hold on to the sound for longer than one, hence more than 120 dB.
        return static_cast<int64_t>(std::ceil(std::log(1e-10) / std::log(slowest)));
    }

private:
    struct Design {
        float g = 0;  // The share of its input that a stage lets through at once.
        float feedback = 0;
        float gain = 1;
    };

    Design designFor(const LadderValues& v) const {
        const double g = std::tan(std::numbers::pi * std::min(v.frequency / sampleRate, 0.49));
        // The whole range of q, 0.1 to 18, on its log scale. The ladder oscillates from 4 on.
        const double feedback = 4.2 * std::log(v.q / 0.1) / std::log(180.0);
        return {static_cast<float>(g / (1 + g)), static_cast<float>(std::max(feedback, 0.0)),
                static_cast<float>(std::pow(10.0, v.drive / 20))};
    }

    static Design blend(const Design& a, const Design& b, float amount) {
        return {a.g + (b.g - a.g) * amount, a.feedback + (b.feedback - a.feedback) * amount,
                a.gain + (b.gain - a.gain) * amount};
    }

    // Finds tanh(u) for u + a * tanh(u) = b. Both starting points lie between 0 and the solution, and
    // from there Newton's method never overshoots.
    static float solve(float b, float a) {
        const float size = std::fabs(b);
        float u = std::max(size / (1 + a), size - a);
        float result = 0;
        for (int i = 0; i < 8; ++i) {
            const float t = fastTanh(u);
            const float slopeAtU = 1 - t * t;
            const float change = (size - u - a * t) / (1 + a * slopeAtU);
            u += change;
            result = t + change * slopeAtU;  // Follows the tangent, which saves another tanh.
            if (std::fabs(change) < 1e-4f) break;  // The error is about the square of this.
        }
        return std::copysign(result, b);
    }

    // The sound after two and after four stages.
    static std::array<float, 2> step(std::array<float, 4>& s, float input, const Design& d) {
        const float g = d.g;
        const float g2 = g * g;
        // What the last stage would give without any input.
        const float stored = (1 - g) * (((s[0] * g + s[1]) * g + s[2]) * g + s[3]);
        float x = solve(d.gain * input - d.feedback * stored, d.feedback * g2 * g2);
        std::array<float, 2> out{};
        for (size_t n = 0; n < 4; ++n) {
            const float change = (x - s[n]) * g;
            x = s[n] + change;
            s[n] = x + change;
            if (n % 2 == 1) out[n / 2] = x;
        }
        return out;
    }

    double sampleRate = 48000;
    LadderValues values;
    Design design;  // For `values`.
    std::array<std::array<float, 4>, 2> states{};
    Crossfade slope;
};

}  // namespace react2ap
