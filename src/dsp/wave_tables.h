// One period of a waveform in several versions, each with fewer harmonics than the one before, so that
// a version without aliasing exists for every pitch.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <numbers>
#include <vector>

#include "dsp/aligned_buffer.h"
#include "dsp/fft.h"

namespace react2ap {

class WaveTables {
public:
    static constexpr int length = 4096;
    static constexpr int mostHarmonics = 1024;  // Leaves room for the interpolation.
    static constexpr int levelsPerOctave = 3;

    // sineOf(k) is the amplitude of harmonic k, counted from 1.
    template <typename SineOf>
    explicit WaveTables(SineOf&& sineOf) {
        RealFft fft(length);
        AlignedBuffer bins(length), wave(length);
        for (int level = 0;; ++level) {
            const int harmonics = harmonicsOf(level);
            std::fill(bins.begin(), bins.end(), 0.0f);
            for (int k = 1; k <= harmonics; ++k)
                bins[static_cast<size_t>(2 * k + 1)] = static_cast<float>(-0.5 * sineOf(k));
            fft.inverseOrdered(bins.data(), wave.data());
            auto& table = tables.emplace_back(static_cast<size_t>(length + 3));
            for (size_t i = 0; i < table.size(); ++i) table[i] = wave[(i + length - 1) % length];
            if (harmonics == 0) break;
        }
    }

    // The first level whose harmonics all stay below half the sample rate. `step` is in periods per sample.
    int levelFor(double step) const {
        const int last = static_cast<int>(tables.size()) - 1;
        if (step * mostHarmonics <= 0.5) return 0;
        int level = std::clamp(static_cast<int>(std::log2(step * 2 * mostHarmonics) * levelsPerOctave), 0, last);
        while (level < last && harmonicsOf(level) * step > 0.5) ++level;
        return level;
    }

    // The last level with a sound: only the first harmonic.
    int sineLevel() const { return static_cast<int>(tables.size()) - 2; }
    int silentLevel() const { return static_cast<int>(tables.size()) - 1; }

    // `position` is in periods, from 0 up to 1.
    float read(int level, double position) const {
        const double place = position * length;
        const auto index = std::min(static_cast<size_t>(place), static_cast<size_t>(length - 1));
        const auto t = static_cast<float>(place - static_cast<double>(index));
        const float* p = tables[static_cast<size_t>(level)].data() + index;  // Starts one sample early.
        const float slope = 0.5f * (p[2] - p[0]);
        const float a = 1.5f * (p[1] - p[2]) + 0.5f * (p[3] - p[0]);
        const float b = p[0] - 2.5f * p[1] + 2 * p[2] - 0.5f * p[3];
        return ((a * t + b) * t + slope) * t + p[1];
    }

private:
    static int harmonicsOf(int level) {
        return static_cast<int>(mostHarmonics * std::exp2(-static_cast<double>(level) / levelsPerOctave) + 1e-9);
    }

    std::vector<AlignedBuffer> tables;
};

}  // namespace react2ap
