// Impulse responses: decoding files, holding what a resource currently is, and shaping it for use.
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <utility>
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

// The current content of one impulse resource, null while it is empty.
class ImpulseSlot {
public:
    // Not for the audio thread, which only watches the version.
    void set(std::shared_ptr<const Impulse> impulse) {
        {
            const std::lock_guard lock(mutex);
            current.swap(impulse);
        }
        changes.fetch_add(1, std::memory_order_release);
    }

    std::shared_ptr<const Impulse> get() const {
        const std::lock_guard lock(mutex);
        return current;
    }

    // Any thread. Goes up with every change.
    uint32_t version() const { return changes.load(std::memory_order_acquire); }

private:
    mutable std::mutex mutex;
    std::shared_ptr<const Impulse> current;
    std::atomic<uint32_t> changes{0};
};

}  // namespace react2ap
