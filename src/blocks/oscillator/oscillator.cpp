#include <array>
#include <numbers>

#include "blocks/registry.h"
#include "blocks/unison_copies.h"
#include "dsp/crossfade.h"
#include "dsp/wave_tables.h"

namespace react2ap {
namespace {

// In the order of the catalog.
enum class Shape { sine, triangle, saw, square };

// Rises from 0 at the start of the period, and jumps in the middle.
const WaveTables& sawTables() {
    static const WaveTables tables([](int k) { return (k % 2 == 1 ? 2 : -2) / (std::numbers::pi * k); });
    return tables;
}

const WaveTables& triangleTables() {
    static const WaveTables tables([](int k) {
        if (k % 2 == 0) return 0.0;
        return (k % 4 == 1 ? 8 : -8) / (std::numbers::pi * std::numbers::pi * k * k);
    });
    return tables;
}

class Oscillator final : public Block {
public:
    explicit Oscillator(const Settings& settings)
        : shape(settings["shape"]), pulseWidth(settings["pulseWidth"]), copies(settings), saw(sawTables()),
          triangle(triangleTables()) {}

    void prepare(const PrepareInfo& info) override {
        copies.prepare(info);
        shapeFade.prepare(info.sampleRate);
        reset();
    }

    void reset() override {
        shapeFade.snap(shape.value());
        copies.reset();
    }

    void process(const ProcessArgs& args) override {
        copies.process(args, [&](int segment, int count, int phase, auto&& forEachCopy) {
            // Only at grid points, so that the result does not depend on the buffer size.
            if (phase == 0) shapeFade.request(shape.value());
            const float from = static_cast<float>(pulseWidth.segmentStart(segment) / 100);
            const float change = (static_cast<float>(pulseWidth.segmentEnd(segment) / 100) - from) / static_cast<float>(controlInterval);
            Widths widths;
            for (int i = 0; i < count; ++i) widths[static_cast<size_t>(i)] = from + change * static_cast<float>(phase + i);

            forEachCopy([&](const Steps& steps, const Places& places, Sound& sound) {
                render(shapeFade.target(), steps, places, widths, sound, count, phase);
                if (!shapeFade.active()) return;
                Sound old;
                render(shapeFade.source(), steps, places, widths, old, count, phase);
                for (int i = 0; i < count; ++i) {
                    const auto at = static_cast<size_t>(i);
                    sound[at] = old[at] + (sound[at] - old[at]) * shapeFade.progress(i);
                }
            });
            shapeFade.advance(count);
        });
    }

    int64_t tailSamples() const override { return infiniteTail; }

private:
    using Steps = UnisonCopies::Steps;
    using Places = UnisonCopies::Places;
    using Sound = UnisonCopies::Sound;
    using Widths = std::array<float, controlInterval>;

    void render(double option, const Steps& steps, const Places& places, const Widths& widths, Sound& sound, int count,
                int phase) const {
        const auto wanted = static_cast<Shape>(static_cast<int>(option));
        const auto& tables = wanted == Shape::triangle ? triangle : saw;
        const auto levelFor = [&](double step) {
            if (wanted != Shape::sine) return tables.levelFor(step);
            return step <= 0.5 ? tables.sineLevel() : tables.silentLevel();
        };
        readLevels(levelFor(steps[0]), levelFor(steps[1]), count, phase, sound, [&](int level, size_t i) {
            const double place = places[i];
            if (wanted == Shape::sine) return tables.read(level, place) * std::numbers::pi_v<float> / 2;
            if (wanted != Shape::square) return tables.read(level, place);
            // High for the first part of the period, without the constant part.
            return tables.read(level, wrapPosition(place + 0.5 - static_cast<double>(widths[i]))) -
                   tables.read(level, wrapPosition(place + 0.5));
        });
    }

    const Setting& shape;
    const Setting& pulseWidth;
    UnisonCopies copies;
    const WaveTables& saw;
    const WaveTables& triangle;
    Crossfade shapeFade;
};

}  // namespace

std::unique_ptr<Block> makeOscillator(const Settings& settings) { return std::make_unique<Oscillator>(settings); }

}  // namespace react2ap
