#include "blocks/carrier.h"
#include "blocks/registry.h"
#include "dsp/glide.h"
#include "dsp/waves.h"

namespace react2ap {
namespace {

class RingMod final : public Block {
public:
    explicit RingMod(const Settings& settings) : frequency(settings["frequency"]), mix(settings["mix"]) {}

    void prepare(const PrepareInfo& info) override { carrier.prepare(info.sampleRate); }
    void reset() override { carrier.reset(); }

    void process(const ProcessArgs& args) override {
        const auto& input = args.inputs[0];
        const auto& output = args.output();
        forEachSegment(args.phase, args.frames, [&](int segment, int first, int count, int phase) {
            const Glide hertz(frequency, segment);
            const Glide wet(mix.segmentStart(segment) / 100, mix.segmentEnd(segment) / 100);
            for (int i = 0; i < count; ++i) {
                const int at = phase + i;
                const double x = carrier.next(input.channels[0][first + i], input.channels[1][first + i],
                                              static_cast<double>(hertz(at)));
                const float gain = 1 + (static_cast<float>(sineWave(x)) - 1) * wet(at);
                for (size_t c = 0; c < static_cast<size_t>(output.channelCount); ++c)
                    output.channels[c][first + i] = input.channels[c][first + i] * gain;
            }
        });
    }

private:
    const Setting& frequency;
    const Setting& mix;
    Carrier carrier;
};

}  // namespace

std::unique_ptr<Block> makeRingMod(const Settings& settings) { return std::make_unique<RingMod>(settings); }

}  // namespace react2ap
