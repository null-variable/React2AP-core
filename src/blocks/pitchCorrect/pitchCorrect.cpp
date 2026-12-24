#include <cstddef>
#include <memory>

#include "blocks/registry.h"
#include "blocks/shifting_block.h"
#include "dsp/glide.h"
#include "dsp/mono_shifter.h"
#include "dsp/tuner.h"

namespace react2ap {
namespace {

class PitchCorrect final : public ShiftingBlock<Tuning> {
public:
    explicit PitchCorrect(const Settings& settings)
        : root(settings["root"]),
          scale(settings["scale"]),
          speed(settings["speed"]),
          amount(settings["amount"]),
          tolerance(settings["tolerance"]),
          reference(settings["reference"]),
          range(settings["range"]) {}

private:
    std::unique_ptr<Shifter<Tuning>> makeShifter(const PrepareInfo& info) const override {
        return std::make_unique<MonoShifter<Tuner>>(info.sampleRate, pitchRanges[static_cast<size_t>(range.value())], Tuner(info.sampleRate));
    }

    Tuning controlAt(int segment, int at) const override {
        const auto chosen = static_cast<size_t>(scale.value());  // The first option is the chromatic scale.
        const unsigned notes = chosen == 0 ? chromaticScale : scales[chosen - 1];
        return {Glide(speed, segment)(at), Glide(amount, segment)(at), Glide(tolerance, segment)(at), Glide(reference, segment)(at),
                rootedAt(notes, static_cast<int>(root.value()))};
    }

    const Setting& root;
    const Setting& scale;
    const Setting& speed;
    const Setting& amount;
    const Setting& tolerance;
    const Setting& reference;
    const Setting& range;
};

}  // namespace

std::unique_ptr<Block> makePitchCorrect(const Settings& settings) { return std::make_unique<PitchCorrect>(settings); }

}  // namespace react2ap
