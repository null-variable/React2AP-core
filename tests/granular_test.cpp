#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

#include "doctest/doctest.h"
#include "rendering.h"

using namespace react2ap;
using namespace react2ap::test;

namespace {

// One grain after the other, without anything random.
const std::string single = R"("size":{"const":500},"density":{"const":2},"positionJitter":{"const":0},"spread":{"const":0})";

float peakBetween(const Stereo& audio, size_t from, size_t to) {
    float peak = 0;
    for (const auto& channel : audio)
        for (size_t i = from; i < to; ++i) peak = std::max(peak, std::fabs(channel[i]));
    return peak;
}

// Sound for `sound` samples, then silence.
Stereo burstOf(int length, int sound) {
    auto audio = constant(length, 0, 0);
    const auto start = noise(sound);
    for (size_t c = 0; c < 2; ++c) std::copy(start[c].begin(), start[c].end(), audio[c].begin());
    return audio;
}

}  // namespace

TEST_CASE("grains shift the pitch") {
    const auto out = render(chain("granular", single + R"(,"pitch":{"const":12})"), sine(18000, 0.01, 0.5));
    CHECK(amplitudeAt(out[0], 0.02) > 0.15);
    CHECK(amplitudeAt(out[0], 0.01) < 0.01);
}

// Reading ahead of the input would give the empty part of the buffer, and so a jump.
TEST_CASE("grains never overtake the input") {
    auto ramp = constant(96000, 0, 0);
    for (auto& channel : ramp)
        for (size_t i = 0; i < channel.size(); ++i) channel[i] = static_cast<float>(i) / 96000;
    for (const char* pitch : {"-24", "0", "7", "24"})
        for (const char* reverse : {"0", "100"}) {
            CAPTURE(pitch);
            CAPTURE(reverse);
            const auto out = render(chain("granular", single + R"(,"pitch":{"const":)" + pitch + R"(},"reverse":{"const":)" + reverse + "}"), ramp);
            CHECK(peakBetween(out, 0, 96000) > 0.1f);
            CHECK(largestStep(out[0]) < 1e-3f);
        }
}

TEST_CASE("a grain keeps the settings it started with") {
    const auto d = chain("granular", single + R"(,"pitch":{"param":"shift"})", floatParam("shift", "semitones", "-24", "0"));
    const auto input = sine(48000, 0.01, 0.5);
    const auto still = render(d, input), moved = render(d, input, 512, {{5000, "shift", -12}});
    const auto difference = [&](size_t from, size_t to) {
        float largest = 0;
        for (size_t i = from; i < to; ++i) largest = std::max(largest, std::fabs(still[0][i] - moved[0][i]));
        return largest;
    };
    CHECK(difference(0, 24000) == 0);
    CHECK(difference(24000, 48000) > 0.1f);
}

TEST_CASE("no more than 64 grains play at once") {
    const auto out = render(chain("granular", R"("size":{"const":500},"density":{"const":200},"positionJitter":{"const":0},)"
                                              R"("spread":{"const":0},"shape":{"const":"flat"})"),
                            constant(48000, 1, 1));
    // 100 would overlap, so each has a tenth of the level.
    CHECK(std::fabs(peakBetween(out, 0, 48000) - 6.4f) < 1e-3f);
}

TEST_CASE("the seed decides the order of the grains") {
    const auto settings = [](const std::string& seed) {
        return chain("granular", R"("pitchJitter":{"const":12},"timingJitter":{"const":100},"reverse":{"const":50},"seed":{"const":)" + seed + "}");
    };
    const auto input = noise(24000);
    const auto engine = makeEngine(settings("7"));
    engine->activate(48000, 512);
    const auto first = run(*engine, input, 512);
    engine->reset();
    CHECK(largestDifference(run(*engine, input, 512), first) == 0);
    CHECK(largestDifference(render(settings("8"), input), first) > 0.01f);
}

TEST_CASE("frozen grains go on without the input, however far apart they are") {
    const auto d = chain("granular", R"("size":{"const":5},"density":{"const":0.5},"freeze":{"param":"hold"})", boolParam("hold", true));
    const int length = 48000 * 9;
    const std::vector<Event> events{{24000, "hold", 1}};
    const auto out = render(d, burstOf(length, 24000), 512, events);
    for (const size_t second : {2u, 4u, 6u, 8u}) {
        CAPTURE(second);
        CHECK(peakBetween(out, second * 48000 - 100, second * 48000 + 400) > 0.01f);
    }
    CHECK(largestStep(render(chain("granular", single + R"(,"freeze":{"param":"hold"})", boolParam("hold", true)),
                             sine(96000, 0.001, 0.5), 512, {{30000, "hold", 1}, {60000, "hold", 0}})[0]) < 0.01f);

    // What arrives after the freeze is not heard.
    auto louder = burstOf(length, 24000);
    for (auto& channel : louder) std::fill(channel.begin() + 26000, channel.end(), 0.5f);
    CHECK(largestDifference(render(d, louder, 512, events), out) == 0);
}

TEST_CASE("pauses and freezes of the grains do not depend on the buffer size") {
    const auto d = chain("granular", R"("timingJitter":{"const":50},"pitchJitter":{"const":5},"reverse":{"const":50},"freeze":{"param":"hold"})",
                         boolParam("hold", true));
    auto input = constant(200000, 0, 0);
    const auto sound = noise(4800);
    for (size_t c = 0; c < 2; ++c)
        for (const int start : {311, 80011, 150001}) std::copy(sound[c].begin(), sound[c].end(), input[c].begin() + start);
    const std::vector<Event> events{{83000, "hold", 1}, {120007, "hold", 0}};
    const auto expected = render(d, input, 512, events);
    CHECK(peakBetween(expected, 110000, 120000) > 0.01f);
    CHECK(peakBetween(expected, 140000, 150000) == 0);
    for (const int size : {1, 37, 4096}) {
        CAPTURE(size);
        CHECK(largestDifference(render(d, input, size, events), expected) <= 1e-5f);
    }
}
