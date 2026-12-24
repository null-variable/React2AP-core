// Wavetables: decoding files and holding every frame in versions without aliasing.
#pragma once

#include <cstddef>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "dsp/aligned_buffer.h"
#include "dsp/wave_tables.h"

namespace react2ap {

inline constexpr int maxWavetableFrames = 256;
inline constexpr int minFrameLength = 32;
inline constexpr int maxFrameLength = 4096;

class Wavetable {
public:
    // The frames follow each other in `samples`, which holds at least one. What is left at the end is
    // not used, nor are frames after the last one allowed. `frameLength` is a power of two within the
    // limits above. Slow, so call it on a background thread.
    Wavetable(std::span<const float> samples, int frameLength);

    int frames() const { return frameCount; }

    // `step` is in periods per sample.
    int levelFor(double step) const { return levels.levelFor(step, static_cast<int>(tables.size()) - 1); }

    // `position` is in periods, from 0 up to 1.
    float read(int level, int frame, double position) const {
        const auto& table = tables[static_cast<size_t>(level)];
        return readPeriod(table.samples.data() + static_cast<size_t>(frame) * static_cast<size_t>(table.length + 3),
                          table.length, position);
    }

private:
    struct Table {
        int length = 0;  // Of a frame. Fewer harmonics need fewer samples.
        AlignedBuffer samples;
    };

    int frameCount;
    HarmonicLevels levels;
    std::vector<Table> tables;
};

// Null, with the reason in `message`, when the file cannot be used. Slow, like the constructor.
std::shared_ptr<const Wavetable> decodeWavetable(std::span<const std::byte> file, std::string& message);

}  // namespace react2ap
