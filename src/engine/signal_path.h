// Pieces the engine puts between blocks: buffers, aligning delays and bypass switches.
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <limits>

#include "dsp/aligned_buffer.h"
#include "dsp/delay_line.h"
#include "engine/block.h"

namespace react2ap {

class StereoBuffer {
public:
    void prepare(int channelCount, int maxFrames) {
        count = channelCount;
        for (size_t c = 0; c < 2; ++c)
            data[c].assign(static_cast<int>(c) < channelCount ? static_cast<size_t>(maxFrames) : 0, 0.0f);
    }

    OutputView output() { return {{data[0].data(), data[count == 2 ? 1 : 0].data()}, count}; }
    AudioView view() const { return {{data[0].data(), data[count == 2 ? 1 : 0].data()}, count, false}; }

private:
    std::array<AlignedBuffer, 2> data;
    int count = 1;
};

struct Level {
    bool finite = true;
    bool silent = true;
};

inline Level measure(const AudioView& view, int frames) {
    Level level;
    for (size_t c = 0; c < static_cast<size_t>(view.channelCount); ++c) {
        int bad = 0, loud = 0;
        for (int i = 0; i < frames; ++i) {
            const float size = std::fabs(view.channels[c][i]);
            bad |= !(size <= std::numeric_limits<float>::max());  // Also catches NaN.
            loud |= size >= silenceLevel;
        }
        level.finite = level.finite && bad == 0;
        level.silent = level.silent && loud == 0;
    }
    return level;
}

// Delays a signal by a fixed time so that it lines up with a slower path. The samples of a silent
// view must be zero.
class AlignmentDelay {
public:
    void prepare(int samples, int channelCount, int maxFrames) {
        delay = samples;
        if (delay == 0) return;
        line.prepare(delay, maxFrames);
        buffer.prepare(channelCount, maxFrames);
        reset();
    }

    void reset() {
        if (delay == 0) return;
        line.reset();
        quiet = delay;
    }

    // Whether delayed sound is still on its way.
    bool pending() const { return quiet < delay; }

    AudioView run(const AudioView& input, int frames) {
        if (delay == 0 || (input.silent && !pending())) return input;
        line.write(input.channels, frames);
        const auto output = buffer.output();
        for (size_t c = 0; c < static_cast<size_t>(output.channelCount); ++c)
            line.read(c, delay + frames, output.channels[c], frames);
        quiet = input.silent ? std::min(delay, quiet + frames) : 0;
        return buffer.view();
    }

private:
    DelayLine line;
    StereoBuffer buffer;
    int delay = 0;
    int quiet = 0;  // Silent samples written since the last sound, up to `delay`.
};

// Fades between processed and bypassed sound. Its steps begin and end on grid points, so the caller
// must stop at every grid point while isSwitching.
class BypassSwitch {
public:
    void prepare(double sampleRate, int latency) {
        fadeLength = roundUp(static_cast<int>(std::lround(sampleRate * 0.01)));
        warmLength = roundUp(latency);
    }

    void snap(bool bypassed) {
        state = bypassed ? State::bypassed : State::active;
        remaining = 0;
    }

    // Call at each grid point.
    void update(bool wantsBypass) {
        if (remaining == 0) {
            if (state == State::fadeOut) state = State::bypassed;
            else if (state == State::fadeIn) state = State::active;
            else if (state == State::warmUp) enter(State::fadeIn, fadeLength);
        }
        if (state == State::active && wantsBypass) enter(State::fadeOut, fadeLength);
        else if (state == State::warmUp && wantsBypass) snap(true);
        else if (state == State::bypassed && !wantsBypass) {
            // A cleared processor is silent for the length of its latency. Fade in after that.
            if (warmLength > 0) enter(State::warmUp, warmLength);
            else enter(State::fadeIn, fadeLength);
        }
    }

    void advance(int frames) { remaining = std::max(0, remaining - frames); }

    bool isSwitching() const { return state != State::active && state != State::bypassed; }
    bool needsProcessing() const { return state != State::bypassed; }
    bool isActive() const { return state == State::active; }

    // The share of the processed sound, `ahead` samples from now.
    float wet(int ahead) const {
        const float left = static_cast<float>(remaining - ahead) / static_cast<float>(fadeLength);
        switch (state) {
            case State::active: return 1;
            case State::fadeOut: return left;
            case State::fadeIn: return 1 - left;
            case State::bypassed:
            case State::warmUp: break;
        }
        return 0;
    }

private:
    enum class State { active, fadeOut, bypassed, warmUp, fadeIn };

    static int roundUp(int samples) { return (samples + controlInterval - 1) / controlInterval * controlInterval; }

    void enter(State next, int length) {
        state = next;
        remaining = length;
    }

    State state = State::active;
    int fadeLength = controlInterval;
    int warmLength = 0;
    int remaining = 0;
};

}  // namespace react2ap
