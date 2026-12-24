// Pitch-synchronous overlap-add for a single voice or instrument.
#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <vector>

#include "dsp/pitch_detector.h"
#include "dsp/shifter.h"

namespace react2ap {

// The planner of a MonoShifter that moves by what the settings say.
struct FixedShift {
    using Control = Shift;
    void reset() {}
    Shift plan(const Shift& shift, double /*period*/, double /*elapsed*/) { return shift; }
};

// Cuts the input into grains around marks one period apart and lays them out at the distance of the new
// pitch. How fast a grain is read moves the formants. Without a pitch the grains give the input unchanged.
// The planner decides the shift of each grain with a pitch. Times count input samples since the reset.
template <typename Planner>
class MonoShifter final : public Shifter<typename Planner::Control> {
public:
    using Control = typename Planner::Control;

    // Allocates.
    MonoShifter(double sampleRate, const PitchRange& range, const Planner& newPlanner = {}) : planner(newPlanner) {
        detector.prepare(sampleRate, range);
        const double longest = sampleRate / range.lowest;
        latency = static_cast<int>(std::lround(2 * longest));
        restingPeriod = std::round(longest / 2);
        reach = static_cast<int64_t>(std::ceil(12 * longest)) + latency;
        const size_t size = std::bit_ceil(static_cast<size_t>(reach) + 64);
        mask = static_cast<int64_t>(size) - 1;
        for (auto& channel : input) channel.resize(size);
        controls.resize(size);
        reset(Control{});
    }

    int latencySamples() const override { return latency; }
    int64_t restSamples() const override { return reach; }

    void reset(const Control& control) override {
        detector.reset();
        planner.reset();
        for (auto& channel : input) std::fill(channel.begin(), channel.end(), 0.0f);
        std::fill(controls.begin(), controls.end(), control);
        now = 0;
        grainCount = 0;
        voiced = wasVoiced = false;
        period = restingPeriod;
        nextStart = -latency;
        nextLeft = restingPeriod;
        nextMark = nextStart + nextLeft;
        lastSource = lastMark = nextMark;
    }

    void process(const std::array<float*, 2>& sound, const Control* wanted, int count) override {
        for (int i = 0; i < count; ++i, ++now) {
            const auto at = static_cast<size_t>(now & mask);
            for (size_t c = 0; c < 2; ++c) input[c][at] = sound[c][i];
            controls[at] = wanted[i];
            if (detector.push(0.5f * (sound[0][i] + sound[1][i]))) {
                const auto& found = detector.result();
                voiced = found.period > 0 && found.confidence >= leastConfidence;
                if (voiced) period = found.period;
            }

            const int64_t time = now - latency;
            while (nextStart <= static_cast<double>(time)) startGrain(time);
            std::array<float, 2> sum{};
            for (size_t g = 0; g < grainCount;) {
                if (play(grains[g], time, sum)) ++g;
                else grains[g] = grains[--grainCount];
            }
            for (size_t c = 0; c < 2; ++c) sound[c][i] = sum[c];
        }
    }

private:
    static constexpr double leastConfidence = 0.8;
    static constexpr size_t maxGrains = 32;

    struct Grain {
        double mark = 0;         // Where its middle is played.
        double offset = 0;       // From there to where its middle is read.
        double rate = 1;
        double left = 1, right = 1;  // The lengths of both halves of the window.
        float gain = 1;
    };

    void startGrain(int64_t time) {
        const double mark = nextMark;
        // Late only when the period has just become much longer.
        const double untilMark = mark - static_cast<double>(time);
        const double left = untilMark < nextLeft - 1 ? untilMark : nextLeft;

        double ratio = 1, rate = 1, length = restingPeriod;
        double source = mark;
        if (voiced) {
            const Control& control = controls[static_cast<size_t>(std::min(std::llround(mark), static_cast<long long>(now)) & mask)];
            const Shift shift = planner.plan(control, period, mark - lastMark);
            const bool movesFormants = shift.formant != shift.pitch;
            ratio = shiftRatio(shift.pitch);
            rate = movesFormants ? shiftRatio(shift.formant) : ratio;
            length = period;
            // The window must not reach past the newest sample, nor the interpolation.
            const double ahead = rate < 1 ? left * (1 - rate) : length / rate * (rate - 1);
            const double latest = mark + latency - 3 - ahead;
            source = lastSource + std::round((std::min(mark, latest) - lastSource) / length) * length;
            if (movesFormants) source += (wasVoiced ? 0.1 : 1.0) * distanceToPulse(source, length);
            while (source > latest) source -= length;
        } else {
            planner.reset();
        }
        const double right = length / rate, distance = length / ratio;
        if (grainCount < maxGrains)
            grains[grainCount++] = {mark, source - mark, rate, left, right, static_cast<float>(std::sqrt(distance / right))};
        wasVoiced = voiced;
        lastSource = source;
        lastMark = mark;
        nextMark = mark + distance;
        nextLeft = right;
        nextStart = nextMark - right;
    }

    // Grains keep the formants best with the pulse of the voice in their middle. The energy over one period
    // tells where it is. 0 when the energy is spread evenly, as in a sine.
    double distanceToPulse(double middle, double length) const {
        const auto count = static_cast<int>(std::lround(length));
        while (middle + length / 2 + 1 > static_cast<double>(now)) middle -= length;
        const auto first = static_cast<int64_t>(std::llround(middle)) - count / 2;
        const double turn = 2 * std::numbers::pi / length;
        const double turnCosine = std::cos(turn), turnSine = std::sin(turn);
        const double start = turn * (static_cast<double>(first) - middle);
        double cosine = std::cos(start), sine = std::sin(start);
        double re = 0, im = 0, total = 0;
        for (int i = 0; i < count; ++i) {
            const auto at = static_cast<size_t>((first + i) & mask);
            const auto a = static_cast<double>(input[0][at]), b = static_cast<double>(input[1][at]);
            const double energy = a * a + b * b;
            re += energy * cosine;
            im += energy * sine;
            total += energy;
            const double next = cosine * turnCosine - sine * turnSine;
            sine = sine * turnCosine + cosine * turnSine;
            cosine = next;
        }
        if (re * re + im * im <= 0.01 * total * total) return 0;
        return std::atan2(im, re) / turn;
    }

    // False once the grain is over.
    bool play(const Grain& grain, int64_t time, std::array<float, 2>& sum) const {
        const double from = static_cast<double>(time) - grain.mark;
        if (from >= grain.right) return false;
        const double part = from / (from < 0 ? grain.left : grain.right);
        if (part <= -1) return true;
        const float gain = grain.gain * static_cast<float>(0.5 + 0.5 * std::cos(std::numbers::pi * part));
        const double offset = grain.offset + from * (grain.rate - 1);
        const double whole = std::floor(offset);
        const auto t = static_cast<float>(offset - whole);
        const int64_t at = time + static_cast<int64_t>(whole);
        for (size_t c = 0; c < 2; ++c) sum[c] += gain * read(input[c], at, t);
        return true;
    }

    // Third-order Hermite interpolation.
    float read(const std::vector<float>& from, int64_t at, float t) const {
        const auto sample = [&](int64_t index) { return from[static_cast<size_t>(index & mask)]; };
        const float b = sample(at);
        if (t == 0) return b;
        const float a = sample(at - 1), c = sample(at + 1), d = sample(at + 2);
        const float c1 = 0.5f * (c - a);
        const float c2 = a - 2.5f * b + 2 * c - 0.5f * d;
        const float c3 = 0.5f * (d - a) + 1.5f * (b - c);
        return ((c3 * t + c2) * t + c1) * t + b;
    }

    PitchDetector detector;
    Planner planner;
    int latency = 0;
    int64_t reach = 0;  // No grain reads further back than this.
    int64_t mask = 0;
    double restingPeriod = 1;  // The length of the grains without a pitch.
    std::array<std::vector<float>, 2> input;  // Rings, like the next.
    std::vector<Control> controls;
    std::array<Grain, maxGrains> grains;
    size_t grainCount = 0;

    int64_t now = 0;
    bool voiced = false, wasVoiced = false;  // At the newest sample and at the last grain.
    double period = 1;
    double nextStart = 0, nextMark = 0, nextLeft = 1;
    double lastMark = 0;
    double lastSource = 0;  // The middle of the last grain in the input.
};

}  // namespace react2ap
