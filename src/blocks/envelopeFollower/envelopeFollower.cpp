#include <algorithm>
#include <cstddef>

#include "blocks/registry.h"
#include "dsp/decibels.h"
#include "dsp/dynamics.h"

namespace react2ap {
namespace {

class EnvelopeFollower final : public Block {
public:
    explicit EnvelopeFollower(const Settings& settings)
        : detector(settings["detector"]), attack(settings["attack"]), release(settings["release"]),
          floor(settings["floor"]), ceiling(settings["ceiling"]) {}

    void prepare(const PrepareInfo& info) override {
        port = info.hasSidechain ? 1 : 0;
        meter.prepare(info.sampleRate);
        attackTime.prepare(info.sampleRate);
        releaseTime.prepare(info.sampleRate);
        reset();
    }

    void reset() override {
        meter.reset();
        value = 0;
    }

    void process(const ProcessArgs& args) override {
        if (!args.heard) return;  // Nothing uses the value.
        const auto& in = args.inputs[port];
        const auto channels = static_cast<size_t>(in.channelCount);
        const bool rms = detector.value() != 0;
        forEachSegment(args.phase, args.frames, [&](int segment, int first, int count, int phase) {
            if (phase == 0) args.heard[segment] = static_cast<double>(value);
            for (size_t c = 0; c < channels; ++c) std::copy_n(in.channels[c] + first, count, levels[c].begin());
            meter.process(levels, in.channelCount, rms, count);

            const Glide keepUp = attackTime.glide(attack, segment);
            const Glide keepDown = releaseTime.glide(release, segment);
            const Glide low(floor, segment);
            const Glide high(highest(floor.segmentStart(segment), ceiling.segmentStart(segment)),
                             highest(floor.segmentEnd(segment), ceiling.segmentEnd(segment)));
            for (int i = 0; i < count; ++i) {
                const auto at = static_cast<size_t>(i);
                const float level = channels == 2 ? std::max(levels[0][at], levels[1][at]) : levels[0][at];
                const float bottom = low(phase + i);
                const float target = std::clamp((toDecibels(level) - bottom) / (high(phase + i) - bottom), 0.0f, 1.0f);
                const float keep = target > value ? keepUp(phase + i) : keepDown(phase + i);
                value = target + (value - target) * keep;
            }
        });
    }

    double modValue(const ModPoint&) override { return static_cast<double>(value); }
    bool passesInput() const override { return true; }

private:
    static double highest(double floorLevel, double ceilingLevel) { return std::max(ceilingLevel, floorLevel + 1); }

    const Setting& detector;
    const Setting& attack;
    const Setting& release;
    const Setting& floor;
    const Setting& ceiling;
    size_t port = 0;  // The input it listens to.
    LevelMeter meter;
    SmoothingTime attackTime, releaseTime;
    SegmentBuffer levels{};
    float value = 0;
};

}  // namespace

std::unique_ptr<Block> makeEnvelopeFollower(const Settings& settings) { return std::make_unique<EnvelopeFollower>(settings); }

}  // namespace react2ap
