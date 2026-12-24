#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <optional>
#include <vector>

#include "blocks/registry.h"
#include "dsp/aligned_buffer.h"
#include "dsp/random_value.h"

namespace react2ap {
namespace {

constexpr double fadeSeconds = 0.005;
// A released voice rests once it has been below -100 dBFS for this long.
constexpr double restSeconds = 0.05;
constexpr float restLevel = 1e-5f;
constexpr double loudnessSeconds = 0.05;
constexpr double mpeBendRange = 48;
constexpr size_t maxKeys = 16 * 128;

// In the order of the catalog.
enum class Mode { poly, mono, legato };
enum class Steal { oldest, quietest };

// Moves in a straight line in semitones. Times count samples on the block's clock.
struct Glide {
    double from = 60, to = 60;
    int64_t start = 0, length = 0;

    double at(int64_t time) const {
        if (time >= start + length) return to;
        if (time <= start) return from;
        return from + (to - from) * static_cast<double>(time - start) / static_cast<double>(length);
    }
};

struct Channel {
    double bend = 0;  // From -1 to 1.
    double pressure = 0;
    bool pedal = false;
    std::array<int, 128> controllers{};  // Below 0 before the first message.
    std::array<uint8_t, 2> bendBytes{0, 64};

    Channel() { controllers.fill(-1); }
    double timbre() const { return std::max(controllers[74], 0) / 127.0; }
};

// A key that is down, or that the pedal keeps.
struct Key {
    int channel = 0;
    int key = 0;
    bool down = true;
    double releaseVelocity = 0;
};

struct Note {
    int channel = 0;
    int key = 0;
    int velocity = 0;  // As in MIDI.
    uint64_t number = 0;
    int copy = 0;  // Among those of the unison.
    Glide glide;
    bool released = false;
    double releaseVelocity = 0;
};

struct Slot {
    SubgraphRunner* runner = nullptr;
    Voice shared;
    bool active = false;
    bool held = false;
    Note note;
    int startedChannel = 0, startedKey = 0;  // Of the last note-on that went inside.
    std::optional<Note> next;  // Starts once this one has faded.
    bool hasOwnPressure = false;

    int level = 0;  // Of the fade, up to its length.
    bool fadesOut = false;
    int wait = 0;  // Samples until the fade begins.
    int quiet = 0;
    double loudness = 0;

    int64_t firstPoint = 0;  // Of the pitch, in grid points on the block's clock.
    int pointCount = 0;

    bool matches(int channel, int key) const { return held && note.channel == channel && note.key == key; }
};

class Voices final : public Block {
public:
    explicit Voices(const Settings& settings)
        : mode(settings["mode"]), glideMs(settings["glideMs"]), steal(settings["steal"]),
          unisonDetune(settings["unisonDetune"]), unisonSpread(settings["unisonSpread"]),
          bendRange(settings["bendRange"]), unison(static_cast<int>(settings["unison"].value())),
          mpe(settings["mpe"].value() != 0) {}

    void prepare(const PrepareInfo& info) override {
        sampleRate = info.sampleRate;
        fadeLength = std::max(1, static_cast<int>(std::lround(sampleRate * fadeSeconds)));
        loudnessDecay = std::exp(-1 / (loudnessSeconds * sampleRate));
        zeros.assign(static_cast<size_t>(info.maxFrames), 0.0f);
        keys.reserve(maxKeys);
        slots = std::vector<Slot>(info.voices.size());
        for (size_t i = 0; i < slots.size(); ++i) {
            auto& s = slots[i];
            s.runner = info.voices[i];
            s.shared.midi.reserve(maxMidiEvents + 512);  // With room for the state of two channels.
            s.shared.pitch.assign(static_cast<size_t>(info.maxFrames / controlInterval + 3), 60.0);
            s.runner->setVoice(&s.shared);
            s.runner->prepare(sampleRate, info.maxFrames, 2, 0);
        }
        latency = slots[0].runner->latencySamples();
        hasEnvelope = slots[0].runner->hasEnvelope();
        restLength = static_cast<int>(std::lround(sampleRate * restSeconds)) + latency;
        reset();
    }

    void reset() override {
        for (auto& s : slots) rest(s);
        channels.fill({});
        keys.clear();
        lastGlide = {};
        hasPlayed = false;
        clock = 0;
        notes = starts = 0;
        wasPoly = mode.value() == 0;
    }

    void process(const ProcessArgs& processArgs) override {
        args = &processArgs;
        // The clock stands still while the block rests.
        clock += (args->phase - clock % controlInterval + controlInterval) % controlInterval;
        const auto& out = args->output();
        for (float* channel : out.channels) std::fill_n(channel, args->frames, 0.0f);
        for (auto& s : slots) s.shared.midi.clear();

        const bool isPoly = mode.value() == 0;
        if (isPoly != wasPoly) {
            keys.clear();
            for (auto& s : slots) release(s, 0, 0);
            wasPoly = isPoly;
        }

        // Every event splits the sound, so that the result does not depend on the buffer size.
        int done = 0;
        for (const auto& event : args->midi) {
            const int time = std::clamp(event.time, done, args->frames - 1);
            render(done, time);
            done = time;
            handle(event, time);
        }
        render(done, args->frames);
        clock += args->frames;
    }

    int latencySamples() const override { return latency; }
    int64_t tailSamples() const override { return infiniteTail; }

    bool isResting() const override {
        return clock >= lastGlide.start + lastGlide.length &&
               std::none_of(slots.begin(), slots.end(), [](const Slot& s) { return s.active; });
    }

private:
    // ---- MIDI

    void handle(const MidiEvent& event, int time) {
        const int channel = event.bytes[0] & 0x0F;
        const int first = event.bytes[1] & 0x7F;
        const int second = event.bytes[2] & 0x7F;
        auto& state = channels[static_cast<size_t>(channel)];
        switch (event.bytes[0] & 0xF0) {
            case 0x90:
                if (second > 0) return noteOn(channel, first, second, time);
                return noteOff(channel, first, 0, time);
            case 0x80: return noteOff(channel, first, second / 127.0, time);
            case 0xA0:
                for (auto& s : slots) {
                    if (!s.active || s.note.channel != channel || s.note.key != first) continue;
                    s.hasOwnPressure = true;
                    s.shared.pressure = second / 127.0;
                    pass(s, event, time);
                }
                return;
            case 0xB0:
                if (first == 120) return silenceAll(channel);
                if (first >= 123) return liftAll(channel, time);
                state.controllers[static_cast<size_t>(first)] = second;
                break;
            case 0xD0: state.pressure = first / 127.0; break;
            case 0xE0: {
                const int bend = second * 128 + first - 8192;
                state.bend = bend / (bend < 0 ? 8192.0 : 8191.0);  // One step less above the center.
                state.bendBytes = {static_cast<uint8_t>(first), static_cast<uint8_t>(second)};
                break;
            }
            default: return;
        }
        const bool isController = (event.bytes[0] & 0xF0) == 0xB0;
        if (isController && first == 121) {  // Reset all controllers. Keeps the timbre.
            const int timbre = state.controllers[74];
            state = {};
            state.controllers[74] = timbre;
        }
        for (auto& s : slots) {
            if (!s.active || !reaches(channel, s.note.channel)) continue;
            if (s.note.channel == channel) {
                if (!s.hasOwnPressure) s.shared.pressure = state.pressure;
                s.shared.timbre = state.timbre();
            }
            pass(s, event, time);
        }
        if (isController && (first == 64 || first == 121)) {
            state.pedal = first == 64 && second >= 64;
            if (!state.pedal) dropKeys(time);
        }
    }

    // Whether a message on one channel counts for the notes on another.
    bool reaches(int channel, int noteChannel) const { return channel == noteChannel || (mpe && channel == 0); }

    bool hasPedal(int channel) const {
        return channels[static_cast<size_t>(channel)].pedal || (mpe && channels[0].pedal);
    }

    void pass(Slot& s, const MidiEvent& event, int time) const { insertInOrder(s.shared.midi, {args->start + time, event.bytes}); }

    void noteOn(int channel, int key, int velocity, int time) {
        const bool wasHeld = !keys.empty();
        std::erase_if(keys, [&](const Key& k) { return k.channel == channel && k.key == key; });
        keys.push_back({channel, key});

        Note note{.channel = channel, .key = key, .velocity = velocity, .number = ++notes};
        note.glide = glideTo(key, time);
        if (mode.value() == 0) {
            for (; note.copy < unison; ++note.copy) {
                auto& s = choose(note.number);
                if (s.active) replace(s, note);
                else start(s, note, time);
            }
            return;
        }
        const bool onlyPitch = static_cast<Mode>(static_cast<int>(mode.value())) == Mode::legato && wasHeld;
        for (; note.copy < unison; ++note.copy) {
            auto& s = slots[static_cast<size_t>(note.copy)];
            if (!s.active) start(s, note, time);
            else if (s.next || (s.fadesOut && s.held)) replace(s, note);
            else if (onlyPitch && s.held) moveTo(s, note);
            else continueWith(s, note, time);
        }
    }

    void noteOff(int channel, int key, double velocity, int time) {
        const auto found = std::find_if(keys.begin(), keys.end(),
                                        [&](const Key& k) { return k.channel == channel && k.key == key; });
        if (found == keys.end()) return;
        found->down = false;
        found->releaseVelocity = velocity;
        dropKeys(time);
    }

    void liftAll(int channel, int time) {
        for (auto& k : keys)
            if (reaches(channel, k.channel)) k.down = false;
        dropKeys(time);
    }

    void silenceAll(int channel) {
        std::erase_if(keys, [&](const Key& k) { return reaches(channel, k.channel); });
        for (auto& s : slots) {
            if (!s.active || !reaches(channel, s.next ? s.next->channel : s.note.channel)) continue;
            s.next.reset();
            s.held = false;
            s.shared.gate = 0;
            fadeOut(s, 0);
        }
    }

    // Releases the notes whose keys are up and that no pedal keeps.
    void dropKeys(int time) {
        double velocity = 0;
        const auto isDropped = [&](const Key& k) { return !k.down && !hasPedal(k.channel); };
        for (const auto& k : keys) {
            if (!isDropped(k)) continue;
            velocity = k.releaseVelocity;
            if (mode.value() != 0) continue;
            for (auto& s : slots) {
                if (s.next && s.next->channel == k.channel && s.next->key == k.key) {
                    s.next->released = true;
                    s.next->releaseVelocity = velocity;
                } else if (!s.next && s.matches(k.channel, k.key)) {
                    release(s, velocity, time);
                }
            }
        }
        const auto before = keys.empty() ? Key{} : keys.back();
        if (std::erase_if(keys, isDropped) == 0 || mode.value() == 0) return;

        // The last key that is still held plays on.
        if (!keys.empty() && keys.back().channel == before.channel && keys.back().key == before.key) return;
        Note note;
        if (!keys.empty()) {
            note.channel = keys.back().channel;
            note.key = keys.back().key;
            note.glide = glideTo(note.key, time);
        }
        for (size_t i = 0; i < static_cast<size_t>(unison); ++i) {
            auto& s = slots[i];
            if (s.next) {
                if (keys.empty()) {
                    s.next->released = true;
                    s.next->releaseVelocity = velocity;
                } else {
                    s.next->channel = note.channel;
                    s.next->key = note.key;
                    s.next->glide = note.glide;
                }
            } else if (keys.empty()) {
                release(s, velocity, time);
            } else if (s.active) {
                moveTo(s, note);
            }
        }
    }

    Glide glideTo(int key, int time) {
        const int64_t now = clock + time;
        const double seconds = glideMs.segmentStart((args->phase + time) / controlInterval) / 1000;
        const double from = hasPlayed ? lastGlide.at(now) : key;
        hasPlayed = true;
        lastGlide = {from, static_cast<double>(key), now, std::llround(seconds * sampleRate)};
        return lastGlide;
    }

    // ---- The life of a voice

    // A resting voice, else a released one, else any. Never one that already plays the same note.
    Slot& choose(uint64_t number) {
        Slot* best = nullptr;
        const auto rank = [](const Slot& s) { return !s.active ? 0 : s.held || s.next ? 2 : 1; };
        const auto numberOf = [](const Slot& s) { return s.next ? s.next->number : s.note.number; };
        const bool byLoudness = static_cast<Steal>(static_cast<int>(steal.value())) == Steal::quietest;
        for (auto& s : slots) {
            if (s.active && numberOf(s) == number) continue;
            if (best) {
                if (rank(s) > rank(*best) || (rank(s) == 0 && rank(*best) == 0)) continue;
                if (rank(s) == rank(*best)) {
                    const bool isOlder = numberOf(s) < numberOf(*best);
                    if (byLoudness && s.loudness != best->loudness ? s.loudness > best->loudness : !isOlder) continue;
                }
            }
            best = &s;
        }
        return *best;  // There are at least as many voices as copies.
    }

    void start(Slot& s, const Note& note, int time) {
        s.active = s.held = true;
        s.next.reset();
        s.level = fadeLength;
        s.fadesOut = false;
        s.wait = s.quiet = 0;
        s.loudness = 1;  // Keeps new notes from being stolen before they are heard.
        s.shared.midi.clear();
        if (mpe && note.channel != 0) passState(s, 0, time);
        passState(s, note.channel, time);
        s.shared.order = ++starts;
        s.runner->restart();
        begin(s, note, time);
        if (note.released) release(s, note.releaseVelocity, time);
    }

    // Goes on with a new note, without clearing anything.
    void continueWith(Slot& s, const Note& note, int time) {
        const bool wasHeld = s.held;
        const int channel = s.startedChannel;
        const int key = s.startedKey;
        s.held = true;
        s.fadesOut = false;
        s.wait = s.quiet = 0;
        begin(s, note, time);
        // After the new note, so that something is held all along.
        if (wasHeld && (channel != note.channel || key != note.key)) passNote(s, 0x80, channel, key, 0, time);
    }

    void begin(Slot& s, const Note& note, int time) {
        moveTo(s, note);
        s.startedChannel = note.channel;
        s.startedKey = note.key;
        s.shared.key = note.key;
        ++s.shared.notes;
        s.shared.velocity = note.velocity / 127.0;
        s.shared.releaseVelocity = 0;
        s.shared.gate = 1;
        s.shared.random = randomValue(note.number);
        passNote(s, 0x90, note.channel, note.key, note.velocity, time);
    }

    void moveTo(Slot& s, const Note& note) const {
        const auto number = note.number > 0 ? note.number : s.note.number;
        s.note = note;
        s.note.number = number;
        s.pointCount = 0;
        const auto& state = channels[static_cast<size_t>(note.channel)];
        s.hasOwnPressure = false;
        s.shared.pressure = state.pressure;
        s.shared.timbre = state.timbre();
    }

    void replace(Slot& s, const Note& note) {
        s.next = note;
        fadeOut(s, 0);
    }

    void release(Slot& s, double velocity, int time) {
        if (s.next) {
            s.next->released = true;
            s.next->releaseVelocity = velocity;
            return;
        }
        if (!s.active || !s.held) return;
        s.held = false;
        s.quiet = 0;
        s.shared.gate = 0;
        s.shared.releaseVelocity = velocity;
        passNote(s, 0x80, s.startedChannel, s.startedKey, static_cast<int>(std::lround(velocity * 127)), time);
        if (!hasEnvelope && !s.runner->playsOn()) fadeOut(s, latency);
    }

    static void fadeOut(Slot& s, int wait) {
        s.wait = s.fadesOut ? std::min(s.wait, wait) : wait;
        s.fadesOut = true;
    }

    static void rest(Slot& s) {
        s.active = s.held = s.fadesOut = false;
        s.next.reset();
        s.level = s.wait = s.quiet = s.pointCount = 0;
        s.shared.gate = 0;
        s.shared.midi.clear();
    }

    void passNote(Slot& s, int status, int channel, int key, int velocity, int time) const {
        pass(s, {0, {static_cast<uint8_t>(status | channel), static_cast<uint8_t>(key), static_cast<uint8_t>(velocity)}}, time);
    }

    // What the channel was told before the voice started.
    void passState(Slot& s, int channel, int time) const {
        const auto& state = channels[static_cast<size_t>(channel)];
        for (size_t i = 0; i < state.controllers.size(); ++i)
            if (state.controllers[i] >= 0) passNote(s, 0xB0, channel, static_cast<int>(i), state.controllers[i], time);
        if (state.pressure > 0) passNote(s, 0xD0, channel, static_cast<int>(std::lround(state.pressure * 127)), 0, time);
        if (state.bend != 0) passNote(s, 0xE0, channel, state.bendBytes[0], state.bendBytes[1], time);
    }

    // ---- Sound

    void render(int from, int to) {
        if (from >= to) return;
        for (auto& s : slots) renderSlot(s, from, to);
    }

    void renderSlot(Slot& s, int from, int to) {
        for (int done = from; done < to && s.active;) {
            if (s.fadesOut && s.level == 0) {
                if (s.next) start(s, Note(*s.next), done);
                else rest(s);
                continue;
            }
            int count = to - done;
            if (outlastsNote(s)) {
                // Only at grid points, so that the result does not depend on the buffer size.
                const int phase = static_cast<int>((clock + done) % controlInterval);
                if (phase == 0 && !s.runner->playsOn()) {
                    fadeOut(s, latency);
                    continue;
                }
                count = std::min(count, controlInterval - phase);
            }
            if (s.wait > 0) count = std::min(count, s.wait);
            else if (s.fadesOut) count = std::min(count, s.level);
            else if (s.level < fadeLength) count = std::min(count, fadeLength - s.level);

            updatePitch(s, done, count);
            const AudioView silence{{zeros.data(), zeros.data()}, 2, true};
            const auto sound = s.runner->process(silence, args->start + done, count);
            const int heard = findRest(s, sound, count);
            if (!sound.silent) add(s, sound, done, heard);
            follow(s, sound, heard);
            if (heard < count) return rest(s);

            if (s.wait > 0) s.wait -= count;
            else if (s.fadesOut) s.level -= count;
            else s.level = std::min(fadeLength, s.level + count);
            done += count;
        }
    }

    // Without an envelope, only a sound that plays to its own end goes on after the release.
    bool outlastsNote(const Slot& s) const { return !s.held && !s.fadesOut && !hasEnvelope; }

    // How many samples pass until the voice rests.
    int findRest(Slot& s, const AudioView& sound, int count) const {
        if (s.held || s.fadesOut || outlastsNote(s)) return count;
        for (int i = 0; i < count; ++i) {
            if (s.quiet >= restLength) return i;
            const bool isQuiet = std::fabs(sound.channels[0][i]) < restLevel && std::fabs(sound.channels[1][i]) < restLevel;
            s.quiet = isQuiet ? s.quiet + 1 : 0;
        }
        return count;
    }

    // Only the choice of the quietest voice needs this.
    void follow(Slot& s, const AudioView& sound, int count) const {
        if (static_cast<Steal>(static_cast<int>(steal.value())) != Steal::quietest) return;
        for (int i = 0; i < count; ++i) {
            const double size = std::max(std::fabs(sound.channels[0][i]), std::fabs(sound.channels[1][i]));
            s.loudness = std::max(size, s.loudness * loudnessDecay);
        }
    }

    // From -1 for the lowest copy to 1 for the highest.
    double place(const Slot& s) const { return unison > 1 ? 2.0 * s.note.copy / (unison - 1) - 1 : 0; }

    std::array<float, 2> gains(const Slot& s, double spread) const {
        if (unison == 1) return {1, 1};
        const double angle = (1 + place(s) * spread / 100) * std::numbers::pi / 4;
        const double scale = std::numbers::sqrt2 / std::sqrt(unison);
        return {static_cast<float>(std::cos(angle) * scale), static_cast<float>(std::sin(angle) * scale)};
    }

    void add(const Slot& s, const AudioView& sound, int start, int count) const {
        const auto& out = args->output();
        const int sinceGrid = args->phase + start;
        const int step = s.wait > 0 ? 0 : s.fadesOut ? -1 : s.level < fadeLength ? 1 : 0;
        const float scale = 1 / static_cast<float>(fadeLength);
        auto from = gains(s, unisonSpread.segmentStart(sinceGrid / controlInterval));
        forEachSegment(sinceGrid % controlInterval, count, [&](int segment, int first, int length, int phase) {
            const auto to = unisonSpread.moving
                                ? gains(s, unisonSpread.segmentEnd(sinceGrid / controlInterval + segment)) : from;
            for (size_t c = 0; c < 2; ++c) {
                const float* in = sound.channels[c] + first;
                float* sum = out.channels[c] + start + first;
                const float change = (to[c] - from[c]) / static_cast<float>(controlInterval);
                for (int i = 0; i < length; ++i) {
                    const float fade = static_cast<float>(s.level + step * (first + i)) * scale;
                    sum[i] += in[i] * fade * (from[c] + change * static_cast<float>(phase + i));
                }
            }
            from = to;
        });
    }

    // Computes each grid point once, with what is known when the sound first needs it.
    void updatePitch(Slot& s, int start, int count) {
        const int64_t now = clock + start;
        const int64_t first = now / controlInterval;
        const int wanted = static_cast<int>((now + count + controlInterval - 1) / controlInterval - first) + 1;
        auto& points = s.shared.pitch;
        const int64_t kept = s.firstPoint + s.pointCount - first;
        if (s.pointCount > 0 && first >= s.firstPoint && kept > 0) {
            std::copy_n(points.begin() + (first - s.firstPoint), kept, points.begin());
            s.pointCount = static_cast<int>(kept);
        } else {
            s.pointCount = 0;
        }
        s.firstPoint = first;
        const int64_t firstOfCall = clock / controlInterval;
        for (; s.pointCount < wanted; ++s.pointCount) {
            const int64_t number = first + s.pointCount;
            const int index = static_cast<int>(number - firstOfCall);
            const double detune = place(s) * unisonDetune.segmentStart(index) / 200;
            points[static_cast<size_t>(s.pointCount)] =
                s.note.glide.at(number * controlInterval) + bendOf(s.note.channel, bendRange.segmentStart(index)) + detune;
        }
        s.shared.pitchStart = static_cast<int>((first - firstOfCall) * controlInterval);
    }

    // In semitones.
    double bendOf(int channel, double range) const {
        const double own = channels[static_cast<size_t>(channel)].bend;
        return mpe && channel != 0 ? own * mpeBendRange + channels[0].bend * range : own * range;
    }

    const Setting& mode;
    const Setting& glideMs;
    const Setting& steal;
    const Setting& unisonDetune;
    const Setting& unisonSpread;
    const Setting& bendRange;
    const int unison;
    const bool mpe;

    double sampleRate = 48000;
    int fadeLength = 1;
    int restLength = 0;
    double loudnessDecay = 0;
    int latency = 0;
    bool hasEnvelope = false;
    AlignedBuffer zeros;

    const ProcessArgs* args = nullptr;  // Of the current call.
    std::vector<Slot> slots;
    std::array<Channel, 16> channels;
    std::vector<Key> keys;  // The last one pressed comes last.
    Glide lastGlide;
    bool hasPlayed = false;
    bool wasPoly = true;
    int64_t clock = 0;  // Of the current call's first sample. In step with the grid.
    uint64_t notes = 0;
    uint64_t starts = 0;
};

}  // namespace

std::unique_ptr<Block> makeVoices(const Settings& settings) { return std::make_unique<Voices>(settings); }

}  // namespace react2ap
