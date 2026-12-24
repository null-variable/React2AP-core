#include "resources/wavetable.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>
#include <utility>

#include "blocks/registry.h"
#include "blocks/unison_copies.h"
#include "dsp/crossfade.h"
#include "resources/resource_slot.h"

namespace react2ap {
namespace {

class WavetableSource final : public Block {
public:
    explicit WavetableSource(const Settings& settings)
        : source(settings["table"]), position(settings["position"]), copies(settings) {}

    void prepare(const PrepareInfo& info) override {
        copies.prepare(info);
        fade.prepare(info.sampleRate);
        reset();
    }

    void reset() override {
        old.reset();
        const auto& slot = source.resource->wavetable;
        if (slot.version() != version) slot.tryGet(table, version);
        fade.snap(1);
        copies.reset();
    }

    void process(const ProcessArgs& args) override {
        copies.process(args, [&](int segment, int count, int phase, auto&& forEachCopy) {
            // Only at grid points, so that the result does not depend on the buffer size.
            if (phase == 0) followTable();
            const float from = static_cast<float>(position.segmentStart(segment) / 100);
            const float change = (static_cast<float>(position.segmentEnd(segment) / 100) - from) / static_cast<float>(controlInterval);
            Shares shares;
            for (int i = 0; i < count; ++i) shares[static_cast<size_t>(i)] = from + change * static_cast<float>(phase + i);

            forEachCopy([&](const Steps& steps, const Places& places, Sound& sound) {
                render(table.get(), steps, places, shares, sound, count, phase);
                if (!fade.active()) return;
                Sound before;
                render(old.get(), steps, places, shares, before, count, phase);
                for (int i = 0; i < count; ++i) {
                    const auto at = static_cast<size_t>(i);
                    sound[at] = before[at] + (sound[at] - before[at]) * fade.progress(i);
                }
            });
            fade.advance(count);
        });
    }

    int64_t tailSamples() const override { return infiniteTail; }

private:
    using Steps = UnisonCopies::Steps;
    using Places = UnisonCopies::Places;
    using Sound = UnisonCopies::Sound;
    using Shares = std::array<float, controlInterval>;  // From 0 at the first frame to 1 at the last.

    // The slot keeps the tables alive, so letting go of one here frees nothing.
    void followTable() {
        if (fade.active()) return;
        old.reset();
        const auto& slot = source.resource->wavetable;
        if (slot.version() == version) return;
        std::shared_ptr<const Wavetable> next;
        if (!slot.tryGet(next, version)) return;
        old = std::exchange(table, std::move(next));
        fade.snap(0);
        fade.request(1);
    }

    static void render(const Wavetable* from, const Steps& steps, const Places& places, const Shares& shares,
                       Sound& sound, int count, int phase) {
        if (!from) {
            sound.fill(0);
            return;
        }
        const int last = from->frames() - 1;
        readLevels(from->levelFor(steps[0]), from->levelFor(steps[1]), count, phase, sound, [&](int level, size_t i) {
            const float place = shares[i] * static_cast<float>(last);
            const int frame = std::clamp(static_cast<int>(place), 0, last);
            const float share = place - static_cast<float>(frame);
            const float first = from->read(level, frame, places[i]);
            if (share <= 0 || frame == last) return first;
            return first + (from->read(level, frame + 1, places[i]) - first) * share;
        });
    }

    const Setting& source;
    const Setting& position;
    UnisonCopies copies;
    std::shared_ptr<const Wavetable> table, old;  // Null while the resource is empty.
    uint32_t version = 0;
    Crossfade fade;  // From the old table to the current one.
};

}  // namespace

std::unique_ptr<Block> makeWavetable(const Settings& settings) { return std::make_unique<WavetableSource>(settings); }

}  // namespace react2ap
