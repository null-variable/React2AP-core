// Runs a designed filter on up to two channels. Values glide and a new shape fades in over 10 ms.
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <cmath>
#include <utility>

#include "dsp/crossfade.h"
#include "dsp/filter_design.h"
#include "engine/block.h"

namespace react2ap {

// The samples between two grid points.
using SegmentBuffer = std::array<std::array<float, controlInterval>, 2>;

class Filter {
public:
    void prepare(double newSampleRate) {
        sampleRate = newSampleRate;
        fade.prepare(sampleRate);
    }

    void reset(const FilterShape& shape, const FilterValues& values) {
        current.start(shape);
        current.moveTo(values, sampleRate);
        fade.snap(0);
    }

    // `start` and `end` are the values at the grid points around the segment, which begins `phase`
    // samples after the first one.
    void process(SegmentBuffer& audio, int channels, const FilterShape& shape, const FilterValues& start,
                 const FilterValues& end, int phase, int count) {
        // Only at grid points, so that the output does not depend on the buffer size.
        if (phase == 0 && !fade.active() && !(shape == current.shape)) {
            std::swap(previous, current);
            current.start(shape);
            fade.request(1 - fade.target());
        }
        if (!fade.active()) {
            current.process(audio, channels, start, end, phase, count, sampleRate);
            return;
        }
        SegmentBuffer old = audio;
        previous.process(old, channels, start, end, phase, count, sampleRate);
        current.process(audio, channels, start, end, phase, count, sampleRate);
        for (size_t c = 0; c < static_cast<size_t>(channels); ++c)
            for (int i = 0; i < count; ++i) {
                const auto at = static_cast<size_t>(i);
                audio[c][at] = old[c][at] + (audio[c][at] - old[c][at]) * fade.progress(i);
            }
        fade.advance(count);
    }

    bool isOff() const { return !fade.active() && current.shape.type == FilterType::off; }

    int64_t tailSamples() const {
        double samples = current.design.decaySamples;
        if (fade.active()) samples = std::max(samples, previous.design.decaySamples);
        return static_cast<int64_t>(std::ceil(samples));
    }

private:
    struct Voice {
        FilterShape shape;
        FilterValues values;
        FilterDesign design;  // For `values`.
        bool designed = false;
        std::array<std::array<Svf, 2>, FilterDesign::maxSections> states;

        void start(const FilterShape& newShape) {
            shape = newShape;
            designed = false;
            for (auto& section : states)
                for (auto& state : section) state.reset();
        }

        void moveTo(const FilterValues& wanted, double rate) {
            if (designed && wanted == values) return;
            const auto next = designFilter(shape, wanted, rate);
            if (designed && keepsEnergy())
                for (size_t s = 0; s < static_cast<size_t>(next.count); ++s)
                    for (auto& state : states[s]) state.scale(energyFactor(design.sections[s].svf, next.sections[s].svf));
            values = wanted;
            design = next;
            designed = true;
        }

        // An all-pass gives back exactly the energy it has stored, which is its state squared times k / g.
        // Keeping that product while the coefficients change stops a falling Q from amplifying the sound
        // that a sharp resonance has collected.
        bool keepsEnergy() const { return shape.type == FilterType::allpass && shape.order == 2; }

        static float energyFactor(const SvfCoefficients& from, const SvfCoefficients& to) {
            const auto weight = [](const SvfCoefficients& c) { return c.k * c.a1 / c.a2; };
            return std::sqrt(weight(from) / weight(to));
        }

        void process(SegmentBuffer& audio, int channels, const FilterValues& start, const FilterValues& end,
                     int phase, int count, double rate) {
            const auto channel = shape.channel;
            if (channel != FilterChannel::mid && channel != FilterChannel::side) {
                const size_t first = channel == FilterChannel::right ? 1 : 0;
                const size_t last = channel == FilterChannel::left ? 1 : static_cast<size_t>(channels);
                processRange(audio, first, last, start, end, phase, count, rate);
                return;
            }
            // Adding only the change leaves the other half of the signal exact.
            const float sign = channel == FilterChannel::mid ? 1.0f : -1.0f;
            SegmentBuffer part;  // Before and after.
            for (size_t i = 0; i < static_cast<size_t>(count); ++i)
                part[0][i] = part[1][i] = (audio[0][i] + sign * audio[1][i]) * 0.5f;
            processRange(part, 1, 2, start, end, phase, count, rate);
            for (size_t i = 0; i < static_cast<size_t>(count); ++i) {
                const float change = part[1][i] - part[0][i];
                audio[0][i] += change;
                audio[1][i] += sign * change;
            }
        }

        void processRange(SegmentBuffer& audio, size_t first, size_t last, const FilterValues& start,
                          const FilterValues& end, int phase, int count, double rate) {
            moveTo(start, rate);
            if (start == end) {
                for (size_t s = 0; s < static_cast<size_t>(design.count); ++s)
                    run(states[s], audio, first, last, count, [&c = design.sections[s]](int) -> const auto& { return c; });
                return;
            }
            const auto next = designFilter(shape, end, rate);
            for (size_t s = 0; s < static_cast<size_t>(design.count); ++s) {
                const auto at = [&, s](int i) {
                    return SectionCoefficients::blend(design.sections[s], next.sections[s],
                                                      static_cast<float>(phase + i) / static_cast<float>(controlInterval));
                };
                if (keepsEnergy()) runAllpass(states[s], audio, first, last, count, at);
                else run(states[s], audio, first, last, count, at);
            }
            if (phase + count == controlInterval) {
                design = next;
                values = end;
            }
        }

        template <typename At>
        static void runAllpass(std::array<Svf, 2>& state, SegmentBuffer& audio, size_t first, size_t last, int count,
                               At&& coefficients) {
            auto now = coefficients(0);
            for (int i = 0; i < count; ++i) {
                const auto next = coefficients(i + 1);
                const float factor = energyFactor(now.svf, next.svf);
                for (size_t channel = first; channel < last; ++channel) {
                    float& sample = audio[channel][static_cast<size_t>(i)];
                    const auto out = state[channel].process(sample, now.svf);
                    sample = now.low * out.low + now.band * out.band + now.high * out.high;
                    state[channel].scale(factor);
                }
                now = next;
            }
        }

        template <typename At>
        static void run(std::array<Svf, 2>& state, SegmentBuffer& audio, size_t first, size_t last, int count,
                        At&& coefficients) {
            for (int i = 0; i < count; ++i) {
                const auto& c = coefficients(i);
                for (size_t channel = first; channel < last; ++channel) {
                    float& sample = audio[channel][static_cast<size_t>(i)];
                    const auto out = state[channel].process(sample, c.svf);
                    sample = c.low * out.low + c.band * out.band + c.high * out.high;
                }
            }
        }
    };

    double sampleRate = 48000;
    Voice current, previous;
    Crossfade fade;
};

// Runs `filter` over a whole call. `values(segment, atEnd)` gives the values at a segment's grid points.
template <typename Values>
void processFilter(Filter& filter, const ProcessArgs& args, const FilterShape& shape, Values&& values) {
    const int channels = args.output().channelCount;
    forEachSegment(args.phase, args.frames, [&](int segment, int first, int count, int phase) {
        SegmentBuffer audio;
        for (size_t c = 0; c < static_cast<size_t>(channels); ++c)
            std::copy_n(args.inputs[0].channels[c] + first, count, audio[c].begin());
        filter.process(audio, channels, shape, values(segment, false), values(segment, true), phase, count);
        for (size_t c = 0; c < static_cast<size_t>(channels); ++c)
            std::copy_n(audio[c].begin(), count, args.output().channels[c] + first);
    });
}

}  // namespace react2ap
