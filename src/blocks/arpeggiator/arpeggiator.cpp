#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <tuple>
#include <vector>

#include "blocks/midi_block.h"
#include "blocks/registry.h"
#include "dsp/random_value.h"

namespace react2ap {
namespace {

// In the order of the catalog.
enum class Pattern { up, down, upDown, played, random, chord };

constexpr size_t maxKeys = 128;
constexpr size_t maxPlaying = 2048;

// In samples. Rounding differs with the buffer size, and must not move an event that falls right on a sample.
constexpr double timeTolerance = 1e-4;
// In steps. The song position moved further than this only when the host jumped.
constexpr double jumpTolerance = 0.01;

class Arpeggiator final : public MidiBlock {
public:
    explicit Arpeggiator(const Settings& settings)
        : pattern(settings["pattern"]),
          rate(settings["rate"]),
          octaves(settings["octaves"]),
          gate(settings["gate"]),
          swing(settings["swing"]),
          hold(settings["hold"]),
          sync(settings["sync"]),
          seed(static_cast<uint64_t>(settings["seed"].value())) {}

    void prepare(const PrepareInfo& info) override {
        keys.reserve(maxKeys);
        playing.reserve(maxPlaying);
        MidiBlock::prepare(info);
    }

    void reset() override {
        MidiBlock::reset();
        forget();
        clock = position = 0;
        next = 0;
        patternStep = randomStep = 0;
    }

    bool isResting() const override { return MidiBlock::isResting() && keys.empty() && playing.empty(); }

private:
    struct Key {
        int channel;
        int key;
        int velocity;
        int down;  // How often it was pressed without a release. 0 only while hold keeps it.
    };

    struct Playing {
        double end;  // On the clock.
        int channel;
        int key;
    };

    void noteOn(int time, int channel, int key, int velocity) override {
        const bool wasRunning = !keys.empty();
        if (std::none_of(keys.begin(), keys.end(), [](const Key& k) { return k.down > 0; })) {
            keys.clear();
            patternStep = 0;
        }
        const auto found = find(channel, key);
        if (found != keys.end()) {
            found->velocity = velocity;
            ++found->down;
        } else if (keys.size() < maxKeys) {
            keys.push_back({channel, key, velocity, 1});
        }
        if (wasRunning) return;
        now = time;
        if (isSynced) {
            position = songPosition();
            findNextStep();
        } else {
            position = 0;
            next = 0;
        }
    }

    void keyUp(int /*time*/, int channel, int key) override {
        const auto found = find(channel, key);
        if (found == keys.end() || found->down == 0) return;
        if (--found->down == 0 && hold.value() == 0) keys.erase(found);
    }

    void endChannel(int time, int channel) override {
        std::erase_if(keys, [&](const Key& k) { return k.channel == channel; });
        for (const auto& note : playing)
            if (note.channel == channel) output->end(time, channel, note.key, 0);
        std::erase_if(playing, [&](const Playing& note) { return note.channel == channel; });
    }

    void forget() override {
        keys.clear();
        playing.clear();
    }

    void begin() override {
        now = 0;
        isSynced = args->beat && rate.quarterNotes > 0 && sync.value() != 0;
        if (hold.value() == 0) std::erase_if(keys, [](const Key& k) { return k.down == 0; });
        if (!isSynced || keys.empty()) return;
        position = songPosition();
        const double left = startOf(next) - position;
        if (left < -jumpTolerance || left > startOf(next) - startOf(next - 1) + jumpTolerance) findNextStep();
    }

    void playUntil(int time) override {
        while (now < time) {
            if (keys.empty() && playing.empty()) {
                now = time;
                return;
            }
            const int segment = segmentAt(now);
            const int stop = std::min(time, (segment + 1) * controlInterval - args->phase);
            stepsPerSample =
                isSynced ? args->beatsPerSample / rate.quarterNotes : rate.segmentStart(segment) / sampleRate;
            playStretch(stop);
        }
    }

    // The speed is the same up to `stop`.
    void playStretch(int stop) {
        while (true) {
            const int end = playing.empty() ? stop : timeAfter(playing.front().end - clock);
            const int step = keys.empty() ? stop : timeAfter(startOf(next) - position);
            const int time = std::min(end, step);
            if (time >= stop) break;
            moveTo(time);
            // Ends come first, so that a note at full length makes room for the next one.
            if (end <= step) endNote();
            else playStep();
        }
        moveTo(stop);
    }

    // The first sample that lies `steps` or more from now.
    int timeAfter(double steps) const {
        if (steps <= 0) return now;
        const double samples = std::ceil(steps / std::max(stepsPerSample, 1e-12) - timeTolerance);
        return now + static_cast<int>(std::clamp(samples, 0.0, 1e9));
    }

    void moveTo(int time) {
        const double steps = (time - now) * stepsPerSample;
        clock += steps;
        position += steps;
        now = time;
    }

    void endNote() {
        const auto note = playing.front();
        playing.erase(playing.begin());
        output->end(now, note.channel, note.key, 0);
    }

    void playStep() {
        std::array<const Key*, maxKeys> order{};
        const size_t count = keys.size();
        for (size_t i = 0; i < count; ++i) order[i] = &keys[i];
        const auto wanted = static_cast<Pattern>(static_cast<int>(pattern.value()));
        if (wanted != Pattern::played)
            std::sort(order.begin(), order.begin() + static_cast<std::ptrdiff_t>(count), [](const Key* a, const Key* b) {
                return std::tie(a->key, a->channel) < std::tie(b->key, b->channel);
            });

        // Counted from where the step belongs, not from the sample it falls on.
        const double end = clock + startOf(next) - position + gate.segmentStart(segmentAt(now)) / 100;
        const auto playPlace = [&](size_t place) {
            const auto& key = *order[place % count];
            playKey(key, key.key + 12 * static_cast<int>(place / count), end);
        };
        const size_t places = count * static_cast<size_t>(octaves.value());
        switch (wanted) {
            case Pattern::up:
            case Pattern::played: playPlace(patternStep % places); break;
            case Pattern::down: playPlace(places - 1 - patternStep % places); break;
            case Pattern::upDown: {
                const size_t length = places > 1 ? 2 * places - 2 : 1;
                const size_t place = patternStep % length;
                playPlace(place < places ? place : length - place);
                break;
            }
            case Pattern::random: {
                const double share = (randomValue((seed << 40) + randomStep++) + 1) / 2;
                playPlace(std::min(static_cast<size_t>(share * static_cast<double>(places)), places - 1));
                break;
            }
            case Pattern::chord:
                for (size_t place = 0; place < places; ++place) playPlace(place);
                break;
        }
        ++patternStep;
        ++next;
    }

    void playKey(const Key& key, int note, double end) {
        if (note > 127 || playing.size() == playing.capacity()) return;
        if (!output->start(now, key.channel, note, key.velocity)) return;
        const auto place = std::upper_bound(playing.begin(), playing.end(), end,
                                            [](double time, const Playing& other) { return time < other.end; });
        playing.insert(place, {end, key.channel, note});
    }

    // Every second step comes late.
    double startOf(int64_t step) const {
        const double delay = step % 2 != 0 ? swing.segmentStart(segmentAt(now)) / 100 : 0;
        return static_cast<double>(step) + delay;
    }

    void findNextStep() {
        const double tolerance = timeTolerance * args->beatsPerSample / rate.quarterNotes;
        next = static_cast<int64_t>(std::floor(position)) - 1;
        while (startOf(next) < position - tolerance) ++next;
    }

    double songPosition() const { return (*args->beat + args->beatsPerSample * now) / rate.quarterNotes; }

    std::vector<Key>::iterator find(int channel, int key) {
        return std::find_if(keys.begin(), keys.end(),
                            [&](const Key& k) { return k.channel == channel && k.key == key; });
    }

    const Setting& pattern;
    const Setting& rate;
    const Setting& octaves;
    const Setting& gate;
    const Setting& swing;
    const Setting& hold;
    const Setting& sync;
    const uint64_t seed;

    std::vector<Key> keys;         // In the order they were pressed.
    std::vector<Playing> playing;  // In the order they end.
    int now = 0;                   // In samples from the start of the call.
    bool isSynced = false;
    double stepsPerSample = 0;
    double clock = 0;     // In steps. Never jumps.
    double position = 0;  // In steps, of the song or since the first key.
    int64_t next = 0;     // The step to play next, on the scale of the position.
    size_t patternStep = 0;
    uint64_t randomStep = 0;
};

}  // namespace

std::unique_ptr<Block> makeArpeggiator(const Settings& settings) { return std::make_unique<Arpeggiator>(settings); }

}  // namespace react2ap
