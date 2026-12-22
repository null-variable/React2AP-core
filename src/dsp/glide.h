// Settings that move between two grid points.
#pragma once

#include <array>
#include <cmath>
#include <cstddef>

#include "engine/block.h"

namespace react2ap {

// A setting between two grid points.
struct Glide {
    float start = 0, change = 0;

    Glide(double from, double to) : start(static_cast<float>(from)), change(static_cast<float>(to) - start) {}
    Glide(const Setting& setting, int segment) : Glide(setting.segmentStart(segment), setting.segmentEnd(segment)) {}

    // `at` counts samples from the first grid point.
    float operator()(int at) const {
        return start + change * (static_cast<float>(at) / static_cast<float>(controlInterval));
    }
};

// Turns a setting in dB into a linear gain, and only calculates when the setting changes.
class GainGlide {
public:
    Glide glide(const Setting& decibels, int segment) {
        return {gain(0, decibels.segmentStart(segment)), gain(1, decibels.segmentEnd(segment))};
    }

private:
    struct Entry {
        double decibels = 0, gain = 1;
    };

    double gain(size_t index, double decibels) {
        auto& entry = cached[index];
        if (entry.decibels != decibels) entry = {decibels, std::pow(10.0, decibels / 20)};
        return entry.gain;
    }

    std::array<Entry, 2> cached;  // For both ends of a segment.
};

}  // namespace react2ap
