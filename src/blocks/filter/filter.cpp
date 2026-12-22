#include "dsp/filter.h"

#include "blocks/registry.h"

namespace react2ap {
namespace {

class FilterBlock final : public Block {
public:
    explicit FilterBlock(const Settings& settings)
        : type(settings["type"]),
          frequency(settings["frequency"]),
          q(settings["q"]),
          gain(settings["gain"]),
          slope(settings["slope"]) {}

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
        static constexpr int orders[] = {1, 2, 4, 6, 8};  // 6, 12, 24, 36 and 48 dB per octave.
        FilterShape out{static_cast<FilterType>(static_cast<int>(type.value()))};  // Same order as the options.
        if (out.type == FilterType::lowpass || out.type == FilterType::highpass)
            out.order = orders[static_cast<size_t>(slope.value())];
        return out;
    }

    FilterValues values(int segment, bool atEnd) const {
        const auto at = [&](const Setting& s) { return atEnd ? s.segmentEnd(segment) : s.segmentStart(segment); };
        return {at(frequency), at(q), at(gain)};
    }

    const Setting& type;
    const Setting& frequency;
    const Setting& q;
    const Setting& gain;
    const Setting& slope;
    Filter filter;
};

}  // namespace

std::unique_ptr<Block> makeFilter(const Settings& settings) { return std::make_unique<FilterBlock>(settings); }

}  // namespace react2ap
