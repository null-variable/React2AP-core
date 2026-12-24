#include <algorithm>
#include <array>
#include <cmath>
#include <string>

#include "blocks/registry.h"
#include "dsp/crossfade.h"
#include "dsp/decibels.h"
#include "dsp/waves.h"

namespace react2ap {
namespace {

constexpr size_t operators = 4;
constexpr size_t feedbackOperator = 3;

// Operators are bits: 1 for the first, 8 for the fourth. Each one is only modulated by later ones.
struct Algorithm {
    std::array<unsigned, operators> modulators;
    unsigned outputs;
    float outputCount;
};

// In the order of the catalog.
constexpr std::array<Algorithm, 8> algorithms{{
    {{2, 4, 8, 0}, 1, 1},   // 4>3>2>1
    {{2, 12, 0, 0}, 1, 1},  // (4+3)>2>1
    {{10, 4, 0, 0}, 1, 1},  // (4 + 3>2)>1
    {{6, 0, 8, 0}, 1, 1},   // (4>3 + 2)>1
    {{2, 0, 8, 0}, 5, 2},   // 4>3 + 2>1
    {{8, 8, 8, 0}, 7, 3},   // 4>3, 4>2, 4>1
    {{0, 0, 8, 0}, 7, 3},   // 4>3 + 2 + 1
    {{0, 0, 0, 0}, 15, 4},  // 4 + 3 + 2 + 1
}};

constexpr float mostModulation = 2;  // In periods: 4 pi.
constexpr float mostFeedback = 0.5f;  // In periods: pi.

class Fm final : public Block {
public:
    explicit Fm(const Settings& settings)
        : transpose(settings["transpose"]), fine(settings["fine"]), keyTrack(settings["keyTrack"]),
          level(settings["level"]), algorithm(settings["algorithm"]), feedback(settings["feedback"]) {
        for (size_t n = 0; n < operators; ++n) {
            ratios[n] = &settings["ratio" + std::to_string(n + 1)];
            levels[n] = &settings["level" + std::to_string(n + 1)];
        }
    }

    void prepare(const PrepareInfo& info) override {
        sampleRate = info.sampleRate;
        algorithmFade.prepare(sampleRate);
        reset();
    }

    void reset() override {
        algorithmFade.snap(algorithm.value());
        positions.fill(0);
        last.fill(0);
    }

    void process(const ProcessArgs& args) override {
        const auto& out = args.output();
        const auto isMoving = [](const Setting* s) { return s->moving; };
        const bool moves = args.pitch->moving || transpose.moving || fine.moving || level.moving || feedback.moving ||
                           std::any_of(ratios.begin(), ratios.end(), isMoving) ||
                           std::any_of(levels.begin(), levels.end(), isMoving);
        Point from, to = pointAt(args, 0, false);
        forEachSegment(args.phase, args.frames, [&](int segment, int first, int count, int phase) {
            // Only at grid points, so that the result does not depend on the buffer size.
            if (phase == 0) algorithmFade.request(algorithm.value());
            from = to;
            if (moves) to = pointAt(args, segment, true);

            Operators places, shares, waves;
            for (size_t n = 0; n < operators; ++n) {
                advance(n, from.steps[n], to.steps[n], places[n], count, phase);
                ramp(from.shares[n], to.shares[n], shares[n], count, phase);
            }
            // Leaves out the operators that nobody hears.
            unsigned used = 0;
            for (size_t n = 0; n < operators; ++n)
                if (from.shares[n] > 0 || to.shares[n] > 0) used |= 1u << n;
            if (used >> feedbackOperator) renderFeedback(from, to, places[feedbackOperator], waves[feedbackOperator], count, phase);
            else last.fill(0);

            Sound sound;
            render(algorithmFade.target(), used, places, shares, waves, sound, count);
            if (algorithmFade.active()) {
                Sound old;
                render(algorithmFade.source(), used, places, shares, waves, old, count);
                for (int i = 0; i < count; ++i) {
                    const auto at = static_cast<size_t>(i);
                    sound[at] = old[at] + (sound[at] - old[at]) * algorithmFade.progress(i);
                }
            }
            Sound gains;
            ramp(from.gain, to.gain, gains, count, phase);
            for (size_t i = 0; i < static_cast<size_t>(count); ++i)
                out.channels[0][first + static_cast<int>(i)] = out.channels[1][first + static_cast<int>(i)] = sound[i] * gains[i];
            algorithmFade.advance(count);
        });
    }

    int64_t tailSamples() const override { return infiniteTail; }

private:
    using Sound = std::array<float, controlInterval>;
    using Operators = std::array<Sound, operators>;

    // What holds at one grid point.
    struct Point {
        std::array<double, operators> steps{};  // In periods per sample.
        std::array<float, operators> shares{};
        float feedback = 0;  // In periods.
        float gain = 0;
    };

    Point pointAt(const ProcessArgs& args, int segment, bool atEnd) const {
        const auto valueOf = [&](const Setting& s) { return atEnd ? s.segmentEnd(segment) : s.segmentStart(segment); };
        Point point;
        const double pitch = (keyTrack.value() != 0 ? valueOf(*args.pitch) : 60) + valueOf(transpose) + valueOf(fine) / 100;
        const double step = 440 * std::exp2((pitch - 69) / 12) / sampleRate;
        for (size_t n = 0; n < operators; ++n) {
            point.steps[n] = step * valueOf(*ratios[n]);
            point.shares[n] = static_cast<float>(valueOf(*levels[n]) / 100);
        }
        point.feedback = static_cast<float>(valueOf(feedback) / 100) * mostFeedback;
        point.gain = toGain(valueOf(level));
        return point;
    }

    static void ramp(float from, float to, Sound& values, int count, int phase) {
        const float change = (to - from) / static_cast<float>(controlInterval);
        for (int i = 0; i < count; ++i) values[static_cast<size_t>(i)] = from + change * static_cast<float>(phase + i);
    }

    // The step changes evenly between the grid points.
    void advance(size_t n, double from, double to, Sound& places, int count, int phase) {
        const double change = (to - from) / controlInterval;
        const double start = positions[n];
        const double step = from + change * phase;
        const auto at = [&](int i) { return start + i * (step + change * 0.5 * (i - 1)); };
        for (int i = 0; i < count; ++i) {
            const double place = at(i);
            places[static_cast<size_t>(i)] = static_cast<float>(place - static_cast<int>(place));
        }
        positions[n] = fraction(at(count));
    }

    // The mean of the last two samples keeps strong feedback from flipping between two values.
    void renderFeedback(const Point& from, const Point& to, const Sound& places, Sound& wave, int count, int phase) {
        Sound amounts;
        ramp(from.feedback, to.feedback, amounts, count, phase);
        for (size_t i = 0; i < static_cast<size_t>(count); ++i) {
            wave[i] = fastSine(places[i] + amounts[i] * 0.5f * (last[0] + last[1]));
            last = {wave[i], last[0]};
        }
    }

    // The wave of the last operator is there already: it is the same in every algorithm.
    static void render(double number, unsigned used, const Operators& places, const Operators& shares, Operators& waves,
                       Sound& sound, int count) {
        const auto& way = algorithms[static_cast<size_t>(number)];
        const auto length = static_cast<size_t>(count);
        sound.fill(0);
        for (size_t n = operators; n-- > 0;) {
            if (!(used >> n & 1)) continue;
            if (n != feedbackOperator) {
                Sound place = places[n];
                for (size_t m = n + 1; m < operators; ++m)
                    if (way.modulators[n] & used & 1u << m)
                        for (size_t i = 0; i < length; ++i) place[i] += waves[m][i] * shares[m][i] * mostModulation;
                for (size_t i = 0; i < length; ++i) waves[n][i] = fastSine(place[i]);
            }
            if (way.outputs >> n & 1)
                for (size_t i = 0; i < length; ++i) sound[i] += waves[n][i] * shares[n][i] / way.outputCount;
        }
    }

    const Setting& transpose;
    const Setting& fine;
    const Setting& keyTrack;
    const Setting& level;
    const Setting& algorithm;
    const Setting& feedback;
    std::array<const Setting*, operators> ratios{}, levels{};

    double sampleRate = 48000;
    std::array<double, operators> positions{};  // In periods.
    std::array<float, 2> last{};  // Of the operator with the feedback, the newest first.
    Crossfade algorithmFade;
};

}  // namespace

std::unique_ptr<Block> makeFm(const Settings& settings) { return std::make_unique<Fm>(settings); }

}  // namespace react2ap
