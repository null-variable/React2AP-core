// The effects with an LFO inside.
#include <algorithm>
#include <cmath>
#include <numbers>
#include <string>
#include <utility>
#include <vector>

#include "rendering.h"

using namespace react2ap;
using namespace react2ap::test;

namespace {

constexpr int rampLength = 192000;

// On a ramp the output of a delay shows the delay itself.
Stereo ramp() {
    auto out = constant(rampLength, 0, 0);
    for (auto& channel : out)
        for (size_t i = 0; i < channel.size(); ++i) channel[i] = static_cast<float>(i) / rampLength;
    return out;
}

double delayAt(const Channel& output, size_t i) {
    return static_cast<double>(i) - static_cast<double>(output[i]) * rampLength;
}

// The shortest and the longest delay in samples, once the line is full.
std::pair<double, double> delayRange(const Channel& output) {
    double least = 1e9, most = -1e9;
    for (size_t i = 9600; i < output.size(); ++i) {
        least = std::min(least, delayAt(output, i));
        most = std::max(most, delayAt(output, i));
    }
    return {least, most};
}

}  // namespace

TEST_CASE("tremolo moves the gain between 1 and 1 - depth") {
    const auto gains = [](const std::string& settings) {
        return render(chain("tremolo", R"("rate":{"const":5},)" + settings), constant(9600, 1, 1));
    };
    // One period lasts 9600 samples.
    const auto sine = gains(R"("depth":{"const":50})");
    CHECK(sine[0][0] == doctest::Approx(0.75));
    CHECK(sine[0][2400] == doctest::Approx(1));
    CHECK(sine[0][7200] == doctest::Approx(0.5));
    CHECK(sine[1][7200] == sine[0][7200]);

    const auto triangle = gains(R"("depth":{"const":100},"shape":{"const":"triangle"})");
    CHECK(triangle[0][1200] == doctest::Approx(0.75));
    CHECK(triangle[0][7200] == doctest::Approx(0).epsilon(1e-5));

    const auto square = gains(R"("depth":{"const":100},"shape":{"const":"square"})");
    CHECK(square[0][2400] == 1);
    CHECK(square[0][7200] == 0);

    const auto apart = gains(R"("depth":{"const":50},"spread":{"const":180})");
    CHECK(apart[0][2400] == doctest::Approx(1));
    CHECK(apart[1][2400] == doctest::Approx(0.5));
    CHECK(apart[1][7200] == doctest::Approx(1));
}

TEST_CASE("the LFO inside an effect follows the song position while the host plays") {
    const auto d = chain("tremolo", R"("rate":{"beats":"1/4"},"depth":{"const":100})");
    const auto playing = playFrom(d, 3.25);
    CHECK(playing[0][0] == doctest::Approx(1));
    CHECK(playing[0][6000] == doctest::Approx(0.5));  // A quarter of a beat later.
    CHECK(std::fabs(playFrom(d, 3.75)[0][0]) < 1e-5f);
    CHECK(std::fabs(playFrom(d, -0.25)[0][0]) < 1e-5f);  // Before the song starts.
    // While stopped it runs freely at the same speed, 2 Hz.
    const auto stopped = playFrom(d, std::nullopt);
    CHECK(stopped[0][0] == doctest::Approx(0.5));
    CHECK(stopped[0][6000] == doctest::Approx(1));
}

TEST_CASE("the LFO inside an effect starts with the first sound") {
    const auto input = noise(12000);
    for (const char* type : {"chorus", "flanger", "phaser", "tremolo", "vibrato", "rotary"}) {
        CAPTURE(type);
        const auto d = chain(type, "");
        CHECK(largestDifference(render(d, delayed(input, 1600)), delayed(render(d, input), 1600)) == 0);
    }
}

TEST_CASE("vibrato moves the pitch by its depth") {
    // The highest and the lowest pitch in cents. Longer steps than one sample even out the rounding.
    const auto pitches = [](const std::string& settings) {
        const auto out = render(chain("vibrato", settings), ramp());
        const size_t step = 96;
        double least = 1e9, most = -1e9;
        for (size_t i = 9600; i + step < out[0].size(); i += 16) {
            const double speed = static_cast<double>(out[0][i + step] - out[0][i]) * rampLength / step;
            least = std::min(least, 1200 * std::log2(speed));
            most = std::max(most, 1200 * std::log2(speed));
        }
        return std::pair{least, most};
    };
    const auto [low, high] = pitches("");
    CHECK(std::fabs(high - 20) < 1);
    CHECK(std::fabs(low + 20) < 1);
    CHECK(std::fabs(pitches(R"("depth":{"const":100})").second - 100) < 1);
    CHECK(std::fabs(pitches(R"("depth":{"const":200},"rate":{"const":2})").second - 200) < 1);
    CHECK(std::fabs(pitches(R"("depth":{"const":0})").second) < 1);
}

TEST_CASE("vibrato limits its delay at slow rates") {
    // 25 ms to each side of the centre, which lies 25.1 ms behind. One period lasts 96000 samples.
    const auto [least, most] = delayRange(render(chain("vibrato", R"("depth":{"const":200},"rate":{"const":0.5})"), ramp())[0]);
    CHECK(least == doctest::Approx(4.8).epsilon(0.02));
    CHECK(most == doctest::Approx(2404.8).epsilon(0.001));
}

TEST_CASE("chorus adds up its voices") {
    const auto still = [](const std::string& more) {
        return render(chain("chorus", R"("depth":{"const":0},"delay":{"const":10},)" + more), impulse(2000));
    };
    const auto one = still(R"("voices":{"const":1},"mix":{"const":100})");
    CHECK(one[0][0] == 0);
    CHECK(one[0][480] == doctest::Approx(1));
    CHECK(still(R"("voices":{"const":4},"mix":{"const":100})")[1][480] == doctest::Approx(2));
    const auto half = still(R"("voices":{"const":1},"mix":{"const":25})");
    CHECK(half[0][0] == doctest::Approx(0.75));
    CHECK(half[0][480] == doctest::Approx(0.25));
}

TEST_CASE("chorus moves its delay to both sides") {
    const std::string wet = R"("rate":{"const":2},"voices":{"const":1},"mix":{"const":100},"spread":{"const":180},)";
    const auto out = render(chain("chorus", wet + R"("delay":{"const":12},"depth":{"const":2})"), ramp());
    for (const auto& channel : out) {
        const auto [least, most] = delayRange(channel);
        CHECK(least == doctest::Approx(480).epsilon(0.001));
        CHECK(most == doctest::Approx(672).epsilon(0.001));
    }
    // The channels move against each other.
    for (const size_t i : {20000u, 50000u, 77777u}) CHECK(delayAt(out[0], i) + delayAt(out[1], i) == doctest::Approx(1152).epsilon(0.001));

    // Never shorter than 0.1 ms.
    const auto deep = render(chain("chorus", wet + R"("delay":{"const":1},"depth":{"const":10})"), ramp());
    CHECK(delayRange(deep[0]).first == doctest::Approx(4.8).epsilon(0.02));
}

TEST_CASE("flanger repeats and moves its delay upwards") {
    const auto still = [](const std::string& more) {
        return render(chain("flanger", R"("depth":{"const":0},"delay":{"const":1},)" + more), impulse(2000));
    };
    const auto wet = still(R"("feedback":{"const":50},"mix":{"const":100})");
    CHECK(wet[0][0] == 0);
    CHECK(wet[0][48] == doctest::Approx(1));
    CHECK(wet[0][96] == doctest::Approx(0.5));
    CHECK(wet[1][144] == doctest::Approx(0.25));
    CHECK(still(R"("feedback":{"const":-50},"mix":{"const":100})")[0][96] == doctest::Approx(-0.5));
    CHECK(still(R"("feedback":{"const":0},"mix":{"const":25})")[0][0] == doctest::Approx(0.75));

    const auto moving = render(chain("flanger", R"("rate":{"const":2},"feedback":{"const":0},"mix":{"const":100})"), ramp());
    for (const auto& channel : moving) {
        const auto [least, most] = delayRange(channel);
        CHECK(least == doctest::Approx(48).epsilon(0.002));
        CHECK(most == doctest::Approx(192).epsilon(0.002));
    }
}

TEST_CASE("the carrier of an effect starts with the first sound") {
    const auto input = noise(12000);
    for (const auto& d : {chain("ringMod", ""), chain("freqShift", R"("shift":{"const":300})")})
        CHECK(largestDifference(render(d, delayed(input, 1605)), delayed(render(d, input), 1605)) == 0);
}

TEST_CASE("phaser cancels the frequencies its stages turn around") {
    const auto level = [](const std::string& more, double hz) {
        const auto d = chain("phaser", R"("depth":{"const":0},"frequency":{"const":1000},)" + more);
        return amplitudeAt(render(d, sine(24000, hz / 48000, 0.5))[0], hz / 48000) / 0.5;
    };
    const std::string two = R"("stages":{"const":"2"},"feedback":{"const":0})";
    CHECK(level(two, 1000) < 0.001);
    CHECK(level(two, 50) > 0.98);
    // Four stages turn by half a period where each turns by 45 degrees, and by a whole one at the centre.
    const std::string four = R"("stages":{"const":"4"},"feedback":{"const":0})";
    CHECK(level(four, 1000) == doctest::Approx(1).epsilon(0.001));
    const double lower = std::atan(std::tan(std::numbers::pi / 48) * std::tan(std::numbers::pi / 8)) * 48000 / std::numbers::pi;
    CHECK(level(four, std::round(lower / 10) * 10) < 0.02);
    // The stages alone only turn the phase.
    for (const double hz : {100.0, 1000.0, 9000.0})
        CHECK(level(R"("stages":{"const":"12"},"feedback":{"const":0},"mix":{"const":100})", hz) == doctest::Approx(1).epsilon(0.001));
}

TEST_CASE("phaser sweeps by its depth in octaves, apart by its spread") {
    const auto d = chain("phaser", R"("rate":{"const":0.1},"frequency":{"const":1000},"depth":{"const":1},"stages":{"const":"2"},)"
                                   R"("feedback":{"const":0},"spread":{"const":180})");
    // The end of the sound lies around a quarter of the period, where the left side is highest.
    const auto high = render(d, sine(122400, 2000.0 / 48000, 0.5));
    CHECK(amplitudeAt(high[0], 2000.0 / 48000) < 0.005);
    CHECK(amplitudeAt(high[1], 2000.0 / 48000) > 0.1);
    const auto low = render(d, sine(122400, 500.0 / 48000, 0.5));
    CHECK(amplitudeAt(low[0], 500.0 / 48000) > 0.1);
    CHECK(amplitudeAt(low[1], 500.0 / 48000) < 0.005);
}

TEST_CASE("phaser changes its stages without a click") {
    const auto d = chain("phaser", R"("depth":{"const":0},"stages":{"param":"stages"})",
                         choiceParam("stages", R"("2","4","6","8","12")", "4"));
    const auto input = sine(24000, 200.0 / 48000, 0.5);
    const auto out = render(d, input, 512, {{8000, "stages", 4}, {16000, "stages", 0}});
    CHECK(largestStep(out[0]) < 2 * largestStep(input[0]));
}

TEST_CASE("ringMod multiplies by a sine") {
    // One period lasts 9600 samples.
    const auto carrier = render(chain("ringMod", R"("frequency":{"const":5})"), constant(9600, 1, 1));
    CHECK(std::fabs(carrier[0][0]) < 1e-6f);
    CHECK(carrier[0][2400] == doctest::Approx(1));
    CHECK(carrier[1][7200] == doctest::Approx(-1));
    const auto half = render(chain("ringMod", R"("frequency":{"const":5},"mix":{"const":50})"), constant(9600, 1, 1));
    CHECK(half[0][0] == doctest::Approx(0.5));
    CHECK(std::fabs(half[0][7200]) < 1e-5f);

    const auto out = render(chain("ringMod", ""), sine(24000, 1000.0 / 48000, 0.5));
    CHECK(amplitudeAt(out[0], 560.0 / 48000) == doctest::Approx(0.25).epsilon(0.001));
    CHECK(amplitudeAt(out[0], 1440.0 / 48000) == doctest::Approx(0.25).epsilon(0.001));
    CHECK(amplitudeAt(out[0], 1000.0 / 48000) < 1e-4);
}

TEST_CASE("freqShift moves every frequency by the same distance, with the other sideband below -60 dB") {
    for (const double shift : {500.0, -500.0})
        for (const double hz : {40.0, 100.0, 1000.0, 10000.0, 20000.0}) {
            CAPTURE(shift);
            CAPTURE(hz);
            const auto d = chain("freqShift", R"("shift":{"const":)" + std::to_string(shift) + "}");
            const auto out = render(d, sine(48000, hz / 48000, 0.5));
            CHECK(amplitudeAt(out[0], std::fabs(hz + shift) / 48000) == doctest::Approx(0.5).epsilon(0.002));
            CHECK(amplitudeAt(out[0], std::fabs(hz - shift) / 48000) < 0.0005);
        }
}

TEST_CASE("freqShift moves its feedback further each time") {
    const auto out = render(chain("freqShift", R"("shift":{"const":500},"feedback":{"const":50})"), sine(48000, 1000.0 / 48000, 0.5));
    CHECK(amplitudeAt(out[0], 1500.0 / 48000) == doctest::Approx(0.5).epsilon(0.01));
    CHECK(amplitudeAt(out[0], 2000.0 / 48000) == doctest::Approx(0.25).epsilon(0.01));
    CHECK(amplitudeAt(out[0], 2500.0 / 48000) == doctest::Approx(0.125).epsilon(0.01));
}

TEST_CASE("rotary splits the sound between the horn and the drum") {
    // The standing rotors point at the left microphone.
    const auto levels = [](const std::string& balance, double hz) {
        const auto out = render(chain("rotary", R"("speed":{"const":"stop"},"balance":{"const":)" + balance + "}"), sine(24000, hz / 48000, 0.5));
        return std::pair{amplitudeAt(out[0], hz / 48000) / 0.5, amplitudeAt(out[1], hz / 48000) / 0.5};
    };
    CHECK(levels("100", 8000).first == doctest::Approx(1).epsilon(0.01));
    CHECK(levels("100", 8000).second < 0.6);  // From the side the horn is quieter and darker.
    CHECK(levels("100", 100).first < 0.001);
    CHECK(levels("-100", 100).first == doctest::Approx(1).epsilon(0.01));
    CHECK(levels("-100", 8000).first < 0.001);
}

TEST_CASE("rotary turns the level less from further away, a quarter turn apart") {
    // A constant input only comes out of the drum, which takes 68571 samples to turn once.
    const auto turned = [](const std::string& distance) {
        return render(chain("rotary", R"("distance":{"const":)" + distance + "}"), constant(72000, 1, 1));
    };
    const auto near = turned("0"), far = turned("100");
    CHECK(near[0][34286] == doctest::Approx(0.5).epsilon(0.002));
    CHECK(near[1][17143] == doctest::Approx(0.5).epsilon(0.002));
    CHECK(near[0][68571] == doctest::Approx(1).epsilon(0.002));
    CHECK(far[0][34286] == doctest::Approx(0.85).epsilon(0.002));
}

TEST_CASE("rotary speeds up over seconds") {
    // How long the first full turn of the drum after `from` takes.
    const auto turn = [](const std::string& acceleration, size_t from) {
        const auto d = chain("rotary", R"("speed":{"param":"speed"},"acceleration":{"const":)" + acceleration + "}",
                             choiceParam("speed", R"("stop","slow","fast")", "slow"));
        const auto out = render(d, constant(288000, 1, 1), 512, {{48000, "speed", 2}});
        std::vector<size_t> rises;
        for (size_t i = from; i < out[0].size() && rises.size() < 2; ++i)
            if (out[0][i - 1] < 0.8375f && out[0][i] >= 0.8375f) rises.push_back(i);
        REQUIRE(rises.size() == 2);
        return static_cast<double>(rises[1] - rises[0]);
    };
    const double fast = 48000 / 5.7;
    CHECK(turn("400", 100000) == doctest::Approx(fast).epsilon(0.005));  // After one second.
    CHECK(turn("100", 100000) > 1.5 * fast);
    CHECK(turn("100", 244000) == doctest::Approx(fast).epsilon(0.005));  // After four.
}
