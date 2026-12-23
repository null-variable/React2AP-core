#include <algorithm>
#include <cmath>

#include "blocks/held_notes.h"
#include "blocks/registry.h"

namespace react2ap {
namespace {

class Envelope final : public Block {
public:
    explicit Envelope(const Settings& settings)
        : delay(settings["delay"]), attack(settings["attack"]), hold(settings["hold"]), decay(settings["decay"]),
          sustain(settings["sustain"]), release(settings["release"]), curve(settings["curve"]),
          retrigger(settings["retrigger"]) {}

    void prepare(const PrepareInfo&) override { reset(); }
    void reset() override {
        notes.reset();
        stage = Stage::idle;
        progress = level = origin = 0;
    }
    void process(const ProcessArgs&) override {}

    void receive(const MidiEvent& event) override {
        const bool wasHeld = notes.any();
        if (notes.receive(event)) {
            if (!wasHeld || retrigger.value() != 0) enter(Stage::delay);
        } else if (wasHeld && !notes.any()) {
            enter(Stage::release);
        }
    }

    double modValue(const ModPoint& point) override {
        // A stage that ends between two points hands the rest of the time to the next one.
        double left = static_cast<double>(point.steps) * point.interval;
        while (const auto* length = lengthOf(stage)) {
            const double seconds = length->segmentStart(std::max(point.index - 1, 0)) / 1000;
            const double rest = seconds * (1 - progress);
            if (left < rest) {
                progress += left / seconds;
                break;
            }
            left -= rest;
            progress = 0;
            stage = after(stage);
        }
        level = levelAt(point.index);
        return level;
    }

private:
    enum class Stage { idle, delay, attack, hold, decay, sustain, release };

    // Null for the stages that last until the next event.
    const Setting* lengthOf(Stage s) const {
        switch (s) {
            case Stage::delay: return &delay;
            case Stage::attack: return &attack;
            case Stage::hold: return &hold;
            case Stage::decay: return &decay;
            case Stage::release: return &release;
            case Stage::idle:
            case Stage::sustain: break;
        }
        return nullptr;
    }

    static Stage after(Stage s) {
        switch (s) {
            case Stage::delay: return Stage::attack;
            case Stage::attack: return Stage::hold;
            case Stage::hold: return Stage::decay;
            case Stage::decay: return Stage::sustain;
            default: return Stage::idle;
        }
    }

    // Goes on from the current level.
    void enter(Stage next) {
        stage = next;
        progress = 0;
        origin = level;
    }

    double levelAt(int index) const {
        const double held = sustain.segmentStart(index) / 100;
        switch (stage) {
            case Stage::idle: return 0;
            case Stage::delay: return origin;
            case Stage::attack: return origin + (1 - origin) * bend(index);
            case Stage::hold: return 1;
            case Stage::decay: return 1 + (held - 1) * bend(index);
            case Stage::sustain: return held;
            case Stage::release: return origin * (1 - bend(index));
        }
        return 0;
    }

    // The share of the way that is done. Above 0 the curve is fast at first.
    double bend(int index) const {
        const double strength = curve.segmentStart(index) / 100 * 8;
        if (std::fabs(strength) < 1e-3) return progress;
        return std::expm1(-strength * progress) / std::expm1(-strength);
    }

    const Setting& delay;
    const Setting& attack;
    const Setting& hold;
    const Setting& decay;
    const Setting& sustain;
    const Setting& release;
    const Setting& curve;
    const Setting& retrigger;
    HeldNotes notes;
    Stage stage = Stage::idle;
    double progress = 0;  // Of the stage, from 0 to 1.
    double level = 0;
    double origin = 0;  // The level at the last event.
};

}  // namespace

std::unique_ptr<Block> makeEnvelope(const Settings& settings) { return std::make_unique<Envelope>(settings); }

}  // namespace react2ap
