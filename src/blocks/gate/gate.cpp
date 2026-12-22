#include <algorithm>
#include <array>
#include <cmath>

#include "blocks/reduction_stream.h"
#include "blocks/registry.h"
#include "dsp/decibels.h"
#include "dsp/dynamics.h"
#include "engine/signal_path.h"

namespace react2ap {
namespace {

// Gains from here down are silence. The smoothed gain never quite reaches the end of the range.
constexpr float silentGain = -79.9f;

class Gate final : public Block {
public:
    explicit Gate(const Settings& settings)
        : threshold(settings["threshold"]),
          hysteresis(settings["hysteresis"]),
          range(settings["range"]),
          attack(settings["attack"]),
          hold(settings["hold"]),
          release(settings["release"]),
          mode(settings["mode"]),
          lookahead(settings["lookahead"]),
          detector(settings) {}

    void prepare(const PrepareInfo& info) override {
        sampleRate = info.sampleRate;
        hasSidechain = info.hasSidechain;
        latency = lookaheadSamples(lookaheadTimes[static_cast<size_t>(lookahead.value())], sampleRate);
        delay.prepare(latency, info.inputChannels, info.maxFrames);
        detector.prepare(sampleRate);
        attackTime.prepare(sampleRate);
        releaseTime.prepare(sampleRate);
        reduction.prepare(info.outputChannels);
        reset();
    }

    void reset() override {
        delay.reset();
        detector.reset();
        State state;
        state.gain = isDucking() ? 0 : static_cast<float>(range.value());
        states.fill(state);
        reduction.reset();
        sleep(false);
    }

    // Silence leaves the gate closed.
    void sleep(bool bypassed) override {
        reduction.setResting(bypassed || isDucking() ? 0.0f : -static_cast<float>(range.value()));
    }

    void process(const ProcessArgs& args) override {
        const auto& out = args.output();
        const auto& key = args.inputs[hasSidechain ? 1 : 0];
        const auto audio = delay.run(args.inputs[0], args.frames);
        const bool ducking = isDucking();
        forEachSegment(args.phase, args.frames, [&](int segment, int first, int count, int phase) {
            SegmentBuffer levels;
            for (size_t c = 0; c < static_cast<size_t>(key.channelCount); ++c)
                std::copy_n(key.channels[c] + first, count, levels[c].begin());
            const auto levelCount = static_cast<size_t>(
                detector.process(levels, key.channelCount, out.channelCount, segment, phase, count));
            // Linked channels share the calculation, but only after their own gains have met.
            const bool together = levelCount == 1 && states[0].isCloseTo(states[1]);

            const Glide opening(threshold, segment), gap(hysteresis, segment), closed(range, segment), wait(hold, segment);
            const Glide attackKeep = attackTime.glide(attack, segment), releaseKeep = releaseTime.glide(release, segment);
            std::array<float, 2> lowest{};
            for (int i = 0; i < count; ++i) {
                const int at = phase + i;
                float factor = 1;
                for (size_t c = 0; c < static_cast<size_t>(out.channelCount); ++c) {
                    auto& state = states[c];
                    if (c == 0 || !together) {
                        const float level = toDecibels(levels[c < levelCount ? c : 0][static_cast<size_t>(i)]);
                        const float limit = opening(at) - (state.triggered ? gap(at) : 0);
                        if (level >= limit) {
                            state.triggered = true;
                            state.quiet = 0;
                        } else if (state.triggered) {
                            ++state.quiet;
                            state.triggered =
                                static_cast<double>(state.quiet) <= static_cast<double>(wait(at)) * sampleRate / 1000;
                        }
                        const float wanted = state.triggered == ducking ? closed(at) : 0;
                        state.gain = wanted + (state.gain - wanted) * (state.triggered ? attackKeep(at) : releaseKeep(at));
                        factor = state.gain <= silentGain ? 0 : fromDecibels(state.gain);
                    } else {
                        state = states[0];
                    }
                    lowest[c] = std::min(lowest[c], state.gain);
                    out.channels[c][first + i] = audio.channels[c][first + i] * factor;
                }
            }
            reduction.add(lowest);
        });
        reduction.publish();
    }

    StreamSource* stream() override { return &reduction; }
    int latencySamples() const override { return latency; }
    // The hold time counts too: falling asleep before it is over would close the gate early.
    int64_t tailSamples() const override {
        return static_cast<int64_t>(std::ceil((hold.value() + release.value() * 7) * sampleRate / 1000));
    }

private:
    struct State {
        bool triggered = false;  // The level went over the threshold.
        int quiet = 0;           // Samples since it was last high enough.
        float gain = 0;          // In dB.

        bool isCloseTo(const State& other) const {
            return triggered == other.triggered && (!triggered || quiet == other.quiet) &&
                   std::fabs(gain - other.gain) < 1e-5f;
        }
    };

    bool isDucking() const { return mode.value() != 0; }

    const Setting& threshold;
    const Setting& hysteresis;
    const Setting& range;
    const Setting& attack;
    const Setting& hold;
    const Setting& release;
    const Setting& mode;
    const Setting& lookahead;
    LevelDetector detector;
    SmoothingTime attackTime, releaseTime;
    AlignmentDelay delay;
    std::array<State, 2> states;
    ReductionStream reduction;
    double sampleRate = 48000;
    int latency = 0;
    bool hasSidechain = false;
};

}  // namespace

std::unique_ptr<Block> makeGate(const Settings& settings) { return std::make_unique<Gate>(settings); }

}  // namespace react2ap
