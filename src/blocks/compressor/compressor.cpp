#include <algorithm>
#include <array>
#include <cmath>

#include "blocks/reduction_stream.h"
#include "blocks/registry.h"
#include "dsp/crossfade.h"
#include "dsp/decibels.h"
#include "dsp/dynamics.h"
#include "engine/signal_path.h"

namespace react2ap {
namespace {

// The gain in dB for a level. `slope` is 1 / ratio - 1.
float curve(float level, float threshold, float slope, float knee) {
    const float over = level - threshold;
    if (2 * over <= -knee) return 0;
    if (2 * over < knee) return slope * (over + knee / 2) * (over + knee / 2) / (2 * knee);
    return slope * over;
}

class Compressor final : public Block {
public:
    explicit Compressor(const Settings& settings)
        : threshold(settings["threshold"]),
          ratio(settings["ratio"]),
          knee(settings["knee"]),
          attack(settings["attack"]),
          release(settings["release"]),
          autoRelease(settings["autoRelease"]),
          makeup(settings["makeup"]),
          autoMakeup(settings["autoMakeup"]),
          topology(settings["topology"]),
          lookahead(settings["lookahead"]),
          detector(settings) {}

    void prepare(const PrepareInfo& info) override {
        sampleRate = info.sampleRate;
        hasSidechain = info.hasSidechain;
        latency = lookaheadSamples(lookaheadTimes[static_cast<size_t>(lookahead.value())], sampleRate);
        delay.prepare(latency, info.inputChannels, info.maxFrames);
        detector.prepare(sampleRate);
        for (auto* time : {&attackTime, &releaseTime, &fastTime}) time->prepare(sampleRate);
        autoMakeupFade.prepare(sampleRate);
        reduction.prepare(info.outputChannels);
        reset();
    }

    void reset() override {
        delay.reset();
        detector.reset();
        autoMakeupFade.snap(autoMakeup.value());
        states = {};
        lastOutput = {};
        reduction.reset();
    }

    void process(const ProcessArgs& args) override {
        const auto& out = args.output();
        const bool fromOutput = topology.value() != 0 && !hasSidechain;
        const auto& key = args.inputs[hasSidechain ? 1 : 0];
        const auto audio = delay.run(args.inputs[0], args.frames);
        forEachSegment(args.phase, args.frames, [&](int segment, int first, int count, int phase) {
            const Curves curves(*this, segment);
            // Detecting the output needs each output sample before the next one.
            const int step = fromOutput ? 1 : count;
            std::array<float, 2> lowest{};
            for (int done = 0; done < count; done += step) {
                SegmentBuffer levels;
                const int keyChannels = fromOutput ? out.channelCount : key.channelCount;
                for (size_t c = 0; c < static_cast<size_t>(keyChannels); ++c) {
                    if (fromOutput) levels[c][0] = lastOutput[c];
                    else std::copy_n(key.channels[c] + first, count, levels[c].begin());
                }
                const int shared = detector.process(levels, keyChannels, out.channelCount, segment, phase + done, step);
                apply(curves, levels, shared, audio, out, first + done, phase + done, step, lowest);
            }
            reduction.add(lowest);
        });
        reduction.publish();
    }

    StreamSource* stream() override { return &reduction; }

    int latencySamples() const override { return latency; }
    int64_t tailSamples() const override {
        return static_cast<int64_t>(std::ceil(release.value() * 7 * sampleRate / 1000));
    }

private:
    struct State {
        float gain = 0;  // In dB, 0 or less.
        float slow = 0;  // The slow branch of the automatic release.
    };

    struct Curves {
        Curves(Compressor& b, int s)
            : threshold(b.threshold, s),
              slope(1 / b.ratio.segmentStart(s) - 1, 1 / b.ratio.segmentEnd(s) - 1),
              knee(b.knee, s),
              makeup(b.makeup, s),
              attack(b.attackTime.glide(b.attack, s)),
              release(b.releaseTime.glide(b.release, s)),
              fast(b.fastTime.glide(b.release, s, 0.1)) {}

        Glide threshold, slope, knee, makeup, attack, release, fast;
    };

    void apply(const Curves& curves, const SegmentBuffer& levels, int levelCount, const AudioView& audio,
               const OutputView& out, int first, int phase, int count, std::array<float, 2>& lowest) {
        const auto channels = static_cast<size_t>(out.channelCount);
        const bool automatic = autoRelease.value() != 0;
        // Linked channels share the calculation, but only after their own gains have met.
        const bool together = levelCount == 1 && std::fabs(states[0].gain - states[1].gain) < 1e-5f &&
                              std::fabs(states[0].slow - states[1].slow) < 1e-5f;
        for (int i = 0; i < count; ++i) {
            const int at = phase + i;
            const float limit = curves.threshold(at), slope = curves.slope(at);
            // Brings a signal at 0 dBFS back to where it was.
            const float extra = curves.makeup(at) + autoMakeupFade.next(autoMakeup.value()) * slope * limit;
            float factor = 1;
            for (size_t c = 0; c < channels; ++c) {
                if (c == 0 || !together) {
                    const float level = levels[c < static_cast<size_t>(levelCount) ? c : 0][static_cast<size_t>(i)];
                    const float wanted = curve(toDecibels(level), limit, slope, curves.knee(at));
                    factor = fromDecibels(smooth(states[c], wanted, curves, at, automatic));
                } else {
                    states[c] = states[0];
                }
                lowest[c] = std::min({lowest[c], states[c].gain, states[c].slow});
                const float sample = audio.channels[c][first + i] * factor;
                lastOutput[c] = sample;  // Without the make-up gain, which must not change the detection.
                out.channels[c][first + i] = sample * fromDecibels(extra);
            }
        }
    }

    // With the automatic release, short peaks recover ten times faster. Only a reduction that lasts
    // fills the slow branch, which then recovers in the time that was set.
    static float smooth(State& state, float wanted, const Curves& curves, int at, bool automatic) {
        const auto follow = [&](float& value, const Glide& down, const Glide& up) {
            value = wanted + (value - wanted) * (wanted < value ? down(at) : up(at));
        };
        if (!automatic) {
            state.gain = std::min(state.gain, state.slow);
            state.slow = 0;
            follow(state.gain, curves.attack, curves.release);
            return state.gain;
        }
        follow(state.gain, curves.attack, curves.fast);
        follow(state.slow, curves.release, curves.release);
        return std::min(state.gain, state.slow);
    }

    const Setting& threshold;
    const Setting& ratio;
    const Setting& knee;
    const Setting& attack;
    const Setting& release;
    const Setting& autoRelease;
    const Setting& makeup;
    const Setting& autoMakeup;
    const Setting& topology;
    const Setting& lookahead;
    LevelDetector detector;
    SmoothingTime attackTime, releaseTime, fastTime;
    Crossfade autoMakeupFade;
    AlignmentDelay delay;
    std::array<State, 2> states;
    ReductionStream reduction;
    std::array<float, 2> lastOutput{};
    double sampleRate = 48000;
    int latency = 0;
    bool hasSidechain = false;
};

}  // namespace

std::unique_ptr<Block> makeCompressor(const Settings& settings) { return std::make_unique<Compressor>(settings); }

}  // namespace react2ap
