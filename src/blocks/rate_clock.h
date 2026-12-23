// Counts the periods of a modulation source that runs at a rate.
#pragma once

#include <algorithm>

#include "engine/block.h"

namespace react2ap {

class RateClock {
public:
    // Without `syncSetting` the clock always runs freely.
    explicit RateClock(const Setting& rateSetting, const Setting* syncSetting = nullptr)
        : rate(rateSetting), sync(syncSetting) {}

    void reset() { position = 0; }

    // The periods since the start, or since the start of the song while the clock follows it.
    // Below 0 before the song starts.
    double advance(const ModPoint& point) {
        if (point.beat && rate.quarterNotes > 0 && sync && sync->value() != 0) {
            position = *point.beat / rate.quarterNotes;
        } else {
            const double hertz = rate.segmentStart(std::max(point.index - 1, 0));
            position += static_cast<double>(point.steps) * point.interval * hertz;
        }
        return position;
    }

private:
    const Setting& rate;
    const Setting* sync;
    double position = 0;
};

}  // namespace react2ap
