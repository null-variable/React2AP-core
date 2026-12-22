#include <algorithm>
#include <vector>

#include "blocks/registry.h"
#include "dsp/glide.h"

namespace react2ap {
namespace {

class Waveshaper final : public Block {
public:
    explicit Waveshaper(const Settings& settings) : drive(settings["drive"]), output(settings["output"]) {
        for (const double value : settings["table"].table) table.push_back(static_cast<float>(value));
    }

    void prepare(const PrepareInfo&) override {}
    void reset() override {}

    void process(const ProcessArgs& args) override {
        forEachSegment(args.phase, args.frames, [&](int segment, int first, int count, int phase) {
            const Glide driveGain = driveGlide.glide(drive, segment), outputGain = outputGlide.glide(output, segment);
            for (size_t c = 0; c < static_cast<size_t>(args.output().channelCount); ++c) {
                const float* in = args.inputs[0].channels[c] + first;
                float* out = args.output().channels[c] + first;
                for (int i = 0; i < count; ++i) out[i] = lookUp(in[i] * driveGain(phase + i)) * outputGain(phase + i);
            }
        });
    }

private:
    float lookUp(float input) const {
        const float position = (std::clamp(input, -1.0f, 1.0f) + 1) * 0.5f * static_cast<float>(table.size() - 1);
        const size_t index = std::min(static_cast<size_t>(position), table.size() - 2);
        return table[index] + (table[index + 1] - table[index]) * (position - static_cast<float>(index));
    }

    const Setting& drive;
    const Setting& output;
    GainGlide driveGlide, outputGlide;
    std::vector<float> table;  // At least two values, spread over inputs from -1 to 1.
};

}  // namespace

std::unique_ptr<Block> makeWaveshaper(const Settings& settings) { return std::make_unique<Waveshaper>(settings); }

}  // namespace react2ap
