#include <algorithm>
#include <cmath>
#include <complex>
#include <numbers>
#include <string>
#include <vector>

#include "doctest/doctest.h"
#include "rendering.h"

using namespace react2ap;
using namespace react2ap::test;

namespace {

constexpr double rate = 48000;

std::string number(double value) { return std::to_string(value); }

// The windowed amplitude and phase at `frequency` over 19200 samples.
std::complex<double> partAt(const Channel& channel, double frequency, size_t from) {
    constexpr size_t length = 19200;
    std::complex<double> sum = 0;
    for (size_t i = 0; i < length; ++i) {
        const double window = 0.5 - 0.5 * std::cos(2 * std::numbers::pi * static_cast<double>(i) / length);
        sum += window * static_cast<double>(channel[from + i]) * std::polar(1.0, -2 * std::numbers::pi * frequency / rate * static_cast<double>(from + i));
    }
    return sum * (4.0 / length);
}

// How far the strongest sound near `frequency` lies from it, from how its phase moves within 240 samples.
double centsOff(const Channel& channel, double frequency) {
    const size_t from = channel.size() - 19200 - 240;
    const double turn = std::arg(partAt(channel, frequency, from + 240) / partAt(channel, frequency, from));
    return 1200 * std::log2(1 + turn / (2 * std::numbers::pi * 240) * rate / frequency);
}

Stereo saw(int length, double frequency) {
    auto out = constant(length, 0, 0);
    const int harmonics = std::min(30, static_cast<int>(rate / 2 / frequency));
    for (size_t i = 0; i < out[0].size(); ++i) {
        double sum = 0;
        for (int n = 1; n <= harmonics; ++n) sum += std::sin(2 * std::numbers::pi * n * frequency / rate * static_cast<double>(i)) / n;
        out[0][i] = out[1][i] = static_cast<float>(0.3 * sum);
    }
    return out;
}

// Pulses at 100 Hz through one resonance, like a vowel with a single formant.
Stereo vowel(int length, double formant) {
    auto out = constant(length, 0, 0);
    const double radius = std::exp(-std::numbers::pi * 150 / rate);
    const double a = 2 * radius * std::cos(2 * std::numbers::pi * formant / rate), b = -radius * radius;
    double last = 0, before = 0;
    for (size_t i = 0; i < out[0].size(); ++i) {
        const double value = (i % 480 == 0 ? 0.3 : 0.0) + a * last + b * before;
        before = last;
        last = value;
        out[0][i] = out[1][i] = static_cast<float>(value);
    }
    return out;
}

// The top of the parabola through the levels of the strongest harmonic of 100 Hz and its neighbours.
double formantOf(const Channel& channel) {
    std::vector<double> levels;
    for (int n = 1; n <= 40; ++n) levels.push_back(std::log(std::abs(partAt(channel, 100.0 * n, channel.size() - 19200)) + 1e-9));
    const auto top = std::max_element(levels.begin() + 1, levels.end() - 1);
    const double before = top[-1], here = top[0], after = top[1];
    return 100 * (static_cast<double>(top - levels.begin()) + 1 + 0.5 * (before - after) / (before - 2 * here + after));
}

std::string shiftBy(double semitones, const std::string& mode, const std::string& range = "mid", bool preserves = false) {
    return R"("semitones":{"const":)" + number(semitones) + R"(},"mode":{"const":")" + mode + R"("},"range":{"const":")" + range +
           R"("},"preserveFormants":{"const":)" + (preserves ? "true}" : "false}");
}

}  // namespace

TEST_CASE("the mono pitch shift is within 5 cents over its range") {
    struct Case { std::string range; std::vector<double> frequencies; };
    const std::vector<Case> cases{{"low", {41.2, 110, 390}}, {"mid", {82.41, 220, 700}}, {"high", {150, 440, 1500}}};
    for (const auto& [range, frequencies] : cases)
        for (const double frequency : frequencies)
            for (const double semitones : {-12.0, -5.0, 0.3, 7.0, 12.0})
                for (const bool sawtooth : {false, true})
                    for (const bool preserves : {false, true}) {
                        CAPTURE(frequency);
                        CAPTURE(semitones);
                        CAPTURE(sawtooth);
                        CAPTURE(preserves);
                        const auto input = sawtooth ? saw(48000, frequency) : sine(48000, frequency / rate, 0.5);
                        const auto out = render(chain("pitchShift", shiftBy(semitones, "mono", range, preserves)), input);
                        const double wanted = frequency * std::exp2(semitones / 12);
                        // A sine has nothing at the new pitch to keep when its formants stay.
                        if (!sawtooth && preserves) continue;
                        CHECK(std::abs(partAt(out[0], wanted, 28000)) > 0.05);
                        CHECK(std::fabs(centsOff(out[0], wanted)) < 5);
                    }
}

TEST_CASE("the poly pitch shift is within 10 cents from 220 Hz up") {
    for (const double frequency : {220.0, 440.0, 1000.0})
        for (const double semitones : {-12.0, -5.0, 7.0, 12.0}) {
            CAPTURE(frequency);
            CAPTURE(semitones);
            const auto out = render(chain("pitchShift", shiftBy(semitones, "poly")), sine(96000, frequency / rate, 0.5));
            const double wanted = frequency * std::exp2(semitones / 12);
            CHECK(std::abs(partAt(out[0], wanted, 70000)) > 0.25);
            CHECK(std::fabs(centsOff(out[0], wanted)) < 10);
        }
}

TEST_CASE("the instant pitch shift is within 1 cent and has no latency") {
    // Whole periods in the window, so that both taps play the same phase.
    for (const double frequency : {250.0, 500.0, 1000.0})
        for (const double semitones : {-12.0, 7.0, 12.0}) {
            CAPTURE(frequency);
            CAPTURE(semitones);
            const auto d = chain("pitchShift", shiftBy(semitones, "instant"));
            CHECK(makeEngine(d)->latencySamples() == 0);
            const auto out = render(d, sine(48000, frequency / rate, 0.5));
            CHECK(std::fabs(centsOff(out[0], frequency * std::exp2(semitones / 12))) < 1);
        }
}

TEST_CASE("the mono pitch shift passes sound without a pitch unchanged") {
    const auto input = noise(48000);
    const auto d = chain("pitchShift", shiftBy(7, "mono"));
    const auto engine = makeEngine(d);
    engine->activate(48000, 512);
    const int latency = engine->latencySamples();
    CHECK(latency == 1371);
    CHECK(largestDifference(run(*engine, input, 512), delayed(input, latency), 4800) <= 1e-5f);
}

TEST_CASE("formants move while the pitch stays, and stay while the pitch moves") {
    const double formant = 1000;
    const auto input = vowel(96000, formant);
    REQUIRE(std::fabs(12 * std::log2(formantOf(input[0]) / formant)) < 0.5);
    for (const std::string mode : {"mono", "poly"})
        for (const double semitones : {-5.0, 5.0}) {
            CAPTURE(mode);
            CAPTURE(semitones);
            const auto out = render(chain("formantShift", R"("semitones":{"const":)" + number(semitones) + R"(},"mode":{"const":")" + mode + "\"}"), input);
            CHECK(std::fabs(centsOff(out[0], 1000)) < 5);  // The tenth harmonic.
            CHECK(std::fabs(12 * std::log2(formantOf(out[0]) / formant) - semitones) < 1);
        }
    for (const std::string mode : {"mono", "poly"}) {
        CAPTURE(mode);
        const auto out = render(chain("pitchShift", shiftBy(12, mode, "mid", true)), input);
        // Only every second harmonic of 100 Hz is left.
        double best = 0, at = 0;
        for (int n = 1; n <= 20; ++n) {
            const double level = std::abs(partAt(out[0], 200.0 * n, out[0].size() - 19200));
            if (level > best) best = level, at = 200.0 * n;
        }
        CHECK(at == 1000);
    }
}

TEST_CASE("pauses of the pitch shift do not depend on the buffer size") {
    auto input = constant(150000, 0, 0);
    const auto sound = saw(9600, 220);
    for (size_t c = 0; c < 2; ++c)
        for (const int start : {311, 30011, 120001}) std::copy(sound[c].begin(), sound[c].end(), input[c].begin() + start);
    const std::vector<Event> events{{3000, "shift", 7}, {31000, "shift", -5}, {60000, "shift", 3}, {123000, "shift", 12}};
    for (const std::string mode : {"poly", "mono", "instant"}) {
        CAPTURE(mode);
        const auto d = chain("pitchShift", R"("semitones":{"param":"shift"},"mode":{"const":")" + mode + "\"}", floatParam("shift", "semitones", "-24", "24"));
        const auto expected = render(d, input, 512, events);
        CHECK(largestDifference(expected, constant(150000, 0, 0)) > 0.1f);
        for (const int size : {1, 37, 4096}) {
            CAPTURE(size);
            CHECK(largestDifference(render(d, input, size, events), expected) <= 1e-5f);
        }
    }
}
