#include "blocks/rate_clock.h"
#include "blocks/registry.h"
#include "dsp/waves.h"

namespace react2ap {
namespace {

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
            case 0: return sineWave(x);
            case 1: return triangleWave(x);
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
