// The phase of an oscillator that runs at audio rate inside an effect.
#pragma once

#include <algorithm>
#include <cmath>

#include "engine/block.h"

namespace react2ap {

class Carrier {
public:
    void prepare(double newSampleRate) {
        sampleRate = newSampleRate;
        reset();
    }

    void reset() {
        position = 0;
        sounding = false;
    }

    // The phase for one sample of the input, in periods from 0 to 1. It starts with the first sound: the
    // first call may come earlier, depending on the buffer size.
    double next(float left, float right, double hertz) {
        sounding = sounding || std::max(std::fabs(left), std::fabs(right)) >= silenceLevel;
        if (!sounding) return 0;
        const double now = position;
        position += hertz / sampleRate;
        position -= std::floor(position);
        return now;
    }

private:
    double sampleRate = 48000;
    double position = 0;
    bool sounding = false;
};

}  // namespace react2ap
