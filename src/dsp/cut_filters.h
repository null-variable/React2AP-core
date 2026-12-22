// The first-order lowCut and highCut of the delay and reverb blocks.
#pragma once

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>

#include "dsp/crossfade.h"
#include "dsp/glide.h"
#include "dsp/one_pole.h"

namespace react2ap {

class CutFilters {
public:
    CutFilters(const Setting& lowCut, const Setting& highCut) : low(lowCut), high(highCut) {}

    void prepare(double rate) {
        sampleRate = rate;
        fade.prepare(rate);
        lowCache = highCache = {};
        reset();
    }

    void reset() {
        fade.snap(low.value() > lowOff);
        lowFilters = {};
        highStates = {};
    }

    // Call for every stretch between grid points, before running it.
    void setSegment(int segment, int phase) {
        if (phase == 0) {
            const bool cuts = low.segmentStart(segment) > lowOff || low.segmentEnd(segment) > lowOff;
            if (cuts && !fade.active() && fade.target() == 0) lowFilters = {};
            fade.request(cuts);
        }
        lowCoefficient = {lowAt(0, low.segmentStart(segment)), lowAt(1, low.segmentEnd(segment))};
        pole = {poleAt(0, high.segmentStart(segment)), poleAt(1, high.segmentEnd(segment))};
    }

    // `at` counts from the last grid point, `ahead` from the last call of advance.
    float run(size_t channel, float x, int at, int ahead) {
        if (cutsLows()) {
            const float share = fade.target() != 0 ? fade.progress(ahead) : 1 - fade.progress(ahead);
            x -= share * lowFilters[channel].lowpass(x, lowCoefficient(at));
        }
        return highStates[channel] = x + pole(at) * (highStates[channel] - x);
    }

    void advance(int samples) { fade.advance(samples); }

    // How much the high cut delays low frequencies.
    double delaySamples() const {
        const double p = poleOf(high.value());
        return p / (1 - p);
    }

    int64_t lowCutTail() const { return cutsLows() ? OnePole::decaySamples(low.value(), sampleRate, 120) : 0; }

private:
    static constexpr double lowOff = 20, highOff = 20000;

    struct Cached {
        double hz = 0, value = 0;
    };

    bool cutsLows() const { return fade.active() || fade.target() != 0; }

    double poleOf(double hz) const { return hz >= highOff ? 0 : std::exp(-2 * std::numbers::pi * hz / sampleRate); }

    double lowAt(size_t end, double hz) {
        auto& entry = lowCache[end];
        if (entry.hz != hz) entry = {hz, static_cast<double>(OnePole::coefficient(hz, sampleRate))};
        return entry.value;
    }

    double poleAt(size_t end, double hz) {
        auto& entry = highCache[end];
        if (entry.hz != hz) entry = {hz, poleOf(hz)};
        return entry.value;
    }

    const Setting& low;
    const Setting& high;
    double sampleRate = 48000;
    Crossfade fade;  // 1 while the low cut is on.
    std::array<Cached, 2> lowCache, highCache;  // For both ends of a segment.
    Glide lowCoefficient{0, 0}, pole{0, 0};
    std::array<OnePole, 2> lowFilters;
    std::array<float, 2> highStates{};
};

}  // namespace react2ap
