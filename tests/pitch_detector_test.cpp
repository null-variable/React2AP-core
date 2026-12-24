#include <cmath>
#include <numbers>

#include "doctest/doctest.h"
#include "dsp/pitch_detector.h"

using namespace react2ap;

namespace {

// A saw without aliasing, or only its first harmonic.
double waveAt(double turns, int harmonics) {
    double sum = 0;
    for (int n = 1; n <= harmonics; ++n) sum += std::sin(2 * std::numbers::pi * n * turns) / n;
    return 0.4 * sum;
}

}  // namespace

TEST_CASE("the pitch detector finds sines and saws within 3 cents") {
    for (const double sampleRate : {44100.0, 48000.0, 96000.0})
        for (const auto& range : pitchRanges) {
            PitchDetector detector;
            detector.prepare(sampleRate, range);
            const int steps = 24;
            for (int step = 0; step <= steps; ++step)
                for (const bool saw : {false, true}) {
                    const double frequency = range.lowest * std::pow(range.highest / range.lowest, static_cast<double>(step) / steps);
                    CAPTURE(sampleRate);
                    CAPTURE(frequency);
                    CAPTURE(saw);
                    const int harmonics = saw ? std::min(40, static_cast<int>(sampleRate / 2 / frequency)) : 1;
                    detector.reset();
                    const int length = static_cast<int>(sampleRate * 0.1);
                    double largest = 0;
                    int results = 0;
                    for (int i = 0; i < length; ++i) {
                        if (!detector.push(static_cast<float>(waveAt(i * frequency / sampleRate, harmonics)))) continue;
                        if (i < length * 3 / 4) continue;  // The history is not full of sound yet.
                        ++results;
                        const auto& found = detector.result();
                        REQUIRE(found.period > 0);
                        CHECK(found.confidence > 0.9);
                        largest = std::max(largest, std::fabs(1200 * std::log2(sampleRate / found.period / frequency)));
                    }
                    CHECK(results > 0);
                    CHECK(largest < 3);
                }
        }
}

TEST_CASE("the pitch detector finds nothing in silence, a constant level and noise") {
    PitchDetector detector;
    detector.prepare(48000, pitchRanges[1]);
    uint32_t state = 1;
    for (const int kind : {0, 1, 2}) {
        CAPTURE(kind);
        detector.reset();
        double highest = 0;
        for (int i = 0; i < 48000; ++i) {
            state = state * 1664525u + 1013904223u;
            const float noise = static_cast<float>(static_cast<int32_t>(state)) / 4294967296.0f;
            // The step at the start of the constant level has to leave the history first.
            if (detector.push(kind == 0 ? 0.0f : kind == 1 ? 0.5f : noise) && i > 4800)
                highest = std::max(highest, detector.result().confidence);
        }
        CHECK(highest < (kind == 2 ? 0.8 : 1e-9));
    }
}
