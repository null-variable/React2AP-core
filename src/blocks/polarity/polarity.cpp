#include "blocks/registry.h"
#include "dsp/crossfade.h"

namespace react2ap {
namespace {

class Polarity final : public Block {
public:
    explicit Polarity(const Settings& settings) : invert{&settings["left"], &settings["right"]} {}

    void prepare(const PrepareInfo& info) override {
        for (auto& fade : fades) fade.prepare(info.sampleRate);
        reset();
    }

    void reset() override {
        for (size_t c = 0; c < 2; ++c) fades[c].snap(sign(c));
    }

    void process(const ProcessArgs& args) override {
        for (size_t c = 0; c < static_cast<size_t>(args.output().channelCount); ++c) {
            const float* in = args.inputs[0].channels[c];
            float* out = args.output().channels[c];
            const double wanted = sign(c);
            for (int i = 0; i < args.frames; ++i) out[i] = in[i] * fades[c].next(wanted);
        }
    }

private:
    double sign(size_t channel) const { return invert[channel]->value() != 0 ? -1 : 1; }

    std::array<const Setting*, 2> invert;
    std::array<Crossfade, 2> fades;
};

}  // namespace

std::unique_ptr<Block> makePolarity(const Settings& settings) { return std::make_unique<Polarity>(settings); }

}  // namespace react2ap
