#include <cmath>

#include "blocks/midi_block.h"
#include "blocks/registry.h"

namespace react2ap {
namespace {

class VelocityCurve final : public MidiBlock {
public:
    explicit VelocityCurve(const Settings& settings)
        : curve(settings["curve"]), low(settings["min"]), high(settings["max"]) {}

private:
    void noteOn(int time, int channel, int key, int velocity) override {
        auto* press = open(channel, key);
        if (!press) return;
        const double exponent = std::exp2(-curve.segmentStart(segmentAt(time)) / 50);
        const double share = std::pow((velocity - 1) / 126.0, exponent);
        play(*press, time, key, static_cast<int>(std::lround(low.value() + (high.value() - low.value()) * share)));
    }

    const Setting& curve;
    const Setting& low;
    const Setting& high;
};

}  // namespace

std::unique_ptr<Block> makeVelocityCurve(const Settings& settings) { return std::make_unique<VelocityCurve>(settings); }

}  // namespace react2ap
