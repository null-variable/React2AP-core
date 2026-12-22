#include <cmath>
#include <numbers>

#include "blocks/registry.h"
#include "dsp/law_gains.h"

namespace react2ap {
namespace {

GainPair mixGains(int law, double amount) {
    const double wet = amount / 100;
    if (wet <= 0) return {1.0f, 0.0f};
    if (wet >= 1) return {0.0f, 1.0f};
    if (law == 0) return {static_cast<float>(1 - wet), static_cast<float>(wet)};
    const double angle = wet * std::numbers::pi / 2;
    return {static_cast<float>(std::cos(angle)), static_cast<float>(std::sin(angle))};
}

// The engine delays the dry input to match the wet one.
class Mix final : public Block {
public:
    explicit Mix(const Settings& settings) : amount(settings["amount"]), gains(amount, settings["law"], mixGains) {}

    void prepare(const PrepareInfo& info) override {
        gains.prepare(info.sampleRate);
        reset();
    }

    void reset() override { gains.reset(); }

    void process(const ProcessArgs& args) override {
        const auto& dry = args.inputs[0].channels;
        const auto& wet = args.inputs[1].channels;
        const auto& out = args.output().channels;
        const bool stereo = args.output().channelCount == 2;
        gains.run(args.phase, args.frames, [&](int i, float dryGain, float wetGain) {
            const float left = dry[0][i] * dryGain + wet[0][i] * wetGain;
            const float right = dry[1][i] * dryGain + wet[1][i] * wetGain;
            out[0][i] = left;
            if (stereo) out[1][i] = right;
        });
    }

    bool usesInput(size_t port) const override {
        return amount.moving || (port == 0 ? amount.value() < 100 : amount.value() > 0);
    }

private:
    const Setting& amount;
    LawGains gains;
};

}  // namespace

std::unique_ptr<Block> makeMix(const Settings& settings) { return std::make_unique<Mix>(settings); }

}  // namespace react2ap
