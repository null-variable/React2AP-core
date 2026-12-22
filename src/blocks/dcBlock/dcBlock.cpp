#include <array>

#include "blocks/registry.h"
#include "dsp/one_pole.h"

namespace react2ap {
namespace {

// First-order high-pass.
class DcBlock final : public Block {
public:
    explicit DcBlock(const Settings& settings) : frequency(settings["frequency"]) {}

    void prepare(const PrepareInfo& info) override {
        sampleRate = info.sampleRate;
        reset();
    }

    void reset() override {
        filters = {};
        cachedFrequency = frequency.value();
        cachedCoefficient = coefficient(cachedFrequency);
    }

    void process(const ProcessArgs& args) override {
        if (!frequency.moving && frequency.value() != cachedFrequency) {
            cachedFrequency = frequency.value();
            cachedCoefficient = coefficient(cachedFrequency);
        }
        forEachSegment(args.phase, args.frames, [&](int segment, int first, int count, int phase) {
            const float start = frequency.moving ? coefficient(frequency.segmentStart(segment)) : cachedCoefficient;
            const float change = frequency.moving ? coefficient(frequency.segmentEnd(segment)) - start : 0.0f;
            for (size_t c = 0; c < static_cast<size_t>(args.output().channelCount); ++c) {
                const float* in = args.inputs[0].channels[c] + first;
                float* out = args.output().channels[c] + first;
                for (int i = 0; i < count; ++i) {
                    const float t = static_cast<float>(phase + i) / static_cast<float>(controlInterval);
                    out[i] = in[i] - filters[c].lowpass(in[i], start + change * t);
                }
            }
        });
    }

    int64_t tailSamples() const override { return OnePole::decaySamples(frequency.value(), sampleRate, 120); }

private:
    float coefficient(double hz) const { return OnePole::coefficient(hz, sampleRate); }

    const Setting& frequency;
    double sampleRate = 48000;
    double cachedFrequency = 0;
    float cachedCoefficient = 0;
    std::array<OnePole, 2> filters;
};

}  // namespace

std::unique_ptr<Block> makeDcBlock(const Settings& settings) { return std::make_unique<DcBlock>(settings); }

}  // namespace react2ap
