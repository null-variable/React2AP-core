#include <cmath>
#include <cstddef>

#include "blocks/registry.h"
#include "dsp/dynamics.h"
#include "dsp/pitch_detector.h"

namespace react2ap {
namespace {

class PitchDetect final : public Block {
public:
    explicit PitchDetect(const Settings& settings)
        : source(settings["source"]), range(settings["range"]), threshold(settings["threshold"]), glide(settings["glide"]) {}

    void prepare(const PrepareInfo& info) override {
        sampleRate = info.sampleRate;
        detector.prepare(sampleRate, pitchRanges[static_cast<size_t>(range.value())]);
        glideTime.prepare(sampleRate);
        reset();
    }

    void reset() override {
        detector.reset();
        value = target = 0;
    }

    void process(const ProcessArgs& args) override {
        if (!args.heard) return;  // Nothing uses the value.
        const auto& in = args.inputs[0];
        const bool givesPitch = source.value() == 0;
        forEachSegment(args.phase, args.frames, [&](int segment, int first, int count, int phase) {
            if (phase == 0) args.heard[segment] = static_cast<double>(value);
            const Glide keep = glideTime.glide(glide, segment);
            const Glide least(threshold, segment);
            for (int i = 0; i < count; ++i) {
                // Both pointers are the same for mono.
                if (detector.push(0.5f * (in.channels[0][first + i] + in.channels[1][first + i]))) {
                    const auto& found = detector.result();
                    if (!givesPitch) value = static_cast<float>(found.confidence);
                    else if (found.period > 0 && found.confidence * 100 >= static_cast<double>(least(phase + i)))
                        target = valueOf(found.period);
                }
                if (givesPitch) value = target + (value - target) * keep(phase + i);
            }
        });
    }

    double modValue(const ModPoint&) override { return static_cast<double>(value); }
    bool passesInput() const override { return true; }

private:
    // As the pitch of the voice source: 0 for note 60 and 1 for note 120.
    float valueOf(double period) const {
        const double note = 69 + 12 * std::log2(sampleRate / period / 440);
        return static_cast<float>((note - 60) / 60);
    }

    const Setting& source;
    const Setting& range;
    const Setting& threshold;
    const Setting& glide;
    double sampleRate = 48000;
    PitchDetector detector;
    SmoothingTime glideTime;
    float value = 0;
    float target = 0;  // The last pitch that was certain enough.
};

}  // namespace

std::unique_ptr<Block> makePitchDetect(const Settings& settings) { return std::make_unique<PitchDetect>(settings); }

}  // namespace react2ap
