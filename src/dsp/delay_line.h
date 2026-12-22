// Two-channel ring buffer.
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>

#include "dsp/aligned_buffer.h"

namespace react2ap {

class DelayLine {
public:
    // The interpolation reads one sample after the delayed one, which has to be written already.
    static constexpr double minInterpolatedDelay = 2;

    void prepare(int maxDelay, int maxFrames) {
        capacity = maxDelay + maxFrames;
        for (auto& channel : data) channel.assign(static_cast<size_t>(capacity), 0.0f);
        reset();
    }

    // Constant time: samples from before the reset read as zero.
    void reset() { position = filled = 0; }

    void write(const std::array<const float*, 2>& input, int frames) {
        const int first = std::min(frames, capacity - position);
        for (size_t c = 0; c < 2; ++c) {
            std::copy_n(input[c], first, data[c].data() + position);
            std::copy_n(input[c] + first, frames - first, data[c].data());
        }
        position = (position + frames) % capacity;
        filled = std::min(capacity, filled + frames);
    }

    void push(const std::array<float, 2>& samples) {
        for (size_t c = 0; c < 2; ++c) data[c][static_cast<size_t>(position)] = samples[c];
        position = position + 1 == capacity ? 0 : position + 1;
        filled = std::min(capacity, filled + 1);
    }

    // The sample written `age` samples ago; the newest one has age 1.
    float at(size_t channel, int age) const {
        if (age > filled) return 0.0f;
        const int index = position - age;
        return data[channel][static_cast<size_t>(index < 0 ? index + capacity : index)];
    }

    // Third-order Hermite interpolation between whole samples. Reads up to two samples past `age`.
    float interpolated(size_t channel, double age) const {
        const int whole = static_cast<int>(age);
        const auto t = static_cast<float>(age - whole);
        const float b = at(channel, whole);
        if (t == 0) return b;
        const float a = at(channel, whole - 1), c = at(channel, whole + 1), d = at(channel, whole + 2);
        const float c1 = 0.5f * (c - a);
        const float c2 = a - 2.5f * b + 2 * c - 0.5f * d;
        const float c3 = 0.5f * (d - a) + 1.5f * (b - c);
        return ((c3 * t + c2) * t + c1) * t + b;
    }

    // Reads `count` consecutive samples, the oldest of which has the given age.
    void read(size_t channel, int age, float* output, int count) const {
        const int missing = std::clamp(age - filled, 0, count);
        std::fill_n(output, missing, 0.0f);
        age -= missing;
        count -= missing;
        if (count == 0) return;
        const int start = position - age < 0 ? position - age + capacity : position - age;
        const int first = std::min(count, capacity - start);
        std::copy_n(data[channel].data() + start, first, output + missing);
        std::copy_n(data[channel].data(), count - first, output + missing + first);
    }

private:
    std::array<AlignedBuffer, 2> data;
    int capacity = 1;
    int position = 0;
    int filled = 0;
};

}  // namespace react2ap
