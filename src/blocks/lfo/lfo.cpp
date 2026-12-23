#include <algorithm>
#include <cmath>
#include <numbers>

#include "blocks/registry.h"

namespace react2ap {
namespace {

double fraction(double x) { return x - std::floor(x); }

class Lfo final : public Block {
public:
    explicit Lfo(const Settings& settings)
        : shape(settings["shape"]), rate(settings["rate"]), phase(settings["phase"]),
          pulseWidth(settings["pulseWidth"]), sync(settings["sync"]) {}

    void prepare(const PrepareInfo&) override { reset(); }
    void reset() override { cycle = 0; }
    void process(const ProcessArgs&) override {}

    double modValue(const ModPoint& point) override {
        if (point.beat && rate.quarterNotes > 0 && sync.value() != 0) {
            cycle = fraction(*point.beat / rate.quarterNotes);
        } else {
            const double hertz = rate.segmentStart(std::max(point.index - 1, 0));
            cycle = fraction(cycle + static_cast<double>(point.steps) * point.interval * hertz);
        }
        const double x = fraction(cycle + phase.segmentStart(point.index) / 360);
        switch (static_cast<int>(shape.value())) {
            case 0: return std::sin(2 * std::numbers::pi * x);
            case 1: return x < 0.25 ? 4 * x : x < 0.75 ? 2 - 4 * x : 4 * x - 4;
            case 2: return 2 * x - 1;
            case 3: return 1 - 2 * x;
            default: return x < pulseWidth.segmentStart(point.index) / 100 ? 1 : -1;
        }
    }

private:
    const Setting& shape;
    const Setting& rate;
    const Setting& phase;
    const Setting& pulseWidth;
    const Setting& sync;
    double cycle = 0;  // The position in the period, 0 to 1, before the phase setting.
};

}  // namespace

std::unique_ptr<Block> makeLfo(const Settings& settings) { return std::make_unique<Lfo>(settings); }

}  // namespace react2ap
