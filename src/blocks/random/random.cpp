#include <cmath>
#include <cstdint>
#include <numbers>

#include "blocks/rate_clock.h"
#include "blocks/registry.h"

namespace react2ap {
namespace {

class Random final : public Block {
public:
    explicit Random(const Settings& settings)
        : clock(settings["rate"]), mode(settings["mode"]), seed(static_cast<uint64_t>(settings["seed"].value())) {}

    void prepare(const PrepareInfo&) override { reset(); }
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
    // The value with this number in the sequence of the seed, from -1 to 1. This is SplitMix64, which
    // needs no state.
    double valueAt(uint64_t number) const {
        uint64_t bits = ((seed << 40) + number + 1) * 0x9e3779b97f4a7c15u;
        bits = (bits ^ (bits >> 30)) * 0xbf58476d1ce4e5b9u;
        bits = (bits ^ (bits >> 27)) * 0x94d049bb133111ebu;
        bits ^= bits >> 31;
        return static_cast<double>(bits >> 11) * 0x1p-52 - 1;
    }

    RateClock clock;
    const Setting& mode;
    const uint64_t seed;
};

}  // namespace

std::unique_ptr<Block> makeRandom(const Settings& settings) { return std::make_unique<Random>(settings); }

}  // namespace react2ap
