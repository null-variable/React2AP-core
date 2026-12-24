// Impulse responses: decoding files and shaping them for use.
#pragma once

#include <cstddef>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace react2ap {

inline constexpr double maxImpulseSeconds = 20;

struct Impulse {
    std::vector<std::vector<float>> channels;  // One or two, equally long and not empty.
    double sampleRate = 48000;
    bool shortened = false;  // The file was longer than maxImpulseSeconds.
};

// Reads a WAV, AIFF or FLAC file, up to `maxSeconds` of it. Null, with the reason in `message`, when
// that fails. Slow, so call it on a background thread.
std::shared_ptr<const Impulse> decodeImpulse(std::span<const std::byte> file, std::string& message,
                                             double maxSeconds = maxImpulseSeconds);

// Changes the sample rate of a sound. Both rates are whole numbers of Hz. Slow, like decodeImpulse.
std::vector<float> resample(const std::vector<float>& input, double from, double to, size_t length);

struct ImpulseShape {
    double start = 0;      // In percent of the whole.
    double length = 100;   // In percent of what `start` leaves.
    double stretch = 100;  // In percent.
    bool normalize = true;

    bool operator==(const ImpulseShape&) const = default;
};

// The filter taps for a sample rate, one set for each channel. Slow, like decodeImpulse.
std::vector<std::vector<float>> shapeImpulse(const Impulse& impulse, const ImpulseShape& shape, double sampleRate);

}  // namespace react2ap
