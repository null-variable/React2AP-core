#include <cmath>
#include <numbers>
#include <optional>

#include "blocks/registry.h"
#include "dsp/law_gains.h"

namespace react2ap {
namespace {

// Only turns down the side being panned away from.
GainPair balance(int /*law*/, double pan) {
    return {static_cast<float>(std::min(1.0, 1 - pan / 100)), static_cast<float>(std::min(1.0, 1 + pan / 100))};
}

GainPair panMono(int law, double pan) {
    const double right = (pan + 100) / 200;
    const double left = 1 - right;
    const double powerLeft = left <= 0 ? 0 : std::cos(right * std::numbers::pi / 2);
    const double powerRight = std::sin(right * std::numbers::pi / 2);
    switch (law) {  // In the catalog's option order.
        case 0: return balance(law, pan);
        case 1: return {static_cast<float>(powerLeft), static_cast<float>(powerRight)};
        case 2:
            return {static_cast<float>(std::sqrt(left * powerLeft)), static_cast<float>(std::sqrt(right * powerRight))};
        default: return {static_cast<float>(left), static_cast<float>(right)};
    }
}

class Pan final : public Block {
public:
    explicit Pan(const Settings& settings) : pan(settings["pan"]), law(settings["law"]) {}

    void prepare(const PrepareInfo& info) override {
        gains.emplace(pan, law, info.inputChannels == 1 ? panMono : balance);
        gains->prepare(info.sampleRate);
        reset();
    }

    void reset() override { gains->reset(); }

    void process(const ProcessArgs& args) override {
        const auto& in = args.inputs[0].channels;
        const auto& out = args.output().channels;
        gains->run(args.phase, args.frames, [&](int i, float left, float right) {
            const float l = in[0][i], r = in[1][i];
            out[0][i] = l * left;
            out[1][i] = r * right;
        });
    }

private:
    const Setting& pan;
    const Setting& law;
    std::optional<LawGains> gains;
};

}  // namespace

std::unique_ptr<Block> makePan(const Settings& settings) { return std::make_unique<Pan>(settings); }

}  // namespace react2ap
