#include <algorithm>
#include <array>
#include <cmath>
#include <string>
#include <vector>

#include "blocks/midi_block.h"
#include "blocks/registry.h"

namespace react2ap {
namespace {

class Chord final : public MidiBlock {
public:
    explicit Chord(const Settings& settings) : strum(settings["strum"]) {
        const int count = static_cast<int>(settings["notes"].value());
        for (int n = 1; n <= count; ++n) distances.push_back(&settings["note" + std::to_string(n)]);
    }

    void prepare(const PrepareInfo& info) override {
        waiting.reserve(maxMidiEvents);
        MidiBlock::prepare(info);
    }

    void reset() override {
        MidiBlock::reset();
        waiting.clear();
    }

private:
    // A note of the strum that is still to come.
    struct Waiting {
        int time;  // From the start of the call.
        uint64_t press;
        int key;
        int velocity;
    };

    void noteOn(int time, int channel, int key, int velocity) override {
        auto* press = open(channel, key);
        if (!press) return;
        const double interval = strum.segmentStart(segmentAt(time)) * sampleRate / 1000;
        std::array<int, 8> notes{};
        size_t count = 0;
        for (const auto* distance : distances) {
            const int note = key + static_cast<int>(distance->value());
            const auto end = notes.begin() + static_cast<std::ptrdiff_t>(count);
            if (note < 0 || note > 127 || std::find(notes.begin(), end, note) != end) continue;
            const int delay = static_cast<int>(std::lround(static_cast<double>(count) * interval));
            notes[count++] = note;
            if (delay == 0) play(*press, time, note, velocity);
            else wait({time + delay, press->id, note, velocity});
        }
    }

    void wait(const Waiting& note) {
        if (waiting.size() == waiting.capacity()) return;
        const auto place = std::upper_bound(waiting.begin(), waiting.end(), note.time,
                                            [](int time, const Waiting& other) { return time < other.time; });
        waiting.insert(place, note);
    }

    void playUntil(int time) override {
        while (!waiting.empty() && waiting.front().time < time) {
            const auto note = waiting.front();
            waiting.erase(waiting.begin());
            if (auto* press = findPress(note.press)) play(*press, note.time, note.key, note.velocity);
        }
    }

    void finish() override {
        for (auto& note : waiting) note.time -= args->frames;
    }

    void pressEnded(uint64_t id) override {
        std::erase_if(waiting, [&](const Waiting& note) { return note.press == id; });
    }

    void forget() override { waiting.clear(); }

    const Setting& strum;
    std::vector<const Setting*> distances;
    std::vector<Waiting> waiting;  // In time order.
};

}  // namespace

std::unique_ptr<Block> makeChord(const Settings& settings) { return std::make_unique<Chord>(settings); }

}  // namespace react2ap
