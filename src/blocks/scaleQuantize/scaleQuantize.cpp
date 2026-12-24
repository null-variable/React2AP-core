#include <cstddef>
#include <optional>

#include "blocks/midi_block.h"
#include "blocks/registry.h"
#include "dsp/scales.h"

namespace react2ap {
namespace {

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
        const unsigned notes = rootedAt(scales[static_cast<size_t>(scale.value())], static_cast<int>(root.value()));
        if (isInScale(notes, key)) return key;
        const auto wanted = static_cast<Mode>(static_cast<int>(mode.value()));
        if (wanted == Mode::drop) return {};
        for (int distance = 1;; ++distance) {  // Every scale has its root, so this ends.
            if (wanted != Mode::up && isInScale(notes, key - distance)) return key - distance;
            if (wanted != Mode::down && isInScale(notes, key + distance)) return key + distance;
        }
    }

    const Setting& root;
    const Setting& scale;
    const Setting& mode;
};

}  // namespace

std::unique_ptr<Block> makeScaleQuantize(const Settings& settings) { return std::make_unique<ScaleQuantize>(settings); }

}  // namespace react2ap
