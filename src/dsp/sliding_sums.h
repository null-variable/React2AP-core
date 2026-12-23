// Sums over a sliding window that moves from grid point to grid point, for the audio thread.
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <vector>

#include "engine/block.h"

namespace react2ap {

template <size_t count>
class SlidingSums {
public:
    using Values = std::array<double, count>;

    void prepare(double windowFrames) {
        pieces.resize(static_cast<size_t>(std::max(1L, std::lround(windowFrames / controlInterval))));
        reset();
    }

    void reset() {
        std::fill(pieces.begin(), pieces.end(), Values{});
        current = sum = sinceStart = {};
        position = 0;
    }

    // Calls add(sums, first, frames) for the stretches between grid points, and puts value() at each
    // grid point into args.heard.
    template <typename Add, typename Value>
    void listen(const ProcessArgs& args, const Add& add, const Value& value) {
        forEachSegment(args.phase, args.frames, [&](int segment, int first, int frames, int phase) {
            if (phase == 0) args.heard[segment] = value();
            add(current, first, frames);
            if (phase + frames == controlInterval) finishPiece();
        });
    }

    // Up to the last grid point. Rounding can leave a sum of squares slightly below 0.
    const Values& total() const { return sum; }
    double frames() const { return static_cast<double>(pieces.size()) * controlInterval; }

private:
    void finishPiece() {
        for (size_t i = 0; i < count; ++i) {
            sum[i] += current[i] - pieces[position][i];
            sinceStart[i] += current[i];
        }
        pieces[position] = current;
        current = {};
        if (++position < pieces.size()) return;
        // Added up anew in every round, so rounding cannot pile up.
        position = 0;
        sum = sinceStart;
        sinceStart = {};
    }

    std::vector<Values> pieces;
    Values current{}, sum{}, sinceStart{};
    size_t position = 0;
};

}  // namespace react2ap
