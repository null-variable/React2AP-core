#include "blocks/midi_block.h"
#include "blocks/registry.h"

namespace react2ap {
namespace {

class Transpose final : public MidiBlock {
public:
    explicit Transpose(const Settings& settings) : semitones(settings["semitones"]) {}

private:
    void noteOn(int time, int channel, int key, int velocity) override {
        if (auto* press = open(channel, key)) play(*press, time, key + static_cast<int>(semitones.value()), velocity);
    }

    const Setting& semitones;
};

}  // namespace

std::unique_ptr<Block> makeTranspose(const Settings& settings) { return std::make_unique<Transpose>(settings); }

}  // namespace react2ap
