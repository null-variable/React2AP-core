#include <array>
#include <initializer_list>
#include <optional>

#include "blocks/midi_block.h"
#include "blocks/registry.h"

namespace react2ap {
namespace {

// One bit for each semitone above the root.
constexpr unsigned scaleOf(std::initializer_list<int> notes) {
    unsigned bits = 0;
    for (const int note : notes) bits |= 1u << note;
    return bits;
}

// In the order of the catalog.
constexpr std::array scales{
    scaleOf({0, 2, 4, 5, 7, 9, 11}),  // major
    scaleOf({0, 2, 3, 5, 7, 8, 10}),  // minor
    scaleOf({0, 2, 3, 5, 7, 8, 11}),  // harmonicMinor
    scaleOf({0, 2, 3, 5, 7, 9, 11}),  // melodicMinor
    scaleOf({0, 2, 3, 5, 7, 9, 10}),  // dorian
    scaleOf({0, 1, 3, 5, 7, 8, 10}),  // phrygian
    scaleOf({0, 2, 4, 6, 7, 9, 11}),  // lydian
    scaleOf({0, 2, 4, 5, 7, 9, 10}),  // mixolydian
    scaleOf({0, 1, 3, 5, 6, 8, 10}),  // locrian
    scaleOf({0, 2, 4, 7, 9}),         // majorPentatonic
    scaleOf({0, 3, 5, 7, 10}),        // minorPentatonic
    scaleOf({0, 3, 5, 6, 7, 10}),     // blues
    scaleOf({0, 2, 4, 6, 8, 10}),     // wholeTone
};

enum class Mode { nearest, up, down, drop };

class ScaleQuantize final : public MidiBlock {
public:
    explicit ScaleQuantize(const Settings& settings)
        : root(settings["root"]), scale(settings["scale"]), mode(settings["mode"]) {}

private:
    void noteOn(int time, int channel, int key, int velocity) override {
        auto* press = open(channel, key);
        if (!press) return;
        if (const auto note = quantize(key)) play(*press, time, *note, velocity);
    }

    std::optional<int> quantize(int key) const {
        if (isInScale(key)) return key;
        const auto wanted = static_cast<Mode>(static_cast<int>(mode.value()));
        if (wanted == Mode::drop) return {};
        for (int distance = 1;; ++distance) {  // Every scale has its root, so this ends.
            if (wanted != Mode::up && isInScale(key - distance)) return key - distance;
            if (wanted != Mode::down && isInScale(key + distance)) return key + distance;
        }
    }

    bool isInScale(int key) const {
        const int note = (key - static_cast<int>(root.value()) + 24) % 12;
        return (scales[static_cast<size_t>(scale.value())] >> note & 1u) != 0;
    }

    const Setting& root;
    const Setting& scale;
    const Setting& mode;
};

}  // namespace

std::unique_ptr<Block> makeScaleQuantize(const Settings& settings) { return std::make_unique<ScaleQuantize>(settings); }

}  // namespace react2ap
