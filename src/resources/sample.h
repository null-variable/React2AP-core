// Samples: decoding files and reading them at any speed.
#pragma once

#include <array>
#include <cstddef>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "dsp/aligned_buffer.h"

namespace react2ap {

inline constexpr double maxSampleSeconds = 60;

// Weights of a windowed sinc for places between two samples.
class SincTable {
public:
    static constexpr int points = 8;
    static constexpr int phases = 512;

    SincTable();

    // `share` is the distance from the sample before the place, from 0 up to 1.
    std::array<float, points> weights(float share) const {
        const float place = share * phases;
        const auto row = static_cast<size_t>(place);
        const float rest = place - static_cast<float>(row);
        std::array<float, points> out;
        for (size_t i = 0; i < points; ++i) out[i] = rows[row][i] + (rows[row + 1][i] - rows[row][i]) * rest;
        return out;
    }

private:
    std::vector<std::array<float, points>> rows;
};

class Sample {
public:
    // One or two channels, equally long and not empty. Makes the copies at lower rates. Slow, so call it
    // on a background thread.
    Sample(const std::vector<std::vector<float>>& channels, double sampleRate);

    size_t length() const { return frames; }
    double sampleRate() const { return rate; }

    // How many octaves faster than the file `step` is, limited to the copies there are. `step` counts
    // samples of the file per sample of the output.
    float octavesFor(double step) const;

    // What lies at `position`, in samples of the file. Silence outside of it. Each octave halves the
    // bandwidth; between two octaves both copies are blended.
    std::array<float, 2> read(float octaves, double position) const {
        const auto level = static_cast<size_t>(octaves);
        const float share = octaves - static_cast<float>(level);
        auto sound = readLevel(level, position);
        if (share > 0) {
            const auto next = readLevel(level + 1, position);
            for (size_t c = 0; c < 2; ++c) sound[c] += (next[c] - sound[c]) * share;
        }
        return sound;
    }

private:
    static constexpr int padding = SincTable::points;

    struct Level {
        double scale = 1;  // Samples of this copy per sample of the file.
        int length = 0;
        std::vector<AlignedBuffer> channels;  // With silence of `padding` samples at both ends.
    };

    std::array<float, 2> readLevel(size_t index, double position) const {
        const auto& level = levels[index];
        const double place = position * level.scale;
        constexpr int reach = SincTable::points / 2;
        if (!(place > -reach && place < level.length - 1 + reach)) return {0, 0};
        const int before = static_cast<int>(place + padding) - padding;  // Rounds down below 0 too.
        const auto weights = sinc.weights(static_cast<float>(place - before));
        std::array<float, 2> sound{};
        for (size_t c = 0; c < level.channels.size(); ++c) {
            const float* from = level.channels[c].data() + padding + before - (reach - 1);
            for (size_t i = 0; i < SincTable::points; ++i) sound[c] += from[i] * weights[i];
        }
        if (level.channels.size() == 1) sound[1] = sound[0];
        return sound;
    }

    const SincTable& sinc;
    size_t frames;
    double rate;
    std::vector<Level> levels;
};

// Reads a WAV, AIFF or FLAC file, up to maxSampleSeconds of it. Null, with the reason in `message`, when
// that fails. Slow, like the constructor.
std::shared_ptr<const Sample> decodeSample(std::span<const std::byte> file, std::string& message);

}  // namespace react2ap
