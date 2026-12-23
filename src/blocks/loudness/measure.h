// The parts of a loudness measurement as in ITU-R BS.1770-4 and EBU R 128.
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <vector>

#include "engine/stream.h"

namespace react2ap {

// Short enough that the momentary loudness of a 400 ms tone comes out right wherever the tone starts.
inline constexpr double stepSeconds = 0.01;
inline constexpr size_t momentarySteps = 40, shortTermSteps = 300;
inline constexpr size_t gateSteps = 10;  // The integrated loudness takes in a momentary value every 100 ms.

inline double toLufs(double power) {
    return power > 0 ? std::max<double>(silentDecibels, -0.691 + 10 * std::log10(power)) : silentDecibels;
}

// The two filters of the K weighting. The standard only lists coefficients for 48 kHz. These are the
// analog filters behind them, so that other sample rates get the same response.
class KWeighting {
public:
    explicit KWeighting(double sampleRate) {
        const double k = warp(1681.974450955533, sampleRate);
        const double q = 0.7071752369554196;
        const double high = std::pow(10, 3.999843853973347 / 20), band = std::pow(high, 0.4996667741545416);
        const double a0 = 1 + k / q + k * k;
        shelf = {(high + band * k / q + k * k) / a0, 2 * (k * k - high) / a0, (high - band * k / q + k * k) / a0,
                 2 * (k * k - 1) / a0, (1 - k / q + k * k) / a0};

        const auto divisor = [](double g) { return 1 + g / highpassQ + g * g; };
        const double g = warp(highpassFrequency, sampleRate), d = divisor(g);
        // The standard leaves out the division at 48 kHz, so its high-pass is slightly louder than 1.
        const double gain = divisor(warp(highpassFrequency, 48000)) / d;
        highpass = {gain, -2 * gain, gain, 2 * (g * g - 1) / d, (1 - g / highpassQ + g * g) / d};
    }

    void reset() { shelf.z1 = shelf.z2 = highpass.z1 = highpass.z2 = 0; }
    double next(double sample) { return highpass.next(shelf.next(sample)); }

private:
    static constexpr double highpassFrequency = 38.13547087602444, highpassQ = 0.5003270373238773;

    static double warp(double frequency, double sampleRate) { return std::tan(std::numbers::pi * frequency / sampleRate); }

    struct Section {
        double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0;
        double z1 = 0, z2 = 0;

        double next(double x) {
            const double y = b0 * x + z1;
            z1 = b1 * x - a1 * y + z2;
            z2 = b2 * x - a2 * y;
            return y;
        }
    };

    Section shelf, highpass;
};

// The loudness of everything so far, without the quiet parts.
class IntegratedLoudness {
public:
    void prepare() {
        powers.reserve(maxPowers);
        clear();
    }

    void clear() {
        powers.clear();
        bins.fill({});
        usesBins = false;
        sum = 0;
        count = 0;
    }

    void add(double power) {
        if (toLufs(power) <= quietest) return;
        sum += power;
        ++count;
        if (!usesBins && powers.size() == maxPowers) {
            usesBins = true;
            for (const double old : powers) addToBin(old);
            powers.clear();
        }
        if (usesBins) addToBin(power);
        else powers.push_back(power);
    }

    double value() const {
        if (count == 0) return silentDecibels;
        const double gate = sum / static_cast<double>(count) / 10;  // 10 LU below the average.
        double loud = 0;
        int64_t loudCount = 0;
        for (const double power : powers)
            if (power > gate) {
                loud += power;
                ++loudCount;
            }
        for (const auto& bin : bins)
            if (bin.count > 0 && bin.sum / static_cast<double>(bin.count) > gate) {
                loud += bin.sum;
                loudCount += bin.count;
            }
        return toLufs(loud / static_cast<double>(loudCount));
    }

private:
    static constexpr double quietest = -70;     // In LUFS.
    static constexpr size_t maxPowers = 72000;  // Two hours.
    static constexpr size_t binCount = 1000;    // 0.1 LU each, up to 30 LUFS.

    struct Bin {
        double sum = 0;
        int64_t count = 0;
    };

    void addToBin(double power) {
        const double index = std::clamp((toLufs(power) - quietest) * 10, 0.0, static_cast<double>(binCount - 1));
        auto& bin = bins[static_cast<size_t>(index)];
        bin.sum += power;
        ++bin.count;
    }

    std::vector<double> powers;
    std::array<Bin, binCount> bins{};  // Take over once `powers` is full.
    bool usesBins = false;
    double sum = 0;
    int64_t count = 0;
};

}  // namespace react2ap
