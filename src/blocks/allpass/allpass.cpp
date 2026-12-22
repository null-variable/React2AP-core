#include "blocks/registry.h"
#include "dsp/filter.h"

namespace react2ap {
namespace {

class Allpass final : public Block {
public:
    explicit Allpass(const Settings& settings)
        : frequency(settings["frequency"]), q(settings["q"]), order(settings["order"]), stages(settings["stages"]) {}

    void prepare(const PrepareInfo& info) override {
        filter.prepare(info.sampleRate);
        reset();
    }

    void reset() override { filter.reset(shape(), values(0, false)); }

    void process(const ProcessArgs& args) override {
        processFilter(filter, args, shape(), [this](int segment, bool atEnd) { return values(segment, atEnd); });
    }

    int64_t tailSamples() const override { return filter.tailSamples(); }

private:
    FilterShape shape() const {
        return {FilterType::allpass, static_cast<int>(order.value()) + 1, static_cast<int>(stages.value())};
    }

    FilterValues values(int segment, bool atEnd) const {
        const auto at = [&](const Setting& s) { return atEnd ? s.segmentEnd(segment) : s.segmentStart(segment); };
        return {at(frequency), at(q), 0};
    }

    const Setting& frequency;
    const Setting& q;
    const Setting& order;
    const Setting& stages;
    Filter filter;
};

}  // namespace

std::unique_ptr<Block> makeAllpass(const Settings& settings) { return std::make_unique<Allpass>(settings); }

}  // namespace react2ap
