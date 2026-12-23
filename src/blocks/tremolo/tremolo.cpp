#include "blocks/inner_lfo.h"
#include "blocks/registry.h"
#include "dsp/waves.h"

namespace react2ap {
namespace {

class Tremolo final : public Block {
public:
    explicit Tremolo(const Settings& settings)
        : lfo(settings["rate"]), depth(settings["depth"]), shape(settings["shape"]), spread(settings["spread"]) {}

    void prepare(const PrepareInfo& info) override { lfo.prepare(info.sampleRate); }
    void reset() override { lfo.reset(); }

    void process(const ProcessArgs& args) override {
        const auto& input = args.inputs[0];
        const auto& output = args.output();
        forEachSegment(args.phase, args.frames, [&](int segment, int first, int count, int phase) {
            lfo.update(gains, args, segment, first, count, phase, [&](size_t c, double periods, int point) {
                const double x = fraction(periods + (c == 1 ? spread.segmentStart(point) / 360 : 0));
                return 1 - depth.segmentStart(point) / 100 * (1 - wave(x)) / 2;
            });
            for (size_t c = 0; c < static_cast<size_t>(output.channelCount); ++c)
                for (int i = 0; i < count; ++i)
                    output.channels[c][first + i] = input.channels[c][first + i] * static_cast<float>(gains(c, phase + i));
        });
    }

private:
    double wave(double x) const {
        switch (static_cast<int>(shape.value())) {
            case 0: return sineWave(x);
            case 1: return triangleWave(x);
            default: return x < 0.5 ? 1 : -1;
        }
    }

    InnerLfo lfo;
    const Setting& depth;
    const Setting& shape;
    const Setting& spread;
    MovingValues<2> gains;
};

}  // namespace

std::unique_ptr<Block> makeTremolo(const Settings& settings) { return std::make_unique<Tremolo>(settings); }

}  // namespace react2ap
