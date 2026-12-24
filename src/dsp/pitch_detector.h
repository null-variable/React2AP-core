// Finds the pitch of a single voice or instrument with the YIN method, for the audio thread.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <optional>
#include <vector>

#include "dsp/aligned_buffer.h"
#include "dsp/fft.h"

namespace react2ap {

struct PitchRange {
    double lowest;  // In Hz.
    double highest;
};

// In the order of the options of the `range` settings.
inline constexpr PitchRange pitchRanges[] = {{40, 400}, {70, 800}, {140, 1600}};

struct DetectedPitch {
    double period = 0;      // In samples. 0 when no period within the range was found.
    double confidence = 0;  // 0 to 1.
};

class PitchDetector {
public:
    // Allocates.
    void prepare(double sampleRate, const PitchRange& range) {
        // Room for a pitch slightly outside the range and for the neighbours of its lag.
        const double margin = 1.03;
        longest = static_cast<size_t>(std::ceil(sampleRate / range.lowest * margin)) + 2;
        shortestPeriod = sampleRate / range.highest / margin;
        window = longest;
        hop = 256 * static_cast<size_t>(std::max(1L, std::lround(sampleRate / 48000)));

        history.assign(window + longest, 0.0f);
        recent.assign(window + longest, 0.0f);
        difference.assign(longest + 1, 0.0f);
        normalized.assign(longest + 1, 1.0f);
        int size = 32;
        while (static_cast<size_t>(size) < window + longest) size *= 2;
        fft.emplace(size);
        for (auto* buffer : {&time, &spectrumA, &spectrumB, &product}) buffer->assign(static_cast<size_t>(size), 0.0f);
        reset();
    }

    void reset() {
        std::fill(history.begin(), history.end(), 0.0f);
        position = 0;
        untilNext = hop;
        latest = {};
    }

    // True when the sample completed a new result.
    bool push(float sample) {
        history[position] = sample;
        if (++position == history.size()) position = 0;
        if (--untilNext > 0) return false;
        untilNext = hop;
        latest = analyze();
        return true;
    }

    const DetectedPitch& result() const { return latest; }

private:
    DetectedPitch analyze() {
        const auto split = history.begin() + static_cast<std::ptrdiff_t>(position);
        std::copy(history.begin(), split, std::copy(split, history.end(), recent.begin()));
        if (!computeDifference()) return {};

        // Dips count as equally deep within this distance. The first of them is the period, the others
        // are its multiples.
        constexpr float tolerance = 0.1f;
        const float deepest = *std::min_element(normalized.begin() + 1, normalized.end());
        size_t lag = 1;
        while (normalized[lag] > deepest + tolerance) ++lag;
        while (lag < longest && normalized[lag + 1] < normalized[lag]) ++lag;
        const double confidence = std::clamp(1.0 - static_cast<double>(normalized[lag]), 0.0, 1.0);
        if (lag >= longest || bottom(lag) < shortestPeriod) return {0, confidence};
        return {refine(lag, normalized[lag]), confidence};
    }

    // The squared difference between the window and itself moved by each lag, plain and relative to its
    // mean over the shorter lags. False for silence and for a constant level.
    bool computeDifference() {
        double energy = 0;
        for (size_t i = 0; i < window; ++i) energy += square(recent[i]);
        double movedEnergy = energy;
        for (size_t i = window; i < recent.size(); ++i) movedEnergy += square(recent[i]);
        constexpr double silentPower = 1e-12;  // -120 dBFS.
        if (movedEnergy <= silentPower * static_cast<double>(recent.size())) return false;

        // Convolving with the reversed window correlates. What wraps around lands before the first lag.
        std::fill(time.begin(), time.end(), 0.0f);
        std::reverse_copy(recent.begin(), recent.begin() + static_cast<std::ptrdiff_t>(window), time.begin());
        fft->forward(time.data(), spectrumA.data());
        std::fill(time.begin(), time.end(), 0.0f);
        std::copy(recent.begin(), recent.end(), time.begin());
        fft->forward(time.data(), spectrumB.data());
        std::fill(product.begin(), product.end(), 0.0f);
        fft->multiplyAdd(spectrumA.data(), spectrumB.data(), product.data());
        fft->inverse(product.data(), time.data());

        const double scale = 2.0 / fft->size();
        movedEnergy = energy;
        double sum = 0;
        for (size_t lag = 1; lag <= longest; ++lag) {
            movedEnergy += square(recent[lag + window - 1]) - square(recent[lag - 1]);
            const double value = std::max(0.0, energy + movedEnergy - scale * static_cast<double>(time[window - 1 + lag]));
            sum += value;
            difference[lag] = static_cast<float>(value);
            normalized[lag] = sum > 0 ? static_cast<float>(value * static_cast<double>(lag) / sum) : 1.0f;
        }
        // Differences this small are only rounding errors of the FFT.
        return sum > 1e-5 * energy * static_cast<double>(longest);
    }

    // Measures at the highest multiple that is still a clear dip, which divides the error by it.
    double refine(size_t lag, float depth) const {
        double period = bottom(lag);
        for (int multiple = 2; period * multiple + 1 < static_cast<double>(longest); multiple *= 2) {
            auto at = static_cast<size_t>(std::lround(period * multiple));
            const size_t first = at;
            while (at + 1 < longest && difference[at + 1] < difference[at]) ++at;
            while (at > 1 && difference[at - 1] < difference[at]) --at;
            const size_t moved = at > first ? at - first : first - at;
            // The last period was at most a sample off at half this lag. A longer way leads to another dip.
            if (moved > 2 || normalized[at] > depth + 0.1f) break;
            period = bottom(at) / multiple;
        }
        return period;
    }

    // The lowest point of the parabola through a lag and its neighbours.
    double bottom(size_t lag) const {
        if (lag < 2 || lag >= longest) return static_cast<double>(lag);
        const auto before = static_cast<double>(difference[lag - 1]);
        const auto here = static_cast<double>(difference[lag]);
        const auto after = static_cast<double>(difference[lag + 1]);
        const double curve = before - 2 * here + after;
        if (curve <= 0) return static_cast<double>(lag);
        return static_cast<double>(lag) + std::clamp(0.5 * (before - after) / curve, -0.5, 0.5);
    }

    static double square(float x) { return static_cast<double>(x) * static_cast<double>(x); }

    size_t longest = 0;  // The longest lag.
    size_t window = 0;
    size_t hop = 256;
    double shortestPeriod = 0;
    std::vector<float> history;  // A ring. `position` is its oldest sample.
    std::vector<float> recent;   // The same in order of time.
    std::vector<float> difference, normalized;  // By lag.
    std::optional<RealFft> fft;
    AlignedBuffer time, spectrumA, spectrumB, product;
    size_t position = 0;
    size_t untilNext = 256;
    DetectedPitch latest;
};

}  // namespace react2ap
