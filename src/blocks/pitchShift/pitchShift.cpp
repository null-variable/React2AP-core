#include <cstddef>
#include <memory>

#include "blocks/registry.h"
#include "blocks/shifting_block.h"
#include "dsp/glide.h"
#include "dsp/mono_shifter.h"
#include "dsp/poly_shifter.h"

namespace react2ap {
namespace {

enum class Mode { poly, mono, instant };

class PitchShift final : public ShiftingBlock<Shift> {
public:
    explicit PitchShift(const Settings& settings)
        : semitones(settings["semitones"]),
          fine(settings["fine"]),
          mode(settings["mode"]),
          range(settings["range"]),
          preserveFormants(settings["preserveFormants"]) {}

private:
    std::unique_ptr<Shifter<Shift>> makeShifter(const PrepareInfo& info) const override {
        switch (static_cast<Mode>(static_cast<int>(mode.value()))) {
            case Mode::mono: return std::make_unique<MonoShifter<FixedShift>>(info.sampleRate, pitchRanges[static_cast<size_t>(range.value())]);
            case Mode::instant: return std::make_unique<InstantShifter>(info.sampleRate);
            case Mode::poly: break;
        }
        return std::make_unique<PolyShifter>(info.sampleRate, info.outputChannels);
    }

    Shift controlAt(int segment, int at) const override {
        const float pitch = Glide(semitones, segment)(at) + Glide(fine, segment)(at) / 100;
        return {pitch, preserveFormants.value() != 0 ? 0 : pitch};
    }

    const Setting& semitones;
    const Setting& fine;
    const Setting& mode;
    const Setting& range;
    const Setting& preserveFormants;
};

}  // namespace

std::unique_ptr<Block> makePitchShift(const Settings& settings) { return std::make_unique<PitchShift>(settings); }

}  // namespace react2ap
