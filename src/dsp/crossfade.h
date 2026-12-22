// Linear fade between two values of a switch-like setting, 10 ms long unless told otherwise.
#pragma once

#include <algorithm>
#include <cmath>

namespace react2ap {

class Crossfade {
public:
    // With 0 ms, changes take effect at once.
    void prepare(double sampleRate, double milliseconds = 10) {
        position = length = static_cast<int>(std::lround(sampleRate * milliseconds / 1000));
    }

    void snap(double value) {
        from = to = value;
        position = length;
    }

    // Starts a fade to `value`. A running fade finishes first, so call this again after advancing.
    void request(double value) {
        if (active() || value == to) return;
        from = to;
        to = value;
        position = 0;
    }

    void advance(int samples) { position = std::min(length, position + samples); }

    bool active() const { return position < length; }
    int remaining() const { return length - position; }
    double source() const { return from; }
    double target() const { return to; }

    // How far the fade is, `ahead` samples from now.
    float progress(int ahead = 0) const {
        const int at = position + ahead;
        return at >= length ? 1.0f : static_cast<float>(at) / static_cast<float>(length);
    }

    // The faded value for one sample, then moves on. For settings whose two values can be blended.
    float next(double wanted) {
        request(wanted);
        if (!active()) return static_cast<float>(to);
        const float value = static_cast<float>(from) + static_cast<float>(to - from) * progress();
        advance(1);
        return value;
    }

private:
    double from = 0, to = 0;
    int length = 0;
    int position = 0;
};

}  // namespace react2ap
