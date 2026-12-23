// The LFO inside a modulation effect, and the values it moves.
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>

#include "engine/block.h"

namespace react2ap {

// Values computed at the grid points, with straight lines between them.
template <size_t N>
struct MovingValues {
    std::array<double, N> from{}, to{};

    // `at` counts samples from the grid point the segment starts at.
    double operator()(size_t index, int at) const {
        return from[index] + (to[index] - from[index]) * at / controlInterval;
    }
};

class InnerLfo {
public:
    explicit InnerLfo(const Setting& rateSetting) : rate(rateSetting) {}

    void prepare(double sampleRate) {
        interval = controlInterval / sampleRate;
        reset();
    }

    void reset() { sounding = started = false; }

    // Call for every segment. `valueAt(index, periods, point)` gives a value at a grid point, from the
    // periods the LFO has run and the point's index in the settings.
    template <size_t N, typename F>
    void update(MovingValues<N>& values, const ProcessArgs& args, int segment, int first, int count, int phase, F&& valueAt) {
        if (phase == 0 || !started) {
            const bool follows = args.beat && rate.quarterNotes > 0;
            const auto inSong = [&](int samples) { return (*args.beat + args.beatsPerSample * samples) / rate.quarterNotes; };
            // The LFO starts with the first sound. The first call may come earlier, depending on the
            // buffer size.
            const bool continues = sounding;
            const double start = continues ? position : follows ? inSong(first - phase) : 0;
            position = follows ? inSong(first - phase + controlInterval) : start + interval * rate.segmentStart(segment);
            for (size_t i = 0; i < N; ++i) {
                values.from[i] = continues ? values.to[i] : valueAt(i, start, segment);
                values.to[i] = valueAt(i, position, segment + 1);
            }
            started = true;
        }
        if (!sounding) sounding = hasSound(args.inputs[0], first, count);
    }

private:
    static bool hasSound(const AudioView& input, int first, int count) {
        for (int i = first; i < first + count; ++i)
            if (std::max(std::fabs(input.channels[0][i]), std::fabs(input.channels[1][i])) >= silenceLevel) return true;
        return false;
    }

    const Setting& rate;
    double interval = 0;  // Seconds between grid points.
    double position = 0;  // In periods, at the end of the current segment.
    bool sounding = false;
    bool started = false;
};

}  // namespace react2ap
