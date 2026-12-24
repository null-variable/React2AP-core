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

// The amplitude and phase of a sine at `turns` over the 4800 samples from `from`.
std::complex<double> toneAt(const Channel& channel, double turns, size_t from) {
    std::complex<double> sum = 0;
    for (size_t i = from; i < from + 4800; ++i)
        sum += static_cast<double>(channel[i]) * std::polar(1.0, -2 * std::numbers::pi * turns * static_cast<double>(i));
    return sum / 2400.0;
}

Stereo mixed(Stereo a, const Stereo& b) {
    for (size_t c = 0; c < 2; ++c)
        for (size_t i = 0; i < a[c].size(); ++i) a[c][i] += b[c][i];
    return a;
}

double decibels(double ratio) { return 20 * std::log10(ratio); }

}  // namespace

TEST_CASE("the spectral block returns its input while everything is off") {
    const auto input = noise(60000);
    for (const double sampleRate : {48000.0, 96000.0, 192000.0})
        for (const int size : {1024, 2048, 4096, 8192}) {
            CAPTURE(sampleRate);
            CAPTURE(size);
            const auto engine = makeEngine(chain("spectral", R"("fftSize":{"const":")" + std::to_string(size) + "\"}"));
            engine->activate(sampleRate, 512);
            const int latency = size * static_cast<int>(sampleRate / 48000);
            CHECK(engine->latencySamples() == latency);
            CHECK(largestDifference(run(*engine, input, 512), delayed(input, latency)) <= 5e-6f);  // -100 dB below the peak.
        }
}

TEST_CASE("the threshold turns down quiet bins only") {
    const auto input = mixed(sine(48000, 1000.0 / 48000, 0.5), sine(48000, 5000.0 / 48000, 0.001));
    const auto out = render(chain("spectral", R"("threshold":{"const":-30},"reduction":{"const":40})"), input);
    CHECK(std::fabs(decibels(amplitudeAt(out[0], 1000.0 / 48000) / 0.5)) < 0.1);
    CHECK(std::fabs(decibels(amplitudeAt(out[0], 5000.0 / 48000) / 0.001) + 40) < 0.5);
}

TEST_CASE("the blur lets a sound fade with its time constant") {
    auto input = sine(144000, 1000.0 / 48000, 0.5);
    for (auto& channel : input) std::fill(channel.begin() + 72000, channel.end(), 0.0f);
    const auto out = render(chain("spectral", R"("blur":{"const":500})"), input);
    const double early = std::abs(toneAt(out[0], 1000.0 / 48000, 84000)), late = std::abs(toneAt(out[0], 1000.0 / 48000, 108000));
    CHECK(early > 0.2);
    CHECK(std::fabs(decibels(late / early) - decibels(std::exp(-1))) < 0.5);
}

TEST_CASE("a frozen sine keeps its pitch, level and stereo phase") {
    for (const double frequency : {440.0, 1000.0, 5012.3}) {
        CAPTURE(frequency);
        const double turns = frequency / 48000;
        const int length = 48000 * 12;
        auto input = sine(length, turns, 0.5);
        input[1] = sine(length, turns, 0.5, 0.25)[1];
        for (auto& channel : input) std::fill(channel.begin() + 60000, channel.end(), 0.0f);
        const auto out = render(chain("spectral", R"("freeze":{"param":"hold"})", boolParam("hold", true)), input, 512, {{48000, "hold", 1}});

        for (size_t from = 72000; from + 4800 <= out[0].size(); from += 24000) {
            CAPTURE(from);
            const auto left = toneAt(out[0], turns, from), right = toneAt(out[1], turns, from);
            CHECK(std::fabs(decibels(std::abs(left) / 0.5)) < 0.5);
            CHECK(std::fabs(std::arg(right / left) - std::numbers::pi / 2) < 0.01);
        }
        const size_t end = out[0].size() - 9600;
        const double drift = std::arg(toneAt(out[0], turns, end + 4800) / toneAt(out[0], turns, end)) / (2 * std::numbers::pi * 4800);
        CHECK(std::fabs(1200 * std::log2(1 + drift / turns)) < 1);
    }
}

TEST_CASE("letting go of a frozen spectrum returns to the input") {
    const auto input = noise(96000);
    const auto out = render(chain("spectral", R"("freeze":{"param":"hold"})", boolParam("hold", true)), input, 512,
                            {{20000, "hold", 1}, {50000, "hold", 0}});
    const auto wanted = delayed(input, 2048);
    CHECK(largestDifference(out, wanted, 40000) > 0.1f);
    CHECK(largestDifference(out, wanted, 62000) <= 5e-6f);
}

TEST_CASE("pauses, freezes and moving settings of the spectral block do not depend on the buffer size") {
    const auto d = chain("spectral", R"("threshold":{"param":"level"},"blur":{"param":"smear"},"freeze":{"param":"hold"})",
                         boolParam("hold", true) + "," + floatParam("level", "dB", "-120", "-20") + "," + floatParam("smear", "ms", "0", "40"));
    auto input = constant(260000, 0, 0);
    const auto sound = noise(4800);
    for (size_t c = 0; c < 2; ++c)
        for (const int start : {311, 90011, 200001}) std::copy(sound[c].begin(), sound[c].end(), input[c].begin() + start);
    const std::vector<Event> events{{1003, "level", -60}, {2500, "smear", 10},   {60000, "level", -40}, {89990, "smear", 30},
                                    {93000, "hold", 1},   {130007, "hold", 0}, {200900, "level", -120}};
    const auto expected = render(d, input, 512, events);
    CHECK(std::fabs(expected[0][91000]) + std::fabs(expected[0][95000]) > 0);
    CHECK(largestDifference({Channel(expected[0].begin() + 120000, expected[0].begin() + 130000), Channel(expected[1].begin() + 120000, expected[1].begin() + 130000)},
                            constant(10000, 0, 0)) > 0.01f);
    for (const int size : {1, 37, 4096}) {
        CAPTURE(size);
        CHECK(largestDifference(render(d, input, size, events), expected) <= 1e-5f);
    }
}
