#include <cmath>
#include <numbers>

#include "blocks/rate_clock.h"
#include "blocks/registry.h"

namespace react2ap {
namespace {

double fraction(double x) { return x - std::floor(x); }

class Lfo final : public Block {
public:
    explicit Lfo(const Settings& settings)
        : clock(settings["rate"], &settings["sync"]), shape(settings["shape"]), phase(settings["phase"]),
          pulseWidth(settings["pulseWidth"]) {}

    void prepare(const PrepareInfo&) override { reset(); }
    void reset() override { clock.reset(); }
    void process(const ProcessArgs&) override {}

    double modValue(const ModPoint& point) override {
        const double x = fraction(clock.advance(point) + phase.segmentStart(point.index) / 360);
        switch (static_cast<int>(shape.value())) {
            case 0: return std::sin(2 * std::numbers::pi * x);
            case 1: return x < 0.25 ? 4 * x : x < 0.75 ? 2 - 4 * x : 4 * x - 4;
            case 2: return 2 * x - 1;
            case 3: return 1 - 2 * x;
            default: return x < pulseWidth.segmentStart(point.index) / 100 ? 1 : -1;
        }
    }

private:
    RateClock clock;
    const Setting& shape;
    const Setting& phase;
    const Setting& pulseWidth;
};

}  // namespace

std::unique_ptr<Block> makeLfo(const Settings& settings) { return std::make_unique<Lfo>(settings); }

}  // namespace react2ap
