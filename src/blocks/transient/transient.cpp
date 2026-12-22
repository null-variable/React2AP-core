#include <algorithm>
#include <array>
#include <cmath>

#include "blocks/reduction_stream.h"
#include "blocks/registry.h"
#include "dsp/decibels.h"
#include "dsp/dynamics.h"

namespace react2ap {
namespace {

constexpr float mostGain = 12;        // In dB, at 100 %.
constexpr float fullDifference = 12;  // Envelopes this many dB apart get the whole gain.
constexpr double peakRelease = 30;    // In ms. Bridges the gaps between the peaks of low notes.
constexpr double holdRelease = 1000;  // In ms. Sound that fades faster than this counts as sustain.

// Only compares envelopes with each other, so the input level does not matter.
class Transient final : public Block {
public:
    explicit Transient(const Settings& settings)
        : attack(settings["attack"]),
          sustain(settings["sustain"]),
          speed(settings["speed"]),
          stereoLink(settings["stereoLink"]) {}

    void prepare(const PrepareInfo& info) override {
        hasSidechain = info.hasSidechain;
        fastTime.prepare(info.sampleRate);
        slowTime.prepare(info.sampleRate);
        peakKeep = static_cast<float>(std::exp(-1000 / (peakRelease * info.sampleRate)));
        holdKeep = static_cast<float>(std::exp(-1000 / (holdRelease * info.sampleRate)));
        reduction.prepare(info.outputChannels);
        reset();
    }

    void reset() override {
        states = {};
        reduction.reset();
    }

    void process(const ProcessArgs& args) override {
        const auto& in = args.inputs[0];
        const auto& out = args.output();
        const auto& key = args.inputs[hasSidechain ? 1 : 0];
        forEachSegment(args.phase, args.frames, [&](int segment, int first, int count, int phase) {
            SegmentBuffer levels;
            for (size_t c = 0; c < static_cast<size_t>(key.channelCount); ++c)
                for (int i = 0; i < count; ++i)
                    levels[c][static_cast<size_t>(i)] = std::fabs(key.channels[c][first + i]);
            const auto levelCount = static_cast<size_t>(linkLevels(levels, key.channelCount, out.channelCount,
                                                                   linkShare(stereoLink, segment), phase, count));
            const bool together = levelCount == 1 && states[0].isCloseTo(states[1]);

            const Glide attackShare(attack.segmentStart(segment) / 100, attack.segmentEnd(segment) / 100);
            const Glide sustainShare(sustain.segmentStart(segment) / 100, sustain.segmentEnd(segment) / 100);
            const Glide fastKeep = fastTime.glide(speed, segment, 0.1), slowKeep = slowTime.glide(speed, segment);
            std::array<float, 2> lowest{1, 1};
            for (int i = 0; i < count; ++i) {
                const int at = phase + i;
                float factor = 1;
                for (size_t c = 0; c < static_cast<size_t>(out.channelCount); ++c) {
                    auto& state = states[c];
                    if (c == 0 || !together) {
                        state.follow(levels[c < levelCount ? c : 0][static_cast<size_t>(i)], fastKeep(at), slowKeep(at),
                                     peakKeep, holdKeep);
                        const float slow = toDecibels(state.slow);
                        factor = fromDecibels(mostGain * (attackShare(at) * share(toDecibels(state.fast) - slow) +
                                                          sustainShare(at) * share(toDecibels(state.hold) - slow)));
                    } else {
                        state = states[0];
                    }
                    lowest[c] = std::min(lowest[c], factor);
                    out.channels[c][first + i] = in.channels[c][first + i] * factor;
                }
            }
            reduction.add({toDecibels(lowest[0]), toDecibels(lowest[1])});
        });
        reduction.publish();
    }

    StreamSource* stream() override { return &reduction; }

private:
    struct State {
        float peak = 0;
        float fast = 0, slow = 0;  // Both follow `peak`. The fast one is ahead during an attack.
        float hold = 0;            // Falls slowly, so it stays above `slow` while the sound fades.

        // The factors say how much of each value stays per sample.
        void follow(float level, float keepFast, float keepSlow, float keepPeak, float keepHold) {
            peak = std::max(level, peak * keepPeak);
            fast = peak + (fast - peak) * keepFast;
            slow = peak + (slow - peak) * keepSlow;
            hold = std::max(slow, hold * keepHold);
        }

        bool isCloseTo(const State& other) const {
            const auto close = [](float a, float b) { return std::fabs(a - b) <= 1e-6f * std::max(a, b); };
            return close(peak, other.peak) && close(fast, other.fast) && close(slow, other.slow) &&
                   close(hold, other.hold);
        }
    };

    static float share(float difference) { return std::clamp(difference / fullDifference, 0.0f, 1.0f); }

    const Setting& attack;
    const Setting& sustain;
    const Setting& speed;
    const Setting& stereoLink;
    SmoothingTime fastTime, slowTime;
    std::array<State, 2> states;
    ReductionStream reduction;
    float peakKeep = 0, holdKeep = 0;
    bool hasSidechain = false;
};

}  // namespace

std::unique_ptr<Block> makeTransient(const Settings& settings) { return std::make_unique<Transient>(settings); }

}  // namespace react2ap
