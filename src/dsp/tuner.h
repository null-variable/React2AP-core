// Decides how far a voice has to move to be in tune.
#pragma once

#include <cmath>

#include "dsp/scales.h"
#include "dsp/shifter.h"

namespace react2ap {

struct Tuning {
    float speed = 0;      // In ms.
    float amount = 100;   // In %.
    float tolerance = 0;  // In cents.
    float reference = 440;
    unsigned scale = chromaticScale;  // Counts from C.
};

// The planner of a MonoShifter that corrects the pitch.
class Tuner {
public:
    using Control = Tuning;

    explicit Tuner(double newSampleRate) : sampleRate(newSampleRate) {}

    // Also for every part without a pitch, after which the next note starts uncorrected.
    void reset() {
        hasTarget = false;
        correction = 0;
    }

    // `period` and `elapsed`, the time since the last call, are in samples.
    Shift plan(const Tuning& tuning, double period, double elapsed) {
        const double note = 69 + 12 * std::log2(sampleRate / period / static_cast<double>(tuning.reference));
        const int nearest = nearestNote(tuning.scale, note);
        // Without this margin a voice between two notes would jump back and forth.
        constexpr double margin = 0.2;
        if (!hasTarget || !isInScale(tuning.scale, target) || std::fabs(note - nearest) + margin <= std::fabs(note - target))
            target = nearest;
        hasTarget = true;

        const double off = target - note;
        const double wanted = std::fabs(off) * 100 < static_cast<double>(tuning.tolerance) ? 0 : off * static_cast<double>(tuning.amount) / 100;
        const double keep = tuning.speed > 0 ? std::exp(-1000 * elapsed / (static_cast<double>(tuning.speed) * sampleRate)) : 0;
        correction = wanted + (correction - wanted) * keep;
        return {static_cast<float>(correction), 0};
    }

private:
    static int nearestNote(unsigned scale, double note) {
        int below = static_cast<int>(std::floor(note)), above = below + 1;
        while (!isInScale(scale, below)) --below;  // Every scale has its root, so this ends.
        while (!isInScale(scale, above)) ++above;
        return note - below <= above - note ? below : above;
    }

    double sampleRate;
    bool hasTarget = false;
    int target = 0;         // A MIDI note.
    double correction = 0;  // In semitones.
};

}  // namespace react2ap
