#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "blocks/registry.h"
#include "dsp/decibels.h"
#include "resources/resource_slot.h"
#include "resources/sample.h"

namespace react2ap {
namespace {

constexpr double fadeSeconds = 0.005;
constexpr double shortestLoopSeconds = 0.01;
// How far the interpolation still hears the end of the file.
constexpr double endReach = SincTable::points / 2;

// In the order of the catalog.
enum class Playback { normal, loop, oneShot };

class Sampler final : public Block {
public:
    explicit Sampler(const Settings& settings)
        : transpose(settings["transpose"]), fine(settings["fine"]), keyTrack(settings["keyTrack"]),
          level(settings["level"]), playback(settings["playback"]), start(settings["start"]),
          loopStart(settings["loopStart"]), loopEnd(settings["loopEnd"]), loopCrossfade(settings["loopCrossfade"]),
          reverse(settings["reverse"]) {
        const int count = static_cast<int>(settings["zones"].value());
        for (int n = 1; n <= count; ++n) {
            const auto name = "zone" + std::to_string(n);
            const auto whole = [&](const char* setting) { return static_cast<int>(settings[name + setting].value()); };
            const auto& sample = settings[name + "Sample"];
            if (!sample.resource) continue;  // Always silent.
            zones.push_back({&sample.resource->sample, &settings[name + "Gain"], whole("Root"), whole("KeyLow"),
                             whole("KeyHigh"), whole("VelocityLow"), whole("VelocityHigh")});
        }
    }

    void prepare(const PrepareInfo& info) override {
        sampleRate = info.sampleRate;
        voice = info.voice;
        fadeLength = std::max(1, static_cast<int>(std::lround(sampleRate * fadeSeconds)));
        heads.reserve(zones.size() * 4);  // With room for notes that still fade out.
        reset();
    }

    void reset() override {
        heads.clear();
        playedNotes = 0;
    }

    void process(const ProcessArgs& args) override {
        const auto& out = args.output();
        for (float* channel : out.channels) std::fill_n(channel, args.frames, 0.0f);
        // Voices split their calls at each note, so this is the sample where it starts.
        if (voice->notes != playedNotes) startNote();

        Point from, to = pointAt(args, 0, false);
        const bool moves = args.pitch->moving || transpose.moving || fine.moving || level.moving;
        forEachSegment(args.phase, args.frames, [&](int segment, int first, int count, int phase) {
            from = to;
            if (moves) to = pointAt(args, segment, true);
            // Only at grid points, so that the result does not depend on the buffer size.
            if (phase == 0) std::erase_if(heads, [&](Head& h) { return !followSample(h); });
            std::erase_if(heads, [&](Head& h) { return !render(h, from, to, segment, out, first, count, phase); });
        });
    }

    int64_t tailSamples() const override { return infiniteTail; }

    bool playsOn() const override {
        return mode() == Playback::oneShot && (voice->notes != playedNotes || !heads.empty());
    }

private:
    struct Zone {
        const SharedSlot<Sample>* slot;
        const Setting* gain;
        int root, keyLow, keyHigh, velocityLow, velocityHigh;

        bool matches(int key, int velocity) const {
            return key >= keyLow && key <= keyHigh && velocity >= velocityLow && velocity <= velocityHigh;
        }
    };

    // One zone that sounds. Positions count samples of the file in the direction of playing.
    struct Head {
        const Zone* zone;
        double start;  // As a share of the length.
        bool reversed;
        std::shared_ptr<const Sample> sample;  // Null until the slot gave it.
        uint32_t version = 0;
        double position = 0;
        int fade = -1;  // Samples left of the fade-out. Below 0 while there is none.
    };

    // What holds at one grid point.
    struct Point {
        double pitch = 0;  // In semitones, before the root is taken off.
        float gain = 0;
    };

    struct Loop {
        double start = 0, end = 0, crossfade = 0;
    };

    Playback mode() const { return static_cast<Playback>(static_cast<int>(playback.value())); }

    Point pointAt(const ProcessArgs& args, int segment, bool atEnd) const {
        const auto valueOf = [&](const Setting& s) { return atEnd ? s.segmentEnd(segment) : s.segmentStart(segment); };
        return {(keyTrack.value() != 0 ? valueOf(*args.pitch) : 0) + valueOf(transpose) + valueOf(fine) / 100,
                toGain(valueOf(level))};
    }

    void startNote() {
        playedNotes = voice->notes;
        for (auto& h : heads) fadeOut(h);
        const int velocity = static_cast<int>(std::lround(voice->velocity * 127));
        for (const auto& zone : zones) {
            if (!zone.matches(voice->key, velocity)) continue;
            if (heads.size() == heads.capacity()) heads.erase(heads.begin());  // The oldest, which fades already.
            heads.push_back({.zone = &zone, .start = start.segmentStart(0) / 100, .reversed = reverse.value() != 0});
            if (!followSample(heads.back())) heads.pop_back();
        }
    }

    void fadeOut(Head& h) const {
        if (h.fade < 0) h.fade = fadeLength;
    }

    // Returns whether the head has something to play. The slot keeps the samples alive, so letting go of
    // one here frees nothing.
    bool followSample(Head& h) const {
        if (h.sample) {
            if (h.zone->slot->version() != h.version) fadeOut(h);
            return true;
        }
        if (h.fade >= 0) return false;
        if (!h.zone->slot->tryGet(h.sample, h.version)) return true;  // Again at the next grid point.
        if (!h.sample) return false;
        h.position = h.start * static_cast<double>(h.sample->length());
        return true;
    }

    // The part of the file stays the same when it is played in reverse.
    Loop loopOf(const Head& h, int segment) const {
        const auto length = static_cast<double>(h.sample->length());
        const double rate = h.sample->sampleRate();
        const double first = loopStart.segmentStart(segment) / 100 * length;
        const double last = std::max(loopEnd.segmentStart(segment) / 100 * length, first + shortestLoopSeconds * rate);
        Loop loop{first, last};
        if (h.reversed) loop = {length - last, length - first};
        // Not longer than the sound before the loop, as it would fade to silence there.
        loop.crossfade = std::clamp(loop.start, 0.0, std::min(loopCrossfade.segmentStart(segment) / 1000 * rate, (last - first) / 2));
        return loop;
    }

    double stepOf(const Head& h, double pitch) const {
        const double distance = keyTrack.value() != 0 ? pitch - h.zone->root : pitch;
        return h.sample->sampleRate() / sampleRate * std::exp2(distance / 12);
    }

    // Returns false once the head has come to its end.
    bool render(Head& h, const Point& from, const Point& to, int segment, const OutputView& out, int first, int count,
                int phase) const {
        if (!h.sample) return true;
        const auto& sample = *h.sample;
        const auto length = static_cast<double>(sample.length());
        const auto perSample = [](auto a, auto b) { return (b - a) / static_cast<decltype(a)>(controlInterval); };

        const double step = stepOf(h, from.pitch);
        const double lastStep = to.pitch == from.pitch ? step : stepOf(h, to.pitch);
        const double stepChange = perSample(step, lastStep);
        const float octaves = sample.octavesFor(step);
        const float octaveChange = perSample(octaves, sample.octavesFor(lastStep));
        const float gain = from.gain * toGain(h.zone->gain->segmentStart(segment));
        const float gainChange = perSample(gain, to.gain * toGain(h.zone->gain->segmentEnd(segment)));

        const bool loops = mode() == Playback::loop;
        const Loop loop = loops ? loopOf(h, segment) : Loop{};
        const auto read = [&](float octave, double position) {
            return sample.read(octave, h.reversed ? length - 1 - position : position);
        };
        for (int i = 0; i < count; ++i) {
            if (loops && h.position >= loop.end)
                h.position = loop.start + std::fmod(h.position - loop.start, loop.end - loop.start);
            else if (!loops && h.position >= length - 1 + endReach) return false;
            if (h.fade == 0) return false;

            const auto at = static_cast<float>(phase + i);
            const float octave = octaves + octaveChange * at;
            auto sound = read(octave, h.position);
            // Goes over to what comes before the start of the loop, so that the jump is not heard.
            if (loops && h.position > loop.end - loop.crossfade) {
                const auto before = read(octave, h.position - (loop.end - loop.start));
                const auto share = static_cast<float>(1 - (loop.end - h.position) / loop.crossfade);
                for (size_t c = 0; c < 2; ++c) sound[c] += (before[c] - sound[c]) * share;
            }
            float amount = gain + gainChange * at;
            if (h.fade > 0) amount *= static_cast<float>(h.fade--) / static_cast<float>(fadeLength);
            for (size_t c = 0; c < 2; ++c) out.channels[c][first + i] += sound[c] * amount;
            h.position += step + stepChange * (phase + i);
        }
        return true;
    }

    const Setting& transpose;
    const Setting& fine;
    const Setting& keyTrack;
    const Setting& level;
    const Setting& playback;
    const Setting& start;
    const Setting& loopStart;
    const Setting& loopEnd;
    const Setting& loopCrossfade;
    const Setting& reverse;
    std::vector<Zone> zones;  // Only those with a resource.

    double sampleRate = 48000;
    int fadeLength = 1;
    const Voice* voice = nullptr;
    uint64_t playedNotes = 0;  // Voice::notes when the last note started.
    std::vector<Head> heads;  // The oldest first.
};

}  // namespace

std::unique_ptr<Block> makeSampler(const Settings& settings) { return std::make_unique<Sampler>(settings); }

}  // namespace react2ap
