// Pitch shifting of mixed sound with Signalsmith Stretch.
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

#include <signalsmith-stretch/signalsmith-stretch.h>

#include "dsp/shifter.h"

namespace react2ap {

class PolyShifter final : public Shifter<Shift> {
public:
    // Allocates.
    PolyShifter(double sampleRate, int channelCount) : channels(static_cast<size_t>(channelCount)) {
        interval = static_cast<int>(std::lround(0.03 * sampleRate));
        // Splitting the work over the interval costs one interval of latency.
        stretch.configure(channelCount, 4 * interval, interval, true);
        tonalityLimit = static_cast<float>(8000 / sampleRate);
        // How finely the formants are told from the harmonics. The library's own guess of the pitch is 0 for
        // exact harmonics, which would leave the formants where they are.
        stretch.setFormantBase(static_cast<float>(200 / sampleRate));
        shifts.resize(static_cast<size_t>(stretch.inputLatency()) + 1);
        reset({});
    }

    int latencySamples() const override { return stretch.inputLatency() + stretch.outputLatency(); }
    // The last window with sound, and its way through the output.
    int64_t restSamples() const override { return 2 * static_cast<int64_t>(stretch.blockSamples() + interval); }

    void reset(const Shift& shift) override {
        stretch.reset();
        std::fill(shifts.begin(), shifts.end(), shift);
        position = 0;
        untilNext = 0;
    }

    void process(const std::array<float*, 2>& sound, const Shift* wanted, int count) override {
        for (int first = 0; first < count;) {
            if (untilNext == 0) {
                apply(shifts[position]);  // The oldest, from the middle of the window.
                untilNext = interval;
            }
            const int length = std::min({count - first, untilNext, static_cast<int>(input[0].size())});
            const std::array<float*, 2> part{sound[0] + first, sound[1] + first};
            for (size_t c = 0; c < channels; ++c)
                for (int i = 0; i < length; ++i) input[c][static_cast<size_t>(i)] = part[c][i] + floorLevel;
            stretch.process(input, length, part, length);
            for (size_t c = 0; c < channels; ++c)
                for (int i = 0; i < length; ++i) part[c][i] -= floorLevel;
            for (int i = first; i < first + length; ++i) {
                shifts[position] = wanted[i];
                if (++position == shifts.size()) position = 0;
            }
            untilNext -= length;
            first += length;
        }
    }

private:
    // Stretch looks for silence in whole buffers, which would make the output depend on their size. With this
    // much added it never finds any.
    static constexpr float floorLevel = 1e-7f;

    void apply(const Shift& shift) {
        stretch.setTransposeFactor(static_cast<float>(shiftRatio(shift.pitch)), tonalityLimit);
        if (shift.formant == shift.pitch) stretch.setFormantFactor(1, false);
        else stretch.setFormantFactor(static_cast<float>(shiftRatio(shift.formant)), true);
    }

    signalsmith::stretch::SignalsmithStretch<float> stretch{1};  // A fixed seed.
    size_t channels;
    int interval = 1440;
    float tonalityLimit = 0;
    std::array<std::array<float, 64>, 2> input{};  // Stretch still reads its input after it has written output.
    std::vector<Shift> shifts;  // A ring. `position` is the oldest.
    size_t position = 0;
    int untilNext = 0;
};

}  // namespace react2ap
