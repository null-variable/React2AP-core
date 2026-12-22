#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <vector>

#include "blocks/reduction_stream.h"
#include "blocks/registry.h"
#include "dsp/decibels.h"
#include "dsp/dynamics.h"
#include "dsp/true_peak.h"
#include "engine/signal_path.h"

namespace react2ap {
namespace {

// The smallest of the last `window` values.
class SlidingMinimum {
public:
    void prepare(int newWindow) {
        window = newWindow;
        entries.assign(static_cast<size_t>(window) + 1, {});
        reset();
    }

    void reset() {
        first = count = 0;
        now = 0;
    }

    float next(float value) {
        // A value can never be the minimum again once a smaller one follows it.
        while (count > 0 && at(count - 1).value >= value) --count;
        at(count++) = {value, now};
        if (at(0).time + window <= now) {
            first = (first + 1) % entries.size();
            --count;
        }
        ++now;
        return at(0).value;
    }

private:
    struct Entry {
        float value = 1;
        int64_t time = 0;
    };

    Entry& at(size_t index) {
        const size_t i = first + index;
        return entries[i < entries.size() ? i : i - entries.size()];
    }

    std::vector<Entry> entries;  // Values rise from the first to the last.
    size_t first = 0, count = 0;
    int64_t now = 0;
    int window = 1;
};

// Turns the gain each sample needs into a smooth one. The minimum over the lookahead holds every
// dip for as long as the average takes to get there, so the result is low enough in time.
class SmoothGain {
public:
    void prepare(int lookahead, int spread) {
        minimum.prepare(lookahead + 1 + spread);
        average.assign(static_cast<size_t>(lookahead) + 1, 1.0f);
        reset();
    }

    void reset() {
        minimum.reset();
        std::fill(average.begin(), average.end(), 1.0f);
        position = 0;
        sum = static_cast<double>(average.size());
        sinceStart = 0;
        released = 0;
        gain = 1;
    }

    float next(float wanted, float keep) {
        const float lowest = minimum.next(wanted);
        float value = 1;
        if (lowest < 1 || released < -1e-5f) {
            const float decibels = toDecibels(lowest);
            released = decibels < released ? decibels : decibels + (released - decibels) * keep;
            value = std::min(lowest, fromDecibels(released));
        } else {
            released = 0;
        }

        sum += static_cast<double>(value) - static_cast<double>(average[position]);
        sinceStart += static_cast<double>(value);
        average[position] = value;
        if (++position == average.size()) {
            // Replaces the running sum by one without subtractions, so rounding cannot pile up.
            position = 0;
            sum = sinceStart;
            sinceStart = 0;
        }
        gain = static_cast<float>(sum / static_cast<double>(average.size()));
        return gain;
    }

    // Only meaningful once both have had the same input for the whole lookahead.
    bool isCloseTo(const SmoothGain& other) const {
        return std::fabs(released - other.released) < 1e-5f && std::fabs(gain - other.gain) < 1e-6f;
    }

private:
    SlidingMinimum minimum;
    std::vector<float> average;
    size_t position = 0;
    double sum = 0;
    double sinceStart = 0;  // Of the values since the start of the buffer.
    float released = 0;     // In dB.
    float gain = 1;
};

class Limiter final : public Block {
public:
    explicit Limiter(const Settings& settings)
        : ceiling(settings["ceiling"]),
          release(settings["release"]),
          truePeak(settings["truePeak"]),
          stereoLink(settings["stereoLink"]),
          lookahead(settings["lookahead"]) {}

    void prepare(const PrepareInfo& info) override {
        sampleRate = info.sampleRate;
        hasSidechain = info.hasSidechain;
        interpolates = truePeak.value() != 0;
        const int ahead = lookaheadSamples(lookaheadTimes[static_cast<size_t>(lookahead.value()) + 1], sampleRate);
        const int spread = interpolates ? TruePeakDetector::spread : 0;
        latency = ahead + (interpolates ? TruePeakDetector::delay : 0);
        historyLength = 2 * (ahead + 1) + spread;
        delay.prepare(latency, info.inputChannels, info.maxFrames);
        for (auto& gain : gains) gain.prepare(ahead, spread);
        releaseTime.prepare(sampleRate);
        reduction.prepare(info.outputChannels);
        reset();
    }

    void reset() override {
        delay.reset();
        for (auto& detector : detectors) detector.reset();
        for (auto& gain : gains) gain.reset();
        together = true;
        sharedFor = 0;
        reduction.reset();
    }

    void process(const ProcessArgs& args) override {
        const auto& out = args.output();
        const auto channels = static_cast<size_t>(out.channelCount);
        const auto audio = delay.run(args.inputs[0], args.frames);
        forEachSegment(args.phase, args.frames, [&](int segment, int first, int count, int phase) {
            SegmentBuffer levels;
            measure(args, levels, first, count);
            const int levelCount = linkLevels(levels, out.channelCount, out.channelCount,
                                              linkShare(stereoLink, segment), phase, count);
            if (channels == 2) updateSharing(levels, levelCount, phase, count);

            const Glide top = ceilingGain.glide(ceiling, segment);
            const Glide keep = releaseTime.glide(release, segment);
            std::array<float, 2> lowest{1, 1};
            for (int i = 0; i < count; ++i) {
                const float limit = top(phase + i);
                float gain = 1;
                for (size_t c = 0; c < channels; ++c) {
                    if (c == 0 || !together) {
                        const float level = levels[c][static_cast<size_t>(i)];
                        gain = gains[c].next(level > limit ? limit / level : 1.0f, keep(phase + i));
                    }
                    lowest[c] = std::min(lowest[c], gain);
                    // Only catches rounding, and a ceiling that falls faster than the lookahead.
                    out.channels[c][first + i] = std::clamp(audio.channels[c][first + i] * gain, -limit, limit);
                }
            }
            reduction.add({toDecibels(lowest[0]), toDecibels(lowest[1])});
        });
        reduction.publish();
    }

    StreamSource* stream() override { return &reduction; }
    int latencySamples() const override { return latency; }
    int64_t tailSamples() const override {
        return static_cast<int64_t>(std::ceil(release.value() * 7 * sampleRate / 1000));
    }

private:
    float levelOf(size_t detector, float sample) {
        return interpolates ? detectors[detector].next(sample) : std::fabs(sample);
    }

    // A sidechain can only turn the sound down further. The input always counts, or the output could
    // go over the ceiling.
    void measure(const ProcessArgs& args, SegmentBuffer& levels, int first, int count) {
        const auto channels = static_cast<size_t>(args.output().channelCount);
        for (size_t c = 0; c < channels; ++c)
            for (int i = 0; i < count; ++i)
                levels[c][static_cast<size_t>(i)] = levelOf(c, args.inputs[0].channels[c][first + i]);
        if (!hasSidechain) return;
        for (size_t c = 0; c < 2; ++c)
            for (int i = 0; i < count; ++i) {
                float& level = levels[std::min(c, channels - 1)][static_cast<size_t>(i)];
                level = std::max(level, levelOf(2 + c, args.inputs[1].channels[c][first + i]));
            }
    }

    // Fully linked channels share one gain, but only after their own gains have met.
    void updateSharing(SegmentBuffer& levels, int levelCount, int phase, int count) {
        if (levelCount == 2) {
            if (together) gains[1] = gains[0];  // Same sizes, so this does not allocate.
            together = false;
            sharedFor = 0;
            return;
        }
        if (together) return;
        if (phase == 0 && sharedFor >= historyLength && gains[0].isCloseTo(gains[1])) {
            together = true;
            return;
        }
        levels[1] = levels[0];
        sharedFor = std::min(sharedFor + count, historyLength);
    }

    const Setting& ceiling;
    const Setting& release;
    const Setting& truePeak;
    const Setting& stereoLink;
    const Setting& lookahead;
    std::array<TruePeakDetector, 4> detectors;  // Two for the input, two for the sidechain.
    std::array<SmoothGain, 2> gains;
    ReductionStream reduction;
    GainGlide ceilingGain;
    SmoothingTime releaseTime;
    AlignmentDelay delay;
    double sampleRate = 48000;
    int latency = 0;
    int historyLength = 0;  // How long a level can stay in a gain, the release aside.
    int sharedFor = 0;      // Samples since both channels got the same levels, up to historyLength.
    bool together = true;   // Whether the first gain serves both channels.
    bool interpolates = false;
    bool hasSidechain = false;
};

}  // namespace

std::unique_ptr<Block> makeLimiter(const Settings& settings) { return std::make_unique<Limiter>(settings); }

}  // namespace react2ap
