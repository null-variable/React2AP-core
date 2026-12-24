// What the sound sources that read tables share: the pitch, the level, and copies of the sound that are
// spread over pitch and sides.
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>

#include "dsp/decibels.h"
#include "dsp/random_value.h"
#include "engine/block.h"

namespace react2ap {

inline double wrapPosition(double position) { return position - std::floor(position); }

class UnisonCopies {
public:
    // At the grid points around the segment, in periods per sample.
    using Steps = std::array<double, 2>;
    // For each sample of the segment: where in the period it lies, and what is heard.
    using Places = std::array<double, controlInterval>;
    using Sound = std::array<float, controlInterval>;

    explicit UnisonCopies(const Settings& settings)
        : transpose(settings["transpose"]), fine(settings["fine"]), keyTrack(settings["keyTrack"]),
          level(settings["level"]), startPhase(settings["phase"]), randomPhase(settings["randomPhase"]),
          detune(settings["detune"]), spread(settings["spread"]), copies(static_cast<int>(settings["unison"].value())) {}

    void prepare(const PrepareInfo& info) {
        sampleRate = info.sampleRate;
        voice = info.voice;
    }

    void reset() {
        for (int n = 0; n < copies; ++n) {
            double start = startPhase.value() / 360;
            if (randomPhase.value() != 0)
                start = 0.5 + 0.5 * randomValue((uint64_t{1} << 48) + voice->order * maxCopies + static_cast<uint64_t>(n));
            positions[static_cast<size_t>(n)] = wrapPosition(start);
        }
    }

    // Calls renderSegment(segment, count, phase, forEachCopy) for each segment, which has to call
    // forEachCopy(render) once. That calls render(steps, places, sound) to fill `sound` for each copy.
    template <typename RenderSegment>
    void process(const ProcessArgs& args, RenderSegment&& renderSegment) {
        const auto& out = args.output();
        for (float* channel : out.channels) std::fill_n(channel, args.frames, 0.0f);
        const bool moves = args.pitch->moving || transpose.moving || fine.moving || detune.moving || level.moving ||
                           spread.moving;
        std::array<Point, 2> points;
        points[1] = pointAt(args, 0, false);
        forEachSegment(args.phase, args.frames, [&](int segment, int first, int count, int phase) {
            points[0] = points[1];
            if (moves) points[1] = pointAt(args, segment, true);
            renderSegment(segment, count, phase, [&](auto&& render) {
                for (size_t n = 0; n < static_cast<size_t>(copies); ++n) addCopy(n, points, out, first, count, phase, render);
            });
        });
    }

private:
    static constexpr int maxCopies = 8;

    // What holds at one grid point.
    struct Point {
        std::array<double, maxCopies> steps{};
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

    template <typename Render>
    void addCopy(size_t n, const std::array<Point, 2>& points, const OutputView& out, int first, int count, int phase,
                 Render&& render) {
        const Steps steps{points[0].steps[n], points[1].steps[n]};
        const double stepChange = (steps[1] - steps[0]) / controlInterval;
        Places places;
        double position = positions[n];
        for (int i = 0; i < count; ++i) {
            places[static_cast<size_t>(i)] = position;
            position = wrapPosition(position + steps[0] + stepChange * (phase + i));
        }
        positions[n] = position;

        Sound sound;
        render(steps, places, sound);
        for (size_t c = 0; c < 2; ++c) {
            const float gain = points[0].gains[n][c];
            const float change = (points[1].gains[n][c] - gain) / static_cast<float>(controlInterval);
            for (int i = 0; i < count; ++i)
                out.channels[c][first + i] += sound[static_cast<size_t>(i)] * (gain + change * static_cast<float>(phase + i));
        }
    }

    const Setting& transpose;
    const Setting& fine;
    const Setting& keyTrack;
    const Setting& level;
    const Setting& startPhase;
    const Setting& randomPhase;
    const Setting& detune;
    const Setting& spread;
    const int copies;

    double sampleRate = 48000;
    const Voice* voice = nullptr;
    std::array<double, maxCopies> positions{};  // In periods.
};

// Fills `sound` with read(level, i), moving from the level at one grid point to that at the next.
template <typename Read>
void readLevels(int from, int to, int count, int phase, UnisonCopies::Sound& sound, Read&& read) {
    for (size_t i = 0; i < static_cast<size_t>(count); ++i) sound[i] = read(from, i);
    if (from == to) return;
    for (size_t i = 0; i < static_cast<size_t>(count); ++i) {
        const float share = static_cast<float>(phase + static_cast<int>(i)) / static_cast<float>(controlInterval);
        sound[i] += (read(to, i) - sound[i]) * share;
    }
}

}  // namespace react2ap
