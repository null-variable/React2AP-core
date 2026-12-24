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

// How many harmonics each version has. The last version has none.
struct HarmonicLevels {
    static constexpr int perOctave = 3;

    int most = 0;  // Of the first version.

    int harmonicsOf(int level) const {
        return static_cast<int>(most * std::exp2(-static_cast<double>(level) / perOctave) + 1e-9);
    }

    int last() const {
        int level = 0;
        while (harmonicsOf(level) > 0) ++level;
        return level;
    }

    // The first level whose harmonics all stay below half the sample rate. `step` is in periods per sample.
    int levelFor(double step, int lastLevel) const {
        if (step * most <= 0.5) return 0;
        int level = std::clamp(static_cast<int>(std::log2(step * 2 * most) * perOctave), 0, lastLevel);
        while (level < lastLevel && harmonicsOf(level) * step > 0.5) ++level;
        return level;
    }
};

// `table` holds a period of `length` samples with one more in front and two more behind. `position` is
// in periods, from 0 up to 1.
inline float readPeriod(const float* table, int length, double position) {
    const double place = position * length;
    const auto index = std::min(static_cast<size_t>(place), static_cast<size_t>(length - 1));
    const auto t = static_cast<float>(place - static_cast<double>(index));
    const float* p = table + index;  // Starts one sample early.
    const float slope = 0.5f * (p[2] - p[0]);
    const float a = 1.5f * (p[1] - p[2]) + 0.5f * (p[3] - p[0]);
    const float b = p[0] - 2.5f * p[1] + 2 * p[2] - 0.5f * p[3];
    return ((a * t + b) * t + slope) * t + p[1];
}

// Writes the length + 3 samples that readPeriod needs.
inline void writePeriod(const float* wave, int length, float* table) {
    for (int i = 0; i < length + 3; ++i) table[i] = wave[(i + length - 1) % length];
}

class WaveTables {
public:
    static constexpr int length = 4096;
    static constexpr HarmonicLevels levels{1024};  // Leaves room for the interpolation.

    // sineOf(k) is the amplitude of harmonic k, counted from 1.
    template <typename SineOf>
    explicit WaveTables(SineOf&& sineOf) : tables(static_cast<size_t>(levels.last() + 1)) {
        RealFft fft(length);
        AlignedBuffer bins(length), wave(length);
        for (size_t level = 0; level < tables.size(); ++level) {
            const int harmonics = levels.harmonicsOf(static_cast<int>(level));
            std::fill(bins.begin(), bins.end(), 0.0f);
            for (int k = 1; k <= harmonics; ++k)
                bins[static_cast<size_t>(2 * k + 1)] = static_cast<float>(-0.5 * sineOf(k));
            fft.inverseOrdered(bins.data(), wave.data());
            tables[level].resize(static_cast<size_t>(length + 3));
            writePeriod(wave.data(), length, tables[level].data());
        }
    }

    int levelFor(double step) const { return levels.levelFor(step, silentLevel()); }

    // The last level with a sound: only the first harmonic.
    int sineLevel() const { return static_cast<int>(tables.size()) - 2; }
    int silentLevel() const { return static_cast<int>(tables.size()) - 1; }

    float read(int level, double position) const {
        return readPeriod(tables[static_cast<size_t>(level)].data(), length, position);
    }

private:
    std::vector<AlignedBuffer> tables;
};

}  // namespace react2ap
