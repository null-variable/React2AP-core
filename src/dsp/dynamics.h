// What the dynamics blocks share: measuring levels and smoothing gains.
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>

#include "dsp/aligned_buffer.h"
#include "dsp/filter.h"
#include "dsp/glide.h"
#include "engine/block.h"

namespace react2ap {

// Turns times into the factor a one-pole smoother keeps per sample. The time is that of reaching 63 %.
class SmoothingTime {
public:
    void prepare(double newSampleRate) {
        sampleRate = newSampleRate;
        cached = {};
    }

    Glide glide(const Setting& milliseconds, int segment, double scale = 1) {
        return {keep(0, milliseconds.segmentStart(segment) * scale), keep(1, milliseconds.segmentEnd(segment) * scale)};
    }

private:
    struct Entry {
        double milliseconds = -1, factor = 0;
    };

    double keep(size_t index, double milliseconds) {
        auto& entry = cached[index];
        if (entry.milliseconds != milliseconds)
            entry = {milliseconds, std::exp(-1000 / (milliseconds * sampleRate))};
        return entry.factor;
    }

    double sampleRate = 48000;
    std::array<Entry, 2> cached;  // For both ends of a segment.
};

// The options of `lookahead` in milliseconds. The limiter leaves out the first one.
inline constexpr std::array<double, 5> lookaheadTimes{0, 1, 2, 5, 10};

inline int lookaheadSamples(double milliseconds, double sampleRate) {
    return static_cast<int>(std::ceil(milliseconds * sampleRate / 1000 - 1e-9));
}

// The root mean square of the last 10 ms.
class RmsWindow {
public:
    void prepare(double sampleRate) {
        squares.assign(static_cast<size_t>(std::max(1L, std::lround(sampleRate * 0.01))), 0.0f);
        reset();
    }

    void reset() {
        std::fill(squares.begin(), squares.end(), 0.0f);
        position = 0;
        sum = sinceStart = 0;
    }

    float next(float sample) {
        const float square = sample * sample;
        sum += static_cast<double>(square) - static_cast<double>(squares[position]);
        sinceStart += static_cast<double>(square);
        squares[position] = square;
        if (++position == squares.size()) {
            // A sum built without subtractions replaces the running one, so rounding cannot pile up.
            position = 0;
            sum = sinceStart;
            sinceStart = 0;
        }
        return static_cast<float>(std::sqrt(std::max(0.0, sum) / static_cast<double>(squares.size())));
    }

private:
    AlignedBuffer squares;
    size_t position = 0;
    double sum = 0;
    double sinceStart = 0;  // Of the samples since the start of the buffer.
};

// `stereoLink` as a share from 0 to 1.
inline Glide linkShare(const Setting& stereoLink, int segment) {
    return {stereoLink.segmentStart(segment) / 100, stereoLink.segmentEnd(segment) / 100};
}

// Moves the levels of both channels towards the louder one. Returns how many levels there are for
// `outputs` channels: one when all of them share it.
inline int linkLevels(SegmentBuffer& levels, int channels, int outputs, const Glide& link, int phase, int count) {
    if (channels == 1) return 1;
    const bool shared = outputs == 1 || (link.start >= 1 && link.change == 0);
    for (int i = 0; i < count; ++i) {
        float& left = levels[0][static_cast<size_t>(i)];
        float& right = levels[1][static_cast<size_t>(i)];
        const float louder = std::max(left, right);
        const float share = shared ? 1.0f : link(phase + i);
        left = shared ? louder : left + (louder - left) * share;
        right = shared ? louder : right + (louder - right) * share;
    }
    return shared ? 1 : 2;
}

// Turns a signal into its peak or RMS level.
class LevelMeter {
public:
    void prepare(double sampleRate) {
        for (auto& window : windows) window.prepare(sampleRate);
    }

    void reset() {
        for (auto& window : windows) window.reset();
        wasRms = false;
    }

    void process(SegmentBuffer& audio, int channels, bool rms, int count) {
        if (rms && !wasRms)
            for (auto& window : windows) window.reset();
        wasRms = rms;
        for (size_t c = 0; c < static_cast<size_t>(channels); ++c)
            for (size_t i = 0; i < static_cast<size_t>(count); ++i)
                audio[c][i] = rms ? windows[c].next(audio[c][i]) : std::fabs(audio[c][i]);
    }

private:
    std::array<RmsWindow, 2> windows;
    bool wasRms = false;
};

// Filters the detection signal, measures it and links the channels.
class LevelDetector {
public:
    explicit LevelDetector(const Settings& settings)
        : mode(settings["detector"]),
          link(settings["stereoLink"]),
          lowCut(settings["detectorLowCut"]),
          highCut(settings["detectorHighCut"]) {}

    void prepare(double sampleRate) {
        for (auto& filter : filters) filter.prepare(sampleRate);
        meter.prepare(sampleRate);
    }

    void reset() {
        filters[0].reset(lowCutShape(0), {lowCut.value()});
        filters[1].reset(highCutShape(0), {highCut.value()});
        meter.reset();
    }

    // Replaces the signal by its level. Returns the same as linkLevels.
    int process(SegmentBuffer& audio, int channels, int outputs, int segment, int phase, int count) {
        filters[0].process(audio, channels, lowCutShape(segment), {lowCut.segmentStart(segment)},
                           {lowCut.segmentEnd(segment)}, phase, count);
        filters[1].process(audio, channels, highCutShape(segment), {highCut.segmentStart(segment)},
                           {highCut.segmentEnd(segment)}, phase, count);

        meter.process(audio, channels, mode.value() != 0, count);
        return linkLevels(audio, channels, outputs, linkShare(link, segment), phase, count);
    }

private:
    // The ends of the ranges switch the filters off.
    FilterShape lowCutShape(int segment) const {
        const bool off = lowCut.segmentStart(segment) <= 20 && lowCut.segmentEnd(segment) <= 20;
        return {off ? FilterType::off : FilterType::highpass};
    }
    FilterShape highCutShape(int segment) const {
        const bool off = highCut.segmentStart(segment) >= 20000 && highCut.segmentEnd(segment) >= 20000;
        return {off ? FilterType::off : FilterType::lowpass};
    }

    const Setting& mode;
    const Setting& link;
    const Setting& lowCut;
    const Setting& highCut;
    std::array<Filter, 2> filters;
    LevelMeter meter;
};

}  // namespace react2ap
