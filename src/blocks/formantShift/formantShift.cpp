#include <cstddef>
#include <memory>

#include "blocks/registry.h"
#include "blocks/shifting_block.h"
#include "dsp/glide.h"
#include "dsp/mono_shifter.h"
#include "dsp/poly_shifter.h"

namespace react2ap {
namespace {

class FormantShift final : public ShiftingBlock<Shift> {
public:
    explicit FormantShift(const Settings& settings)
        : semitones(settings["semitones"]), mode(settings["mode"]), range(settings["range"]) {}

private:
    std::unique_ptr<Shifter<Shift>> makeShifter(const PrepareInfo& info) const override {
        if (mode.value() == 0) return std::make_unique<PolyShifter>(info.sampleRate, info.outputChannels);
        return std::make_unique<MonoShifter<FixedShift>>(info.sampleRate, pitchRanges[static_cast<size_t>(range.value())]);
    }

    Shift controlAt(int segment, int at) const override { return {0, Glide(semitones, segment)(at)}; }

    const Setting& semitones;
    const Setting& mode;
    const Setting& range;
};

}  // namespace

std::unique_ptr<Block> makeFormantShift(const Settings& settings) { return std::make_unique<FormantShift>(settings); }

}  // namespace react2ap
