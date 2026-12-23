#include <cmath>

#include "blocks/held_notes.h"
#include "blocks/registry.h"

namespace react2ap {
namespace {

// In the order of the catalog.
enum class Kind { velocity, note, gate, cc, aftertouch, pitchBend };

class MidiSource final : public Block {
public:
    explicit MidiSource(const Settings& settings)
        : kind(static_cast<Kind>(static_cast<int>(settings["source"].value()))), controller(settings["controller"]),
          channel(settings["channel"]), smoothing(settings["smoothing"]) {}

    void prepare(const PrepareInfo&) override { reset(); }
    void reset() override {
        notes.reset();
        target = value = kind == Kind::pitchBend ? 0.5 : 0;
    }
    void process(const ProcessArgs&) override {}

    void receive(const MidiEvent& event) override {
        const bool startsNote = notes.receive(event);  // From every channel, as the setting may change.
        const int wanted = static_cast<int>(channel.value());
        if (wanted != 0 && (event.bytes[0] & 0x0F) != wanted - 1) return;
        const int status = event.bytes[0] & 0xF0;
        const int first = event.bytes[1] & 0x7F;
        const int second = event.bytes[2] & 0x7F;
        switch (kind) {
            case Kind::velocity:
                if (startsNote) target = second / 127.0;
                break;
            case Kind::note:
                if (startsNote) target = first / 127.0;
                break;
            case Kind::gate: break;
            case Kind::cc:
                if (status == 0xB0 && first == static_cast<int>(controller.value())) target = second / 127.0;
                break;
            case Kind::aftertouch:
                if (status == 0xD0) target = first / 127.0;
                break;
            case Kind::pitchBend:
                if (status == 0xE0) {
                    // There is one step less above the center than below it.
                    const int bend = second * 128 + first - 8192;
                    target = 0.5 + 0.5 * bend / (bend < 0 ? 8192 : 8191);
                }
                break;
        }
    }

    double modValue(const ModPoint& point) override {
        if (kind == Kind::gate) target = notes.any(static_cast<int>(channel.value())) ? 1 : 0;
        const double seconds = smoothing.segmentStart(point.index) / 1000;
        const double kept = seconds > 0 ? std::exp(-static_cast<double>(point.steps) * point.interval / seconds) : 0;
        value = target + (value - target) * kept;
        return value;
    }

private:
    const Kind kind;
    const Setting& controller;
    const Setting& channel;
    const Setting& smoothing;
    HeldNotes notes;
    double target = 0;
    double value = 0;
};

}  // namespace

std::unique_ptr<Block> makeMidiSource(const Settings& settings) { return std::make_unique<MidiSource>(settings); }

}  // namespace react2ap
