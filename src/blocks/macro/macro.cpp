#include "blocks/registry.h"

namespace react2ap {
namespace {

class Macro final : public Block {
public:
    explicit Macro(const Settings& settings) : amount(settings["value"]) {}

    void prepare(const PrepareInfo&) override {}
    void reset() override {}
    void process(const ProcessArgs&) override {}

    double modValue(const ModPoint& point) override { return amount.segmentStart(point.index) / 100; }
    bool holdsStill() const override { return !amount.moving; }

private:
    const Setting& amount;
};

}  // namespace

std::unique_ptr<Block> makeMacro(const Settings& settings) { return std::make_unique<Macro>(settings); }

}  // namespace react2ap
