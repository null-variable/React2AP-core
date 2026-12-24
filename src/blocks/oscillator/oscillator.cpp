#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>

#include "blocks/registry.h"
#include "dsp/crossfade.h"
#include "dsp/random_value.h"
#include "dsp/wave_tables.h"

namespace react2ap {
namespace {

constexpr int maxCopies = 8;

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

float toGain(double db) { return db <= -120 ? 0.0f : static_cast<float>(std::pow(10.0, db / 20)); }

double wrap(double position) { return position - std::floor(position); }

class Oscillator final : public Block {
public:
    explicit Oscillator(const Settings& settings)
        : transpose(settings["transpose"]), fine(settings["fine"]), keyTrack(settings["keyTrack"]),
          level(settings["level"]), shape(settings["shape"]), pulseWidth(settings["pulseWidth"]),
          startPhase(settings["phase"]), randomPhase(settings["randomPhase"]), detune(settings["detune"]),
          spread(settings["spread"]), copies(static_cast<int>(settings["unison"].value())), saw(sawTables()),
          triangle(triangleTables()) {}

    void prepare(const PrepareInfo& info) override {
        sampleRate = info.sampleRate;
        voice = info.voice;
        shapeFade.prepare(sampleRate);
        reset();
    }

    void reset() override {
        shapeFade.snap(shape.value());
        for (int n = 0; n < copies; ++n) {
            double start = startPhase.value() / 360;
            if (randomPhase.value() != 0)
                start = 0.5 + 0.5 * randomValue((uint64_t{1} << 48) + voice->order * maxCopies + static_cast<uint64_t>(n));
            positions[static_cast<size_t>(n)] = wrap(start);
        }
    }

    void process(const ProcessArgs& args) override {
        const auto& out = args.output();
        for (float* channel : out.channels) std::fill_n(channel, args.frames, 0.0f);
        const bool movesPitch = args.pitch->moving || transpose.moving || fine.moving || detune.moving;
        const bool movesGain = level.moving || spread.moving;
        std::array<Point, 2> points;
        points[1] = pointAt(args, 0, false);
        forEachSegment(args.phase, args.frames, [&](int segment, int first, int count, int phase) {
            // Only at grid points, so that the result does not depend on the buffer size.
            if (phase == 0) shapeFade.request(shape.value());
            points[0] = points[1];
            if (movesPitch || movesGain) points[1] = pointAt(args, segment, true);
            const float widthFrom = static_cast<float>(pulseWidth.segmentStart(segment) / 100);
            const float widthTo = static_cast<float>(pulseWidth.segmentEnd(segment) / 100);
            for (size_t n = 0; n < static_cast<size_t>(copies); ++n)
                renderCopy(n, points, {widthFrom, widthTo}, out, first, count, phase);
            shapeFade.advance(count);
        });
    }

    int64_t tailSamples() const override { return infiniteTail; }

private:
    // What holds at one grid point.
    struct Point {
        std::array<double, maxCopies> steps{};  // In periods per sample.
        std::array<std::array<float, 2>, maxCopies> gains{};
    };

    Point pointAt(const ProcessArgs& args, int segment, bool atEnd) const {
        const auto valueOf = [&](const Setting& s) { return atEnd ? s.segmentEnd(segment) : s.segmentStart(segment); };
        Point point;
        const double pitch = (keyTrack.value() != 0 ? valueOf(*args.pitch) : 60) + valueOf(transpose) + valueOf(fine) / 100;
        const double width = valueOf(detune) / 100;
        const double pan = valueOf(spread) / 100;
        const float gain = toGain(valueOf(level));
        for (int n = 0; n < copies; ++n) {
            // From -1 for the lowest copy to 1 for the highest.
            const double place = copies > 1 ? 2.0 * n / (copies - 1) - 1 : 0;
            const auto index = static_cast<size_t>(n);
            point.steps[index] = 440 * std::exp2((pitch + place * width / 2 - 69) / 12) / sampleRate;
            if (copies == 1) {
                point.gains[index] = {gain, gain};
                continue;
            }
            const double angle = (1 + place * pan) * std::numbers::pi / 4;
            const double scale = gain * std::numbers::sqrt2 / std::sqrt(copies);
            point.gains[index] = {static_cast<float>(std::cos(angle) * scale), static_cast<float>(std::sin(angle) * scale)};
        }
        return point;
    }

    void renderCopy(size_t n, const std::array<Point, 2>& points, const std::array<float, 2>& width, const OutputView& out,
                    int first, int count, int phase) {
        const double step = points[0].steps[n];
        const double stepChange = (points[1].steps[n] - step) / controlInterval;
        std::array<double, controlInterval> places;
        std::array<float, controlInterval> widths, sound;
        double position = positions[n];
        const float widthChange = (width[1] - width[0]) / static_cast<float>(controlInterval);
        for (int i = 0; i < count; ++i) {
            const auto at = static_cast<size_t>(i);
            places[at] = position;
            widths[at] = width[0] + widthChange * static_cast<float>(phase + i);
            position = wrap(position + step + stepChange * (phase + i));
        }
        positions[n] = position;

        const std::array<double, 2> steps{step, points[1].steps[n]};
        const auto wanted = static_cast<Shape>(static_cast<int>(shapeFade.target()));
        renderShape(wanted, steps, places, widths, sound, count, phase);
        if (shapeFade.active()) {
            std::array<float, controlInterval> old;
            renderShape(static_cast<Shape>(static_cast<int>(shapeFade.source())), steps, places, widths, old, count, phase);
            for (int i = 0; i < count; ++i) {
                const auto at = static_cast<size_t>(i);
                sound[at] = old[at] + (sound[at] - old[at]) * shapeFade.progress(i);
            }
        }

        for (size_t c = 0; c < 2; ++c) {
            const float gain = points[0].gains[n][c];
            const float change = (points[1].gains[n][c] - gain) / static_cast<float>(controlInterval);
            for (int i = 0; i < count; ++i)
                out.channels[c][first + i] += sound[static_cast<size_t>(i)] * (gain + change * static_cast<float>(phase + i));
        }
    }

    void renderShape(Shape wanted, const std::array<double, 2>& steps, const std::array<double, controlInterval>& places,
                     const std::array<float, controlInterval>& widths, std::array<float, controlInterval>& sound, int count,
                     int phase) const {
        const auto& tables = wanted == Shape::triangle ? triangle : saw;
        const auto levelFor = [&](double step) {
            if (wanted != Shape::sine) return tables.levelFor(step);
            return step <= 0.5 ? tables.sineLevel() : tables.silentLevel();
        };
        const auto read = [&](int tableLevel, size_t i) {
            const double place = places[i];
            if (wanted == Shape::sine) return tables.read(tableLevel, place) * std::numbers::pi_v<float> / 2;
            if (wanted != Shape::square) return tables.read(tableLevel, place);
            // High for the first part of the period, without the constant part.
            return tables.read(tableLevel, wrap(place + 0.5 - static_cast<double>(widths[i]))) -
                   tables.read(tableLevel, wrap(place + 0.5));
        };
        const int from = levelFor(steps[0]);
        const int to = levelFor(steps[1]);
        for (size_t i = 0; i < static_cast<size_t>(count); ++i) sound[i] = read(from, i);
        if (from == to) return;
        for (size_t i = 0; i < static_cast<size_t>(count); ++i) {
            const float share = static_cast<float>(phase + static_cast<int>(i)) / static_cast<float>(controlInterval);
            sound[i] += (read(to, i) - sound[i]) * share;
        }
    }

    const Setting& transpose;
    const Setting& fine;
    const Setting& keyTrack;
    const Setting& level;
    const Setting& shape;
    const Setting& pulseWidth;
    const Setting& startPhase;
    const Setting& randomPhase;
    const Setting& detune;
    const Setting& spread;
    const int copies;
    const WaveTables& saw;
    const WaveTables& triangle;

    double sampleRate = 48000;
    const Voice* voice = nullptr;
    std::array<double, maxCopies> positions{};  // In periods.
    Crossfade shapeFade;
};

}  // namespace

std::unique_ptr<Block> makeOscillator(const Settings& settings) { return std::make_unique<Oscillator>(settings); }

}  // namespace react2ap
