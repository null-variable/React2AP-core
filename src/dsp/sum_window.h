// Sums over the last stretch of time, put together from pieces of any length.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <deque>

namespace react2ap {

template <size_t count>
struct Sums {
    std::array<double, count> values{};
    int64_t frames = 0;
};

// Not for the audio thread: it allocates.
template <size_t count>
class SumWindow {
public:
    void prepare(double windowFrames) {
        length = static_cast<int64_t>(windowFrames);
        clear();
    }

    void clear() {
        pieces.clear();
        frames = 0;
    }

    void add(const Sums<count>& piece) {
        pieces.push_back(piece);
        frames += piece.frames;
        while (frames - pieces.front().frames >= length) {
            frames -= pieces.front().frames;
            pieces.pop_front();
        }
    }

    // Added up anew each time, so rounding cannot pile up.
    Sums<count> total() const {
        Sums<count> out;
        out.frames = frames;
        for (const auto& piece : pieces)
            for (size_t i = 0; i < count; ++i) out.values[i] += piece.values[i];
        return out;
    }

private:
    std::deque<Sums<count>> pieces;
    int64_t length = 1;
    int64_t frames = 0;
};

}  // namespace react2ap
