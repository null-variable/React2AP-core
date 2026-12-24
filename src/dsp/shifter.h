// What the methods of pitch shifting share, and the one without latency.
#pragma once

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>

#include "dsp/delay_line.h"

namespace react2ap {

// How far the pitch and the formants move, in semitones. Without formant preservation both are the same.
struct Shift {
    float pitch = 0, formant = 0;
};

inline double shiftRatio(float semitones) { return std::exp2(static_cast<double>(semitones) / 12); }

// `Control` holds what the settings ask for at one sample.
template <typename Control>
class Shifter {
public:
    virtual ~Shifter() = default;

    virtual int latencySamples() const = 0;
    // After this many silent samples nothing is left to play.
    virtual int64_t restSamples() const = 0;
    // Starts anew, as if `control` had been set for a long time.
    virtual void reset(const Control& control) = 0;
    // In place. In mono both channels hold the same samples.
    virtual void process(const std::array<float*, 2>& sound, const Control* controls, int count) = 0;
};

// Two taps that move through a short delay line, half a window apart. Each is silent while it jumps back.
class InstantShifter final : public Shifter<Shift> {
public:
    // Allocates.
    explicit InstantShifter(double sampleRate) : window(std::round(0.04 * sampleRate)) {
        line.prepare(static_cast<int>(window) + 8, 1);
    }

    int latencySamples() const override { return 0; }
    int64_t restSamples() const override { return static_cast<int64_t>(window) + 8; }

    void reset(const Shift&) override {
        line.reset();
        place = 0.5;
    }

    void process(const std::array<float*, 2>& sound, const Shift* shifts, int count) override {
        for (int i = 0; i < count; ++i) {
            line.push({sound[0][i], sound[1][i]});
            const double other = place < 0.5 ? place + 0.5 : place - 0.5;
            const auto gain = static_cast<float>(0.5 - 0.5 * std::cos(2 * std::numbers::pi * place));
            for (size_t c = 0; c < 2; ++c)
                sound[c][i] = gain * line.interpolated(c, ageAt(place)) + (1 - gain) * line.interpolated(c, ageAt(other));
            if (shifts[i].pitch != semitones) {
                semitones = shifts[i].pitch;
                ratio = shiftRatio(semitones);
            }
            place += (1 - ratio) / window;
            place -= std::floor(place);
        }
    }

private:
    double ageAt(double at) const { return DelayLine::minInterpolatedDelay + at * window; }

    double window;
    DelayLine line;
    double place = 0.5;  // Of the first tap in the window, 0 to 1.
    float semitones = 0;
    double ratio = 1;
};

}  // namespace react2ap
