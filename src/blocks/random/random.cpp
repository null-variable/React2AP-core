#include <cmath>
#include <cstdint>
#include <numbers>

#include "blocks/rate_clock.h"
#include "blocks/registry.h"
#include "dsp/random_value.h"

namespace react2ap {
namespace {

class Random final : public Block {
public:
    explicit Random(const Settings& settings)
        : clock(settings["rate"]), mode(settings["mode"]), seed(static_cast<uint64_t>(settings["seed"].value())) {}

    void prepare(const PrepareInfo& info) override {
        voice = info.voice;
        reset();
    }
    void reset() override { clock.reset(); }
    void process(const ProcessArgs&) override {}

    double modValue(const ModPoint& point) override {
        const double position = clock.advance(point);
        const double whole = std::floor(position);
        const auto number = static_cast<uint64_t>(whole);
        const double value = valueAt(number);
        if (mode.value() == 0) return value;
        const double share = 0.5 - 0.5 * std::cos(std::numbers::pi * (position - whole));
        return value + (valueAt(number + 1) - value) * share;
    }

private:
    // The value with this number in the sequence of the seed. Each start of a voice has its own sequence.
    double valueAt(uint64_t number) const {
        const uint64_t start = voice ? voice->order * 0xd6e8feb86659fd93u : 0;
        return randomValue((seed << 40) + number + start);
    }

    RateClock clock;
    const Setting& mode;
    const uint64_t seed;
    const Voice* voice = nullptr;
};

}  // namespace

std::unique_ptr<Block> makeRandom(const Settings& settings) { return std::make_unique<Random>(settings); }

}  // namespace react2ap
