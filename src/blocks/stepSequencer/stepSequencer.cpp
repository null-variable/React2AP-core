#include <cmath>
#include <cstddef>
#include <string>
#include <vector>

#include "blocks/rate_clock.h"
#include "blocks/registry.h"

namespace react2ap {
namespace {

class StepSequencer final : public Block {
public:
    explicit StepSequencer(const Settings& settings)
        : clock(settings["rate"], &settings["sync"]), glide(settings["glide"]), swing(settings["swing"]) {
        const int count = static_cast<int>(settings["steps"].value());
        for (int n = 1; n <= count; ++n) steps.push_back(&settings["step" + std::to_string(n)]);
    }

    void prepare(const PrepareInfo&) override { reset(); }
    void reset() override { clock.reset(); }
    void process(const ProcessArgs&) override {}

    double modValue(const ModPoint& point) override {
        const double position = clock.advance(point);
        const double whole = std::floor(position);
        const auto count = static_cast<double>(steps.size());
        auto index = static_cast<size_t>(whole - std::floor(whole / count) * count);
        double passed = position - whole;  // Of the step, in steps.
        double length = 1;

        // Swing makes the second step, the fourth and so on start late, which lengthens the one before.
        const double delay = swing.segmentStart(point.index) / 100;
        if (index % 2 == 0) {
            if (index + 1 < steps.size()) length += delay;
        } else if (passed < delay) {
            --index;
            passed += 1;
            length += delay;
        } else {
            passed -= delay;
            length -= delay;
        }

        const double value = steps[index]->segmentStart(point.index) / 100;
        const double gliding = length * glide.segmentStart(point.index) / 100;  // At the end of the step.
        const double left = length - passed;
        if (left >= gliding) return value;
        const double next = steps[(index + 1) % steps.size()]->segmentStart(point.index) / 100;
        return value + (next - value) * (1 - left / gliding);
    }

private:
    RateClock clock;
    const Setting& glide;
    const Setting& swing;
    std::vector<const Setting*> steps;
};

}  // namespace

std::unique_ptr<Block> makeStepSequencer(const Settings& settings) { return std::make_unique<StepSequencer>(settings); }

}  // namespace react2ap
