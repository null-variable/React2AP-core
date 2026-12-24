#include "blocks/midi_block.h"
#include "blocks/registry.h"

namespace react2ap {
namespace {

class NoteFilter final : public MidiBlock {
public:
    explicit NoteFilter(const Settings& settings)
        : keyLow(settings["keyLow"]),
          keyHigh(settings["keyHigh"]),
          velocityLow(settings["velocityLow"]),
          velocityHigh(settings["velocityHigh"]),
          wantedChannel(settings["channel"]) {}

private:
    void noteOn(int time, int channel, int key, int velocity) override {
        auto* press = open(channel, key);
        if (!press) return;
        const bool passes = key >= keyLow.value() && key <= keyHigh.value() && velocity >= velocityLow.value() &&
                            velocity <= velocityHigh.value() &&
                            (wantedChannel.value() == 0 || wantedChannel.value() == channel + 1);
        if (passes) play(*press, time, key, velocity);
    }

    const Setting& keyLow;
    const Setting& keyHigh;
    const Setting& velocityLow;
    const Setting& velocityHigh;
    const Setting& wantedChannel;
};

}  // namespace

std::unique_ptr<Block> makeNoteFilter(const Settings& settings) { return std::make_unique<NoteFilter>(settings); }

}  // namespace react2ap
