#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>

#include "blocks/registry.h"
#include "dsp/delay_line.h"
#include "dsp/glide.h"
#include "dsp/random_value.h"

namespace react2ap {
namespace {

constexpr size_t maxGrains = 64;
constexpr double maxShift = 24;
constexpr double writeFadeSeconds = 0.01;

enum class Shape { hann, triangle, flat };

using Sound = std::array<std::array<float, controlInterval>, 2>;

double rateOf(double semitones) { return std::exp2(std::clamp(semitones, -maxShift, maxShift) / 12); }

// Everything is fixed at the start, apart from how far the grain has come.
struct Grain {
    double age = 1;   // Of the sample it reads next, as DelayLine counts.
    double rate = 1;  // Below 0 when reversed.
    int length = 1;
    int played = 0;
    int first = 0;  // Where it starts in the current stretch.
    int64_t reach = 0;  // The longest time from a sound to the end of a grain that plays it.
    Shape shape = Shape::hann;
    std::array<float, 2> gains{};
    double cosine = 1, sine = 0, turnCosine = 1, turnSine = 0;  // The Hann window as a rotation.

    int end() const { return first + length - played; }

    float window() {
        if (shape == Shape::hann) {
            const double value = 0.5 - 0.5 * cosine;
            const double next = cosine * turnCosine - sine * turnSine;
            sine = sine * turnCosine + cosine * turnSine;
            cosine = next;
            return static_cast<float>(value);
        }
        const float at = (static_cast<float>(played) + 0.5f) / static_cast<float>(length);
        const float edge = std::min(at, 1 - at);
        if (shape == Shape::triangle) return 2 * edge;
        const float ramp = std::min(1.0f, edge * 10);
        return ramp * ramp * (3 - 2 * ramp);
    }
};

class Granular final : public Block {
public:
    explicit Granular(const Settings& settings)
        : size(settings["size"]),
          density(settings["density"]),
          position(settings["position"]),
          positionJitter(settings["positionJitter"]),
          pitch(settings["pitch"]),
          pitchJitter(settings["pitchJitter"]),
          timingJitter(settings["timingJitter"]),
          spread(settings["spread"]),
          reverse(settings["reverse"]),
          shape(settings["shape"]),
          freeze(settings["freeze"]),
          seed(settings["seed"]) {}

    void prepare(const PrepareInfo& info) override {
        sampleRate = info.sampleRate;
        // Whole segments, so that writing starts and stops at grid points.
        writeFade = controlInterval * static_cast<int>(std::lround(writeFadeSeconds * sampleRate / controlInterval));
        const double length = toSamples(size.maximum);
        const double fastest = rateOf(pitch.maximum + pitchJitter.maximum);
        const double start = std::max(toSamples(position.maximum + positionJitter.maximum), nearest(fastest, length, true));
        // The input moves on by the length of the grain and the fade, and a reversed grain goes the other way.
        line.prepare(static_cast<int>(std::ceil(start + length * (1 + fastest))) + writeFade + 8, controlInterval);
        reset();
    }

    void reset() override {
        line.reset();
        grainCount = 0;
        started = 0;
        untilNext = 0;
        quiet = 0;
        sounding = false;
        frozen = freeze.value() != 0;
        written = frozen ? 0 : writeFade;
    }

    void process(const ProcessArgs& args) override {
        const auto& in = args.inputs[0];
        const auto& out = args.output();
        forEachSegment(args.phase, args.frames, [&](int segment, int first, int count, int phase) {
            if (phase == 0) startSegment(segment);

            Sound sum{};
            const bool writes = !frozen || written > 0;
            const int begin = writes ? write(in, first, count) : sounding ? 0 : count;
            if (sounding) {
                startGrains(segment, phase, begin, count);
                for (size_t g = 0; g < grainCount; ++g) play(grains[g], count, writes, sum);
                removeFinished();
            }
            for (size_t c = 0; c < static_cast<size_t>(out.channelCount); ++c)
                std::copy_n(sum[c].begin(), count, out.channels[c] + first);
        });
    }

    int64_t tailSamples() const override { return freeze.value() != 0 ? infiniteTail : reach(0); }

    // Grains may lie further apart than the engine waits before it lets a silent block rest.
    bool holdsSound() const override { return sounding; }

private:
    double toSamples(double milliseconds) const { return milliseconds * sampleRate / 1000; }

    // The least age at which a grain can start without overtaking the input.
    double nearest(double rate, double length, bool stopped) const {
        if (stopped) return std::max(rate, 0.0) * length + writeFade + DelayLine::minInterpolatedDelay;
        if (rate == 1) return 1;  // Reads whole samples, which need no later ones.
        return std::max(rate - 1, 0.0) * length + DelayLine::minInterpolatedDelay;
    }

    static int64_t reachOf(double age, double length, double reversedRate) {
        return static_cast<int64_t>(std::ceil(age + length * (1 + reversedRate))) + 4;
    }

    int64_t reach(int segment) const {
        const double length = toSamples(size.segmentStart(segment));
        const double fastest = rateOf(pitch.segmentStart(segment) + pitchJitter.segmentStart(segment));
        const double start = std::max(toSamples(position.segmentStart(segment) + positionJitter.segmentStart(segment)),
                                      nearest(fastest, length, false) + 1);
        int64_t longest = reachOf(start, length, reverse.segmentStart(segment) > 0 ? fastest : 0);
        for (size_t g = 0; g < grainCount; ++g) longest = std::max(longest, grains[g].reach);
        return longest;
    }

    // Clears the state after a rest counted in samples. The engine does the same later, at a time that
    // depends on the buffer size.
    void startSegment(int segment) {
        if (sounding && !frozen && quiet > 0 && quiet >= reach(segment)) reset();
        frozen = freeze.value() != 0;
        if (!sounding) written = frozen ? 0 : writeFade;
    }

    // Returns where the sound begins, which is `count` as long as there is none.
    int write(const AudioView& in, int first, int count) {
        Sound sound;
        int begin = sounding ? 0 : count;
        for (int i = 0; i < count; ++i) {
            // Fades, because grains may read across the place where writing stopped and went on.
            written = std::clamp(written + (frozen ? -1 : 1), 0, writeFade);
            const float gain = static_cast<float>(written) / static_cast<float>(writeFade);
            const auto at = static_cast<size_t>(i);
            for (size_t c = 0; c < 2; ++c) sound[c][at] = in.channels[c][first + i] * gain;
            if (std::max(std::fabs(sound[0][at]), std::fabs(sound[1][at])) >= silenceLevel) {
                quiet = 0;
                if (!sounding) begin = i;
                sounding = true;
            } else {
                ++quiet;
            }
        }
        if (sounding) line.write({sound[0].data() + begin, sound[1].data() + begin}, count - begin);
        return begin;
    }

    void startGrains(int segment, int phase, int begin, int count) {
        const Glide perSecond(density, segment);
        for (int i = begin; i < count; ++i) {
            if (untilNext <= 0) {
                const uint64_t numbers = (static_cast<uint64_t>(seed.value()) << 40) + 8 * started++;
                untilNext += 1 + static_cast<double>(Glide(timingJitter, segment)(phase + i)) / 100 * randomValue(numbers);
                startGrain(segment, phase + i, i, numbers);
            }
            untilNext -= static_cast<double>(perSecond(phase + i)) / sampleRate;
        }
    }

    // `at` counts from the grid point and `first` from the start of the stretch.
    void startGrain(int segment, int at, int first, uint64_t numbers) {
        // Those that end earlier in this stretch are still in the list.
        const auto playing = std::count_if(grains.begin(), grains.begin() + static_cast<std::ptrdiff_t>(grainCount),
                                           [&](const Grain& other) { return other.end() > first; });
        if (playing >= static_cast<std::ptrdiff_t>(maxGrains)) return;

        const auto now = [&](const Setting& setting) { return static_cast<double>(Glide(setting, segment)(at)); };
        const double milliseconds = now(size);
        Grain grain;
        grain.first = first;
        grain.length = std::max(1, static_cast<int>(std::lround(toSamples(milliseconds))));
        grain.shape = static_cast<Shape>(static_cast<int>(shape.value()));

        const double jitter = now(positionJitter) * (0.5 + 0.5 * randomValue(numbers + 1));
        const double rate = rateOf(now(pitch) + now(pitchJitter) * randomValue(numbers + 2));
        const bool reversed = 0.5 + 0.5 * randomValue(numbers + 4) < now(reverse) / 100;
        grain.rate = reversed ? -rate : rate;
        grain.age = std::ceil(std::max(toSamples(now(position) + jitter), nearest(grain.rate, grain.length, frozen)));
        grain.reach = reachOf(grain.age, grain.length, reversed ? rate : 0);

        // Overlapping grains add up like unrelated sounds.
        const double overlap = milliseconds / 1000 * now(density);
        const double gain = 1 / std::sqrt(std::max(1.0, overlap));
        const double side = now(spread) / 100 * randomValue(numbers + 3);
        grain.gains = {static_cast<float>(gain * std::sqrt(1 - side)), static_cast<float>(gain * std::sqrt(1 + side))};

        if (grain.shape == Shape::hann) {
            const double turn = 2 * std::numbers::pi / grain.length;
            grain.cosine = std::cos(turn / 2);
            grain.sine = std::sin(turn / 2);
            grain.turnCosine = std::cos(turn);
            grain.turnSine = std::sin(turn);
        }
        grains[grainCount++] = grain;
    }

    // The whole stretch is in the line already, so its earlier samples lie further back.
    void play(Grain& grain, int count, bool writes, Sound& sum) const {
        const int end = std::min(count, grain.end());
        const double step = (writes ? 1 : 0) - grain.rate;
        for (int i = grain.first; i < end; ++i) {
            const float window = grain.window();
            // Only a grain that was playing when writing stopped gets past the newest sample, which is
            // faded out.
            if (grain.age >= DelayLine::minInterpolatedDelay || grain.age == 1) {
                const double age = grain.age + (writes ? count - 1 - i : 0);
                for (size_t c = 0; c < 2; ++c)
                    sum[c][static_cast<size_t>(i)] += line.interpolated(c, age) * window * grain.gains[c];
            }
            grain.age += step;
            ++grain.played;
        }
        grain.first = 0;
    }

    void removeFinished() {
        for (size_t g = 0; g < grainCount;) {
            if (grains[g].played >= grains[g].length) grains[g] = grains[--grainCount];
            else ++g;
        }
    }

    const Setting& size;
    const Setting& density;
    const Setting& position;
    const Setting& positionJitter;
    const Setting& pitch;
    const Setting& pitchJitter;
    const Setting& timingJitter;
    const Setting& spread;
    const Setting& reverse;
    const Setting& shape;
    const Setting& freeze;
    const Setting& seed;

    double sampleRate = 48000;
    DelayLine line;
    std::array<Grain, maxGrains + controlInterval> grains;  // With room for those that end in the same stretch.
    size_t grainCount = 0;
    uint64_t started = 0;
    double untilNext = 0;  // In intervals between grains.
    int64_t quiet = 0;     // Samples written since the last one above silence.
    int writeFade = 1, written = 1;  // The length of the fade and how far it is open.
    bool frozen = false;
    bool sounding = false;  // Whether the line holds any sound. Grains start with the first.
};

}  // namespace

std::unique_ptr<Block> makeGranular(const Settings& settings) { return std::make_unique<Granular>(settings); }

}  // namespace react2ap
