#include "engine/engine.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstdlib>
#include <limits>
#include <new>
#include <numbers>
#include <span>
#include <thread>
#include <tuple>

#include "blocks/registry.h"
#include "doctest/doctest.h"
#include "dsp/decibels.h"
#include "dsp/fast_tanh.h"
#include "engine/catalog.h"
#include "graph_json.h"
#include "rendering.h"
#include "resources/impulse.h"

using namespace react2ap;
using namespace react2ap::test;

namespace {
void* allocate(std::size_t size, std::size_t alignment) {
    if (countAllocations) ++allocations;
    alignment = std::max(alignment, sizeof(void*));
    size = std::max<std::size_t>(size, 1);
#if defined(_WIN32)
    void* pointer = _aligned_malloc(size, alignment);
    if (!pointer) throw std::bad_alloc();
#else
    void* pointer = nullptr;
    if (posix_memalign(&pointer, alignment, size) != 0) throw std::bad_alloc();
#endif
    return pointer;
}

void release(void* pointer) {
#if defined(_WIN32)
    _aligned_free(pointer);
#else
    std::free(pointer);
#endif
}
}  // namespace

void* operator new(std::size_t size) { return allocate(size, alignof(std::max_align_t)); }
void* operator new(std::size_t size, std::align_val_t alignment) {
    return allocate(size, static_cast<std::size_t>(alignment));
}
// Also replaced, because AddressSanitizer has its own, whose memory must not go to std::free.
void* operator new(std::size_t size, const std::nothrow_t&) noexcept {
    try {
        return allocate(size, alignof(std::max_align_t));
    } catch (const std::bad_alloc&) {
        return nullptr;
    }
}
void operator delete(void* pointer) noexcept { release(pointer); }
void operator delete(void* pointer, std::size_t) noexcept { release(pointer); }
void operator delete(void* pointer, std::align_val_t) noexcept { release(pointer); }
void operator delete(void* pointer, std::size_t, std::align_val_t) noexcept { release(pointer); }

namespace {

// The frequency response measured from an impulse.
std::complex<double> response(const Document& document, double hz) {
    const auto output = render(document, impulse(48000));
    std::complex<double> sum = 0;
    for (size_t i = 0; i < output[0].size(); ++i)
        sum += static_cast<double>(output[0][i]) * std::polar(1.0, -2 * std::numbers::pi * hz * static_cast<double>(i) / 48000);
    return sum;
}

std::string hostBypass() { return replaceAll(boolParam("bypass", true), R"("flags":[])", R"("flags":["bypass"])"); }

const std::string reportedDelay = R"("samples":{"const":100},"report":{"const":true})";

// Every stage 1 block written so far, with everything that can move moving.
Document busyGraph() {
    Document d;
    d.parameters = hostBypass() + "," + floatParam("level", "dB", "-60", "0") + "," +
                   floatParam("pan", "%", "-100", "100") + "," + floatParam("amount", "%", "0", "100") + "," +
                   floatParam("cut", "Hz", "20", "40") + "," + floatParam("bass", "Hz", "20", "500") + "," +
                   boolParam("flag", true) + "," + choiceParam("branch", R"("a","b")", "a") + "," +
                   floatParam("tone", "Hz", "200", "9000") + "," +
                   choiceParam("shape", R"("lowpass","peak")", "lowpass") + "," +
                   choiceParam("order", R"("1","2")", "2") + "," + floatParam("teeth", "ms", "0.05", "20") + "," +
                   choiceParam("combMode", R"("feedback","feedforward")", "feedback") + "," +
                   choiceParam("vowel", R"("a","e","i","o","u")", "a") + "," + floatParam("morph", "%", "0", "100") + "," +
                   floatParam("boost", "dB", "-12", "12") + "," + boolParam("eqOn", true) + "," +
                   choiceParam("side", R"("stereo","mid","right")", "mid") + "," +
                   choiceParam("steep", R"("12","24","48")", "24");
    d.nodes = node("gain", "gain", R"("db":{"param":"level"})") + "," +
              node("late", "delaySamples", reportedDelay) + "," +
              node("mix", "mix", R"("amount":{"param":"amount"},"law":{"const":"equalPower"})") + "," +
              node("pan", "pan", R"("pan":{"param":"pan"})") + "," +
              node("dc", "dcBlock", R"("frequency":{"param":"cut"})") + "," +
              node("tone", "filter",
                   R"("type":{"param":"shape"},"frequency":{"param":"tone"},"gain":{"const":6},"slope":{"const":"24"})") +
              "," + node("phase", "allpass",
                         R"("frequency":{"param":"tone"},"order":{"param":"order"},"stages":{"const":3})") + "," +
              node("comb", "comb",
                   R"("delay":{"param":"teeth"},"mode":{"param":"combMode"},"damping":{"const":8000})") + "," +
              node("voice", "formantFilter", R"("vowelA":{"param":"vowel"},"morph":{"param":"morph"})") + "," +
              node("width", "stereo",
                   R"("bassMono":{"param":"flag"},"swap":{"param":"flag"},"bassMonoFrequency":{"param":"bass"})") +
              "," + node("eq", "eq",
                         R"("band1Gain":{"param":"boost"},"band2Gain":{"const":-6},"band2Enabled":{"param":"eqOn"},)"
                         R"("band2Channel":{"param":"side"},"band3Type":{"const":"highpass"},"band3Frequency":{"param":"cut"})") +
              "," + node("bands", "crossover", R"("split1":{"param":"tone"},"slope":{"param":"steep"})") + "," +
              node("low", "gain", R"("db":{"const":-6})") +
              "," + node("invert", "polarity", R"("left":{"param":"flag"})") + "," +
              node("pick", "select", R"("index":{"param":"branch"})");
    d.edges = edge("input_main:out", "gain:in") + "," + edge("gain:out", "late:in") + "," +
              edge("gain:out", "mix:dry") + "," + edge("late:out", "mix:wet") + "," + edge("mix:out", "pan:in") + "," +
              edge("pan:out", "dc:in") + "," + edge("dc:out", "tone:in") + "," + edge("tone:out", "phase:in") + "," +
              edge("phase:out", "comb:in") + "," + edge("comb:out", "width:in") + "," +
              edge("phase:out", "voice:in") + "," + edge("voice:out", "width:in") + "," + edge("mix:out", "invert:in") + "," +
              edge("width:out", "eq:in") + "," + edge("eq:out", "bands:in") + "," + edge("bands:band0", "pick:in0") + "," +
              edge("bands:band2", "pick:in0") + "," + edge("bands:band1", "low:in") + "," + edge("low:out", "pick:in0") + "," + edge("invert:out", "pick:in1") + "," +
              edge("pick:out", "output_main:in");
    return d;
}

// In time order, as the engine expects.
std::vector<Event> busyEvents() {
    return {{100, "level", -20}, {1000, "pan", -50}, {1003, "amount", 40}, {2500, "branch", 1},
            {2600, "flag", 1}, {4001, "level", -3}, {4100, "boost", 0}, {5000, "cut", 25}, {5001, "bass", 100},
            {6007, "branch", 0}, {7000, "amount", 0}, {9000, "amount", 70}, {10001, "bypass", 1},
            {13333, "bypass", 0}, {15000, "flag", 0}, {16001, "tone", 500}, {16100, "teeth", 3},
            {16200, "vowel", 2}, {16300, "vowel", 4}, {16500, "shape", 1}, {16900, "morph", 30},
            {17000, "order", 0}, {17003, "tone", 4000}, {17200, "boost", -9}, {17300, "steep", 2}, {17500, "eqOn", 0}, {18000, "shape", 0},
            {18200, "eqOn", 1}, {18500, "combMode", 1}, {18900, "steep", 0}, {19000, "side", 0}, {19500, "side", 2}};
}

}  // namespace

TEST_CASE("an empty path passes audio through") {
    Document d;
    d.edges = edge("input_main:out", "output_main:in");
    const auto input = noise(2000);
    CHECK(largestDifference(render(d, input, 37), input) == 0);
}

TEST_CASE("output does not depend on the buffer size, stays finite and never allocates") {
    const auto input = noise(20000);
    for (const double sampleRate : {44100.0, 48000.0, 96000.0}) {
        const auto expected = render(busyGraph(), input, 512, busyEvents(), sampleRate);
        CHECK(largestDifference(expected, constant(20000, 0, 0)) < 4);
        CHECK(largestDifference(expected, constant(20000, 0, 0)) > 0.1f);
        for (const int size : {1, 37, 4096}) {
            CAPTURE(sampleRate);
            CAPTURE(size);
            CHECK(largestDifference(render(busyGraph(), input, size, busyEvents(), sampleRate), expected) < 1e-5f);
        }
    }
}

TEST_CASE("reported latency equals the measured one and branches line up") {
    auto d = chain("delaySamples", reportedDelay);
    d.edges += "," + edge("input_main:out", "output_main:in");  // A parallel path without latency.
    const auto engine = makeEngine(d);
    engine->activate(48000, 64);
    CHECK(engine->latencySamples() == 100);
    CHECK(engine->tailSamples() == 0);
    const auto output = run(*engine, impulse(400), 64);
    auto expected = delayed(impulse(400), 100);
    for (auto& channel : expected) channel[100] = 2;
    CHECK(largestDifference(output, expected) == 0);
}

TEST_CASE("the host bypass returns the input, delayed by the latency") {
    auto d = chain("delaySamples", reportedDelay, hostBypass());
    d.nodes += "," + node("quiet", "gain", R"("db":{"const":-20})");
    d.edges = edge("input_main:out", "n:in") + "," + edge("n:out", "quiet:in") + "," + edge("quiet:out", "output_main:in");
    const auto input = noise(8000);
    const auto output = render(d, input, 128, {{1000, "bypass", 1}});
    CHECK(largestDifference(output, delayed(input, 100), 1600) == 0);
}

TEST_CASE("a node bypass keeps the latency and returns without a click") {
    auto d = chain("gain", R"("db":{"const":-120})", boolParam("off", true));
    d.nodes = replaceAll(d.nodes, R"("bypass":null)", R"("bypass":{"param":"off"})");
    const auto output = render(d, constant(6000, 0.5f, 0.5f), 100, {{1000, "off", 1}, {3000, "off", 0}});
    CHECK(output[0][900] == 0);
    CHECK(output[0][2500] == 0.5f);
    CHECK(output[0][5000] == 0);
    CHECK(largestStep(output[0]) < 0.002f);
}

TEST_CASE("the output is silent after the reported tail, and the engine then sleeps") {
    const auto engine = makeEngine(chain("dcBlock", R"("frequency":{"const":20})"));
    engine->activate(48000, 480);
    const auto tail = engine->tailSamples();
    CHECK(tail > 0);
    auto audio = constant(480 * 400, 0, 0);
    for (auto& channel : audio) std::fill_n(channel.begin(), 4800, 0.5f);
    const auto output = run(*engine, audio, 480);
    float after = 0;
    for (size_t i = 4800 + static_cast<size_t>(tail); i < output[0].size(); ++i)
        after = std::max(after, std::fabs(output[0][i]));
    CHECK(after <= 1.01e-6f);

    Stereo silent = constant(480, 0, 0);
    const HostInput input{{silent[0].data(), silent[1].data()}};
    const HostOutput out{{silent[0].data(), silent[1].data()}};
    CHECK(engine->process({{&input, 1}, {&out, 1}, {}, 480, 120}));
    silent[0][0] = 0.5f;
    CHECK_FALSE(engine->process({{&input, 1}, {&out, 1}, {}, 480, 120}));
}

TEST_CASE("bad input samples do not reach the output or stay in filters") {
    auto input = constant(4800, 0.25f, 0.25f);
    input[0][1000] = std::numeric_limits<float>::quiet_NaN();
    input[1][2000] = std::numeric_limits<float>::infinity();
    const auto output = render(chain("dcBlock", ""), input, 100);
    CHECK(std::all_of(output[0].begin(), output[0].end(), [](float x) { return std::isfinite(x); }));
    // The buffers holding a bad sample count as silence; everything else is processed normally.
    auto cleaned = constant(4800, 0.25f, 0.25f);
    for (auto& channel : cleaned) {
        std::fill_n(channel.begin() + 1000, 100, 0.0f);
        std::fill_n(channel.begin() + 2000, 100, 0.0f);
    }
    CHECK(largestDifference(output, render(chain("dcBlock", ""), cleaned, 100)) == 0);
}

TEST_CASE("the engine can be activated again with other settings") {
    const auto engine = makeEngine(chain("gain", R"("db":{"param":"level"})", floatParam("level", "dB", "-60", "0")));
    engine->activate(48000, 64);
    run(*engine, noise(640), 64);
    engine->deactivate();
    engine->parameters().set(parameterIndex(*engine, "level"), -20);
    engine->activate(96000, 1024);
    const auto output = run(*engine, constant(2048, 1, 1), 1024);
    CHECK(output[0][0] == doctest::Approx(0.1));  // No ramp from the old value.
}

TEST_CASE("every block of the catalog has an implementation") {
    for (const auto& spec : blockCatalog()) {
        if (spec.name == "busIn" || spec.name == "busOut") continue;
        CAPTURE(spec.name);
        CHECK(createBlock(spec.name, Settings(spec)) != nullptr);
    }
}

TEST_CASE("gain") {
    CHECK(render(chain("gain", R"("db":{"const":-20})"), constant(64, 1, 1))[0][10] == doctest::Approx(0.1));
    CHECK(render(chain("gain", R"("db":{"const":-120})"), constant(64, 1, 1))[0][10] == 0);
}

TEST_CASE("pan balances stereo and applies its law to mono") {
    const auto balanced = render(chain("pan", R"("pan":{"const":50})"), constant(64, 1, 1));
    CHECK(balanced[0][10] == doctest::Approx(0.5));
    CHECK(balanced[1][10] == 1);

    const std::pair<const char*, double> laws[] = {{"0dB", 0}, {"-3dB", -3.01}, {"-4.5dB", -4.515}, {"-6dB", -6.02}};
    for (const auto& [law, db] : laws) {
        auto json = chain("pan", R"("law":{"const":")" + std::string(law) + "\"}").json();
        json = replaceAll(json, R"("direction":"in","kind":"audio","channels":2)",
                          R"("direction":"in","kind":"audio","channels":1)");
        auto parsed = parseGraph(json);
        REQUIRE(parsed.graph);
        std::vector<GraphError> errors;
        const auto engine = Engine::create(std::move(*parsed.graph), errors);
        REQUIRE(engine);
        engine->activate(48000, 64);
        const auto output = run(*engine, constant(64, 1, 0), 64);
        CAPTURE(law);
        CHECK(20 * std::log10(output[0][10]) == doctest::Approx(db).epsilon(0.002));
        CHECK(output[1][10] == doctest::Approx(output[0][10]));
    }
}

TEST_CASE("mix blends its inputs") {
    auto d = chain("gain", R"("db":{"const":-120})");
    d.nodes += "," + node("m", "mix", R"("amount":{"const":25})");
    d.edges = edge("input_main:out", "n:in") + "," + edge("input_main:out", "m:dry") + "," + edge("n:out", "m:wet") +
              "," + edge("m:out", "output_main:in");
    CHECK(render(d, constant(64, 1, 1))[0][10] == doctest::Approx(0.75));
}

TEST_CASE("select fades between its inputs") {
    auto d = chain("gain", R"("db":{"const":-120})", choiceParam("pick", R"("a","b")", "a"));
    d.nodes += "," + node("s", "select", R"("index":{"param":"pick"})");
    d.edges = edge("input_main:out", "s:in0") + "," + edge("input_main:out", "n:in") + "," + edge("n:out", "s:in1") +
              "," + edge("s:out", "output_main:in");
    const auto output = render(d, constant(4000, 1, 1), 64, {{1000, "pick", 1}, {2500, "pick", 0}});
    CHECK(output[0][900] == 1);
    CHECK(output[0][2000] == 0);
    CHECK(output[0][3900] == 1);
    CHECK(largestStep(output[0]) < 0.003f);
}

TEST_CASE("polarity and delaySamples") {
    const auto inverted = render(chain("polarity", R"("right":{"const":false})"), constant(64, 1, 1));
    CHECK(inverted[0][10] == -1);
    CHECK(inverted[1][10] == 1);

    const auto input = noise(3000);
    const auto d = chain("delaySamples", R"("samples":{"const":777})");
    CHECK(largestDifference(render(d, input, 100), delayed(input, 777)) == 0);
    const auto engine = makeEngine(d);
    engine->activate(48000, 100);
    CHECK(engine->latencySamples() == 0);
    CHECK(engine->tailSamples() == 777);
}

TEST_CASE("stereo") {
    const auto input = noise(3000);
    CHECK(largestDifference(render(chain("stereo", ""), input), input) == 0);
    const auto swapped = render(chain("stereo", R"("swap":{"const":true})"), input);
    CHECK(largestDifference(swapped, {input[1], input[0]}) < 1e-6f);
    const auto mono = render(chain("stereo", R"("mono":{"const":true})"), input);
    CHECK(largestDifference(mono, {mono[1], mono[0]}) < 1e-6f);

    // Encoding to mid/side and back returns the input.
    auto both = chain("stereo", R"("convert":{"const":"lrToMs"})");
    both.nodes += "," + node("back", "stereo", R"("convert":{"const":"msToLr"})");
    both.edges = edge("input_main:out", "n:in") + "," + edge("n:out", "back:in") + "," + edge("back:out", "output_main:in");
    CHECK(largestDifference(render(both, input), input) < 1e-6f);

    // Bass from one side only ends up equal on both sides; treble stays where it was.
    const auto tone = [](double hz) {
        auto out = constant(48000, 0, 0);
        for (size_t i = 0; i < out[0].size(); ++i)
            out[0][i] = static_cast<float>(std::sin(2 * std::numbers::pi * hz * static_cast<double>(i) / 48000));
        return out;
    };
    const auto d = chain("stereo", R"("bassMono":{"const":true})");
    const auto bass = render(d, tone(20));
    CHECK(largestDifference(bass, {bass[1], bass[0]}, 24000) < 0.01f);
    const auto treble = render(d, tone(5000));
    CHECK(*std::max_element(treble[1].begin() + 24000, treble[1].end()) < 0.05f);
}

TEST_CASE("filter has the wanted gain at and around its frequency") {
    const auto decibels = [](const std::string& settings, double hz) {
        return 20 * std::log10(std::abs(response(chain("filter", settings), hz)));
    };
    for (const char* slope : {"6", "12", "24", "36", "48"})
        for (const char* type : {"lowpass", "highpass"}) {
            CAPTURE(slope);
            CAPTURE(type);
            const auto settings = R"("type":{"const":")" + std::string(type) + R"("},"slope":{"const":")" + slope + "\"}";
            CHECK(decibels(settings, 1000) == doctest::Approx(-3.01).epsilon(0.02));
            const double twoOctavesAway = std::string(type) == "highpass" ? 250 : 4000;
            const double wanted = -10 * std::log10(1 + std::pow(4.0, std::stoi(slope) / 3.0));
            CHECK(decibels(settings, twoOctavesAway) == doctest::Approx(wanted).epsilon(0.01));
        }
    CHECK(decibels(R"("type":{"const":"peak"},"gain":{"const":12},"q":{"const":2})", 1000) == doctest::Approx(12).epsilon(0.01));
    CHECK(decibels(R"("type":{"const":"lowshelf"},"gain":{"const":-9})", 30) == doctest::Approx(-9).epsilon(0.02));
    CHECK(decibels(R"("type":{"const":"highshelf"},"gain":{"const":9},"frequency":{"const":200})", 5000) ==
          doctest::Approx(9).epsilon(0.02));
    CHECK(decibels(R"("type":{"const":"tilt"},"gain":{"const":6})", 20) == doctest::Approx(-6).epsilon(0.02));
    CHECK(decibels(R"("type":{"const":"tilt"},"gain":{"const":6})", 1000) == doctest::Approx(0).epsilon(0.05));
    CHECK(decibels(R"("type":{"const":"notch"})", 1000) < -60);
    CHECK(decibels(R"("type":{"const":"bandpass"})", 1000) == doctest::Approx(0).epsilon(0.05));
}

TEST_CASE("changing the filter type fades without a click") {
    const auto d = chain("filter", R"("type":{"param":"type"},"frequency":{"const":5000})",
                         choiceParam("type", R"("lowpass","highpass")", "lowpass"));
    const auto output = render(d, constant(6000, 0.5f, 0.5f), 100, {{2000, "type", 1}});
    CHECK(output[0][1900] == doctest::Approx(0.5));
    CHECK(std::fabs(output[0][5000]) < 1e-5f);
    // The new filter starts from silence, but it is faded in from zero.
    float largest = 0;
    for (size_t i = 1500; i < output[0].size(); ++i)
        largest = std::max(largest, std::fabs(output[0][i] - output[0][i - 1]));
    CHECK(largest < 0.01f);
}

std::string ladder(const std::string& settings) { return R"("model":{"const":"ladder"},)" + settings; }

TEST_CASE("a quiet ladder has the response of the analog one") {
    for (const double q : {0.1, 0.707, 5.0})
        for (const int slope : {12, 24})
            for (const double hz : {100.0, 500.0, 1000.0, 2000.0, 6000.0}) {
                CAPTURE(q);
                CAPTURE(slope);
                CAPTURE(hz);
                const auto d = chain("filter", ladder(R"("q":{"const":)" + std::to_string(q) + R"(},"slope":{"const":")" +
                                                      std::to_string(slope) + "\"}"));
                const double measured = amplitudeAt(render(d, sine(48000, hz / 48000, 0.001))[0], hz / 48000) / 0.001;
                const double feedback = 4.2 * std::log(q / 0.1) / std::log(180.0);
                const std::complex<double> stage(
                    1, std::tan(std::numbers::pi * hz / 48000) / std::tan(std::numbers::pi * 1000 / 48000));
                const auto wanted = (slope == 12 ? stage * stage : 1.0) / (std::pow(stage, 4) + feedback);
                CHECK(measured == doctest::Approx(std::abs(wanted)).epsilon(0.005));
            }
}

TEST_CASE("the ladder oscillates in tune") {
    for (const double sampleRate : {44100.0, 48000.0, 96000.0})
        for (const int hz : {50, 440, 2000, 5000}) {
            CAPTURE(sampleRate);
            CAPTURE(hz);
            const auto engine = makeEngine(chain(
                "filter", ladder(R"("q":{"const":18},"slope":{"const":"24"},"frequency":{"const":)" + std::to_string(hz) + "}")));
            engine->activate(sampleRate, 512);
            CHECK(engine->tailSamples() == infiniteTail);
            // A short noise starts it, and it goes on by itself.
            const auto second = static_cast<int>(sampleRate);
            run(*engine, noise(second), 512);
            run(*engine, constant(second * 2, 0, 0), 512);
            const auto out = run(*engine, constant(second, 0, 0), 512)[0];
            double first = -1, last = -1;
            int cycles = -1;
            for (size_t i = 1; i < out.size(); ++i) {
                if (!(out[i - 1] < 0 && out[i] >= 0)) continue;
                last = static_cast<double>(i) - static_cast<double>(out[i] / (out[i] - out[i - 1]));
                if (++cycles == 0) first = last;
            }
            REQUIRE(cycles > 0);
            const double measured = cycles * sampleRate / (last - first);
            CHECK(std::fabs(1200 * std::log2(measured / hz)) < 5);
            const float peak = *std::max_element(out.begin(), out.end());
            CHECK(peak > 0.05f);
            CHECK(peak < 1);
        }
}

TEST_CASE("the drive of the ladder saturates") {
    const auto level = [](double amplitude, const std::string& drive) {
        const auto d = chain("filter", ladder(R"("q":{"const":0.1},"frequency":{"const":10000},"drive":{"const":)" + drive + "}"));
        return amplitudeAt(render(d, sine(48000, 100.0 / 48000, amplitude))[0], 100.0 / 48000);
    };
    CHECK(level(0.001, "20") == doctest::Approx(0.01).epsilon(0.005));
    // As loud as a square wave.
    CHECK(level(1, "36") == doctest::Approx(4 / std::numbers::pi).epsilon(0.01));
}

TEST_CASE("only the low-pass has a ladder") {
    const auto input = noise(4800);
    const std::string highpass = R"("type":{"const":"highpass"},"drive":{"const":20})";
    CHECK(largestDifference(render(chain("filter", ladder(highpass)), input), render(chain("filter", highpass), input)) == 0);
    CHECK(largestDifference(render(chain("filter", ladder(R"("q":{"const":1})")), input),
                            render(chain("filter", R"("q":{"const":1})"), input)) > 0.01f);
}

TEST_CASE("changing the model or slope of the ladder fades without a click") {
    const auto d = chain("filter", R"("model":{"param":"model"},"slope":{"param":"slope"},"q":{"const":0.1},"frequency":{"const":5000})",
                         choiceParam("model", R"("svf","ladder")", "svf") + "," + choiceParam("slope", R"("12","24")", "12"));
    const auto output = render(d, constant(12000, 0.5f, 0.5f), 100, {{3000, "model", 1}, {6000, "slope", 1}, {9000, "model", 0}});
    CHECK(output[0][2900] == doctest::Approx(0.5).epsilon(0.001));
    CHECK(output[0][5900] == doctest::Approx(std::tanh(0.5)).epsilon(0.001));
    CHECK(output[0][8900] == doctest::Approx(std::tanh(0.5)).epsilon(0.001));
    CHECK(output[0][11900] == doctest::Approx(0.5).epsilon(0.001));
    CHECK(largestStep(Channel(output[0].begin() + 2500, output[0].end())) < 0.01f);
}

TEST_CASE("the buffer size has no influence on a moving ladder") {
    const auto d = chain("filter", ladder(R"("frequency":{"param":"f"},"drive":{"param":"d"},"slope":{"param":"s"},"q":{"const":12})"),
                         floatParam("f", "Hz", "20", "20000") + "," + floatParam("d", "dB", "0", "36") + "," +
                             choiceParam("s", R"("12","24")", "12"));
    const std::vector<Event> events{{100, "f", 300}, {1500, "d", 30}, {3001, "s", 1}, {5000, "f", 15000}, {7003, "d", 0}};
    const auto input = noise(9600);
    const auto expected = render(d, input, 512, events);
    for (const int size : {1, 37, 4096}) {
        CAPTURE(size);
        CHECK(largestDifference(render(d, input, size, events), expected) <= 1e-5f);
    }
}

TEST_CASE("allpass keeps the level and turns the phase") {
    for (const double hz : {100.0, 1000.0, 9000.0})
        for (const char* order : {"1", "2"}) {
            const auto h = response(chain("allpass", R"("stages":{"const":3},"order":{"const":")" + std::string(order) + "\"}"), hz);
            CHECK(std::abs(h) == doctest::Approx(1).epsilon(0.001));
        }
    const auto first = response(chain("allpass", R"("order":{"const":"1"})"), 1000);
    CHECK(std::arg(first) == doctest::Approx(-std::numbers::pi / 2).epsilon(0.001));
    const auto second = response(chain("allpass", ""), 1000);
    CHECK(second.real() == doctest::Approx(-1).epsilon(0.001));
}

TEST_CASE("filter tails are long enough") {
    const std::pair<const char*, const char*> cases[] = {
        {"filter", R"("frequency":{"const":60},"q":{"const":18})"},
        {"filter", R"("frequency":{"const":60},"slope":{"const":"48"},"q":{"const":18})"},
        {"filter", R"("model":{"const":"ladder"},"frequency":{"const":60},"slope":{"const":"24"},"q":{"const":0.1})"},
        {"filter", R"("model":{"const":"ladder"},"frequency":{"const":60},"q":{"const":12},"drive":{"const":36})"},
        {"filter", R"("type":{"const":"peak"},"frequency":{"const":60},"gain":{"const":30},"q":{"const":18})"},
        {"filter", R"("type":{"const":"lowshelf"},"frequency":{"const":60},"gain":{"const":30},"q":{"const":18})"},
        {"allpass", R"("frequency":{"const":60},"q":{"const":18},"stages":{"const":12})"},
        {"formantFilter", R"("shift":{"const":-12},"q":{"const":30})"},
    };
    for (const auto& [type, settings] : cases) {
        CAPTURE(type);
        CAPTURE(settings);
        const auto engine = makeEngine(chain(type, settings));
        engine->activate(48000, 480);
        const auto tail = static_cast<size_t>(engine->tailSamples());
        constexpr size_t burst = 48000;
        auto audio = constant(static_cast<int>(burst + tail) + 4800, 0, 0);
        for (auto& channel : audio)
            for (size_t i = 0; i < burst; ++i)
                channel[i] = static_cast<float>(std::sin(2 * std::numbers::pi * 60 * static_cast<double>(i) / 48000));
        const auto output = run(*engine, audio, 480);
        float after = 0;
        for (size_t i = burst + tail; i < output[0].size(); ++i) after = std::max(after, std::fabs(output[0][i]));
        CHECK(after <= 1.01e-6f);
    }
}

TEST_CASE("comb repeats its input") {
    const auto echoes = render(chain("comb", ""), impulse(1000));  // 5 ms and 50 %.
    CHECK(echoes[0][0] == 1);
    CHECK(echoes[0][240] == doctest::Approx(0.5));
    CHECK(echoes[1][480] == doctest::Approx(0.25));
    CHECK(echoes[0][100] == 0);
    const auto once = render(chain("comb", R"("mode":{"const":"feedforward"},"feedback":{"const":-80})"), impulse(1000));
    CHECK(once[0][240] == doctest::Approx(-0.8));
    CHECK(once[0][480] == 0);

    // The delay is not rounded to whole samples, down to the shortest one.
    CHECK(std::abs(response(chain("comb", R"("delay":{"const":1.01})"), 1000 / 1.01)) == doctest::Approx(2).epsilon(0.001));
    CHECK(std::abs(response(chain("comb", R"("delay":{"const":0.05})"), 10000)) == doctest::Approx(1 / 1.5).epsilon(0.05));
    // Damping takes the high teeth down and leaves the low ones.
    const auto damped = chain("comb", R"("damping":{"const":1000})");
    CHECK(std::abs(response(damped, 0)) == doctest::Approx(2).epsilon(0.001));
    CHECK(std::abs(response(damped, 10000)) < 1.1);
}

TEST_CASE("the comb is silent after its tail") {
    for (const char* settings : {R"("feedback":{"const":99},"delay":{"const":1})", R"("feedback":{"const":-90})",
                                 R"("feedback":{"const":95},"delay":{"const":0.05},"damping":{"const":200})",
                                 R"("mode":{"const":"feedforward"},"delay":{"const":3.3})"}) {
        CAPTURE(settings);
        const auto engine = makeEngine(chain("comb", settings));
        engine->activate(48000, 480);
        const auto tail = static_cast<size_t>(engine->tailSamples());
        const auto output = run(*engine, impulse(static_cast<int>(tail) + 4800), 480);
        float after = 0;
        for (size_t i = tail + 1; i < output[0].size(); ++i) after = std::max(after, std::fabs(output[0][i]));
        CHECK(after <= 1.01e-6f);
    }
}

TEST_CASE("changing the comb mode does not click") {
    const auto d = chain("comb", R"("mode":{"param":"mode"})",
                         choiceParam("mode", R"("feedback","feedforward")", "feedback"));
    const auto output = render(d, constant(20000, 0.25f, 0.25f), 100, {{10000, "mode", 1}});
    CHECK(output[0][9900] == doctest::Approx(0.5));
    CHECK(output[0][19900] == doctest::Approx(0.375));
    float largest = 0;
    for (size_t i = 9000; i < output[0].size(); ++i)
        largest = std::max(largest, std::fabs(output[0][i] - output[0][i - 1]));
    CHECK(largest < 0.002f);
}

TEST_CASE("formantFilter places the formants of its vowels") {
    const auto level = [](const std::string& settings, double hz) {
        return std::abs(response(chain("formantFilter", R"("q":{"const":30})" + settings), hz));
    };
    CHECK(level("", 650) == doctest::Approx(1).epsilon(0.03));
    CHECK(level("", 1080) == doctest::Approx(0.501).epsilon(0.05));
    CHECK(level("", 200) < 0.05);
    CHECK(level(R"(,"morph":{"const":100})", 400) == doctest::Approx(1).epsilon(0.03));
    CHECK(level(R"(,"morph":{"const":50})", std::sqrt(650.0 * 400)) == doctest::Approx(1).epsilon(0.03));
    CHECK(level(R"(,"shift":{"const":12})", 1300) == doctest::Approx(1).epsilon(0.03));
}

TEST_CASE("eq bands add up in both phase modes") {
    const std::string bands = R"("bands":{"const":3},"band1Gain":{"const":6},"band1Frequency":{"const":500},)"
                              R"("band2Type":{"const":"lowpass"},"band2Frequency":{"const":6000},"band2Slope":{"const":"96"},)"
                              R"("band3Type":{"const":"highshelf"},"band3Frequency":{"const":2000},"band3Gain":{"const":-9})";
    const auto linear = chain("eq", bands + R"(,"phase":{"const":"linear"})");
    const auto minimum = chain("eq", bands);
    for (const double hz : {200.0, 500.0, 1000.0, 2000.0, 4000.0, 6000.0}) {
        CAPTURE(hz);
        const auto single = [&](const std::string& settings) { return std::abs(response(chain("filter", settings), hz)); };
        const double expected = single(R"("type":{"const":"peak"},"frequency":{"const":500},"gain":{"const":6})") *
                                single(R"("type":{"const":"highshelf"},"frequency":{"const":2000},"gain":{"const":-9})");
        const double lowpass = 1 / std::sqrt(1 + std::pow(hz / 6000, 32));
        const auto decibels = [](double gain) { return 20 * std::log10(gain); };
        CHECK(std::fabs(decibels(std::abs(response(minimum, hz)) / (expected * lowpass))) < 0.15);
        const auto h = response(linear, hz);
        CHECK(std::fabs(decibels(std::abs(h) / (expected * lowpass))) < 0.15);
        // Undoing the latency leaves no phase.
        CHECK(std::fabs(std::arg(h * std::polar(1.0, 2 * std::numbers::pi * hz * 4096 / 48000))) < 1e-3);
    }
}

TEST_CASE("eq bands only change their channel, the same in both phase modes") {
    auto input = impulse(48000);
    input[1][0] = 0.25f;
    const auto sums = [&](const std::string& channel, const std::string& extra) {  // The gain at 0 Hz.
        const auto out = render(chain("eq", R"("band1Type":{"const":"lowshelf"},"band1Gain":{"const":-30},"band1Frequency":{"const":2000},)"
                                            R"("band1Channel":{"const":")" + channel + "\"}" + extra), input);
        std::array<double, 2> total{};
        for (size_t c = 0; c < 2; ++c)
            for (const float sample : out[c]) total[c] += static_cast<double>(sample);
        return total;
    };
    const double g = std::pow(10.0, -1.5), mid = 0.625, side = 0.375;
    const std::tuple<const char*, double, double> cases[] = {{"stereo", g, 0.25 * g}, {"left", g, 0.25}, {"right", 1, 0.25 * g},
        {"mid", g * mid + side, g * mid - side}, {"side", mid + g * side, mid - g * side}};
    for (const auto& [channel, left, right] : cases)
        for (const char* extra : {"", R"(,"phase":{"const":"linear"})",
                                  R"(,"phase":{"const":"linear"},"band2Type":{"const":"highshelf"},"band2Gain":{"const":3},"band2Channel":{"const":"left"},"band2Frequency":{"const":15000})"}) {
            CAPTURE(channel);
            CAPTURE(extra);
            const auto total = sums(channel, extra);
            CHECK(total[0] == doctest::Approx(left).epsilon(0.01));
            CHECK(total[1] == doctest::Approx(right).epsilon(0.01));
        }
}

TEST_CASE("an eq without active bands passes audio through") {
    const auto input = noise(20000);
    CHECK(largestDifference(render(chain("eq", ""), input), input) == 0);
    for (const char* size : {"4096", "16384"}) {
        const auto d = chain("eq", R"("phase":{"const":"linear"},"firSize":{"const":")" + std::string(size) + "\"}");
        for (const double rate : {44100.0, 48000.0, 96000.0}) {
            const auto engine = makeEngine(d);
            engine->activate(rate, 512);
            const int latency = engine->latencySamples();
            CHECK(latency == std::lround(std::stod(size) / 2 * rate / 48000));
            if (latency < 20000) CHECK(largestDifference(run(*engine, input, 512), delayed(input, latency)) < 1e-5f);
        }
    }
}

TEST_CASE("a linear-phase eq follows its settings without clicks, for every buffer size") {
    const auto d = chain("eq", R"("phase":{"const":"linear"},"firSize":{"const":"4096"},"band1Type":{"const":"lowshelf"},)"
                               R"("band1Gain":{"param":"boost"},"band1Enabled":{"param":"on"})",
                         floatParam("boost", "dB", "-12", "0") + "," + boolParam("on", true));
    const std::vector<Event> events{{100, "on", 1}, {5000, "boost", -6}, {15000, "on", 0}, {15500, "boost", -12}, {22000, "on", 1}};
    const auto level = render(d, constant(32000, 0.5f, 0.5f), 512, events);
    CHECK(level[0][4900] == doctest::Approx(0.5).epsilon(0.001));
    CHECK(level[0][14900] == doctest::Approx(0.5 * std::pow(10, -0.3)).epsilon(0.02));
    CHECK(level[0][21900] == doctest::Approx(0.5).epsilon(0.001));
    CHECK(level[0][31900] == doctest::Approx(0.5 * std::pow(10, -0.6)).epsilon(0.02));
    CHECK(largestStep(Channel(level[0].begin() + 4200, level[0].end())) < 0.002f);

    const auto expected = render(d, noise(32000), 512, events);
    for (const int size : {1, 37, 4096}) {
        CAPTURE(size);
        CHECK(largestDifference(render(d, noise(32000), size, events), expected) < 1e-5f);
    }
}

TEST_CASE("a linear-phase eq also follows its settings while playing in real time") {
    const auto engine = makeEngine(chain("eq", R"("phase":{"const":"linear"},"firSize":{"const":"4096"},"band1Type":{"const":"lowshelf"},)"
                                               R"("band1Gain":{"param":"boost"})", floatParam("boost", "dB", "-12", "0")));
    engine->activate(48000, 480);
    const std::vector<ParameterEvent> change{{0, parameterIndex(*engine, "boost"), -12}};
    float last = 0;
    bool arrived = false;
    // Sleeps, because the design runs in real time on another thread. Gives up after ten seconds.
    for (int i = 0; i < 1000 && !arrived; ++i) {
        auto audio = constant(480, 0.5f, 0.5f);
        const HostInput input{{audio[0].data(), audio[1].data()}};
        const HostOutput output{{audio[0].data(), audio[1].data()}};
        engine->process({{&input, 1}, {&output, 1}, i == 20 ? std::span(change) : std::span<const ParameterEvent>(), 480});
        last = audio[0].back();
        arrived = i > 20 && std::fabs(last - 0.1256f) < 0.003f;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CAPTURE(last);
    CHECK(arrived);
}

TEST_CASE("switching a minimum-phase eq band does not click") {
    const auto d = chain("eq", R"("band1Type":{"const":"lowshelf"},"band1Gain":{"const":-12},"band1Frequency":{"const":5000},"band1Enabled":{"param":"on"})",
                         boolParam("on", true));
    const auto out = render(d, constant(9000, 0.5f, 0.5f), 100, {{3000, "on", 1}, {6000, "on", 0}});
    CHECK(out[0][5900] == doctest::Approx(0.5 * std::pow(10, -0.6)).epsilon(0.001));
    CHECK(out[0][8900] == 0.5f);
    CHECK(largestStep(out[0]) < 0.01f);
}

// A crossover with some of its bands added up again.
Document crossover(const std::string& settings, const std::vector<int>& bands, const std::string& parameters = "") {
    auto d = chain("crossover", settings, parameters);
    d.edges = edge("input_main:out", "n:in");
    for (const int b : bands) d.edges += "," + edge("n:band" + std::to_string(b), "output_main:in");
    return d;
}

TEST_CASE("crossover bands have the wanted slopes") {
    for (const char* phase : {"minimum", "linear"})
        for (const auto& [slope, order] : {std::pair{"12", 2}, {"24", 4}, {"48", 8}}) {
            CAPTURE(phase);
            CAPTURE(slope);
            const auto settings = R"("bands":{"const":2},"phase":{"const":")" + std::string(phase) +
                                  R"("},"slope":{"const":")" + slope + "\"}";
            for (const double hz : {500.0, 1000.0, 2000.0}) {
                CAPTURE(hz);
                const double r = std::pow(hz / 1000, order);
                CHECK(std::abs(response(crossover(settings, {0}), hz)) == doctest::Approx(1 / (1 + r)).epsilon(0.05));
                CHECK(std::abs(response(crossover(settings, {1}), hz)) == doctest::Approx(r / (1 + r)).epsilon(0.05));
            }
        }
}

TEST_CASE("crossover bands add up to a flat response") {
    const std::vector<int> all{0, 1, 2, 3, 4, 5};
    for (const char* slope : {"12", "24", "48"})
        for (int count = 2; count <= 6; ++count) {
            CAPTURE(slope);
            CAPTURE(count);
            const auto settings = R"("slope":{"const":")" + std::string(slope) + R"("},"bands":{"const":)" + std::to_string(count) + "}";
            const std::vector<int> bands(all.begin(), all.begin() + count);
            for (const double hz : {50.0, 200.0, 1000.0, 3000.0, 15000.0}) {
                CAPTURE(hz);
                CHECK(std::fabs(20 * std::log10(std::abs(response(crossover(settings, bands), hz)))) < 0.01);
            }
            const auto engine = makeEngine(crossover(settings + R"(,"phase":{"const":"linear"})", bands));
            engine->activate(48000, 512);
            CHECK(engine->latencySamples() == 2048);
            const auto input = noise(12000);
            CHECK(largestDifference(run(*engine, input, 512), delayed(input, 2048)) < 1e-5f);
        }
}

TEST_CASE("crossover splits keep their order and move without clicks, for every buffer size") {
    // Both splits at the same frequency leave a narrow band, not a negative one.
    CHECK(std::abs(response(crossover(R"("split1":{"const":3000},"split2":{"const":500})", {0, 1}), 1000)) > 0.9);

    for (const char* phase : {"minimum", "linear"}) {
        CAPTURE(phase);
        const auto d = crossover(R"("bands":{"const":2},"split1":{"param":"split"},"slope":{"param":"slope"},"phase":{"const":")" +
                                     std::string(phase) + "\"}", {0},
                                 floatParam("split", "Hz", "100", "8000") + "," + choiceParam("slope", R"("12","24","48")", "24"));
        const std::vector<Event> events{{8000, "split", 300}, {14000, "slope", 2}, {20000, "slope", 0}};
        const auto level = render(d, constant(26000, 0.5f, 0.5f), 512, events);
        CHECK(largestStep(Channel(level[0].begin() + 6000, level[0].end())) < 0.002f);
        const auto expected = render(d, noise(26000), 512, events);
        for (const int size : {1, 37, 4096}) {
            CAPTURE(size);
            CHECK(largestDifference(render(d, noise(26000), size, events), expected) < 1e-5f);
        }
    }
}

TEST_CASE("the crossover is silent after its tail, and a bypassed one passes its input on") {
    for (const char* slope : {"12", "24", "48"}) {
        CAPTURE(slope);
        const auto engine = makeEngine(crossover(R"("split1":{"const":30},"slope":{"const":")" + std::string(slope) + "\"}", {0, 1, 2}));
        engine->activate(48000, 480);
        auto input = constant(96000, 0, 0);
        for (size_t i = 0; i < 4800; ++i) input[0][i] = input[1][i] = 1;
        const auto output = run(*engine, input, 480);
        const auto end = 4800 + static_cast<size_t>(engine->tailSamples());
        REQUIRE(end < output[0].size());
        CHECK(largestDifference(output, constant(96000, 0, 0), end) < 1e-6f);
    }
    auto d = crossover("", {0, 1, 2});
    d.nodes = replaceAll(d.nodes, R"("bypass":null)", R"("bypass":{"const":true})");
    const auto input = noise(2000);
    CHECK(largestDifference(render(d, input), input) == 0);
}

namespace {

// One oversample or feedback node around the given nodes.
Document around(const std::string& type, const std::string& settings, const std::string& nodes,
                const std::string& edges, const std::string& parameters = "") {
    auto d = chain(type, settings + (settings.empty() ? "" : ",") + R"("subgraph":{"const":"body"})", parameters);
    d.subgraphs = subgraph("body", nodes, edges);
    return d;
}

Document echo(const std::string& settings, const std::string& samples, const std::string& parameters = "") {
    return around("feedback", settings, node("d", "delaySamples", R"("samples":)" + samples),
                  edge("sub_in:out", "d:in") + "," + edge("d:out", "sub_out:in"), parameters);
}

}  // namespace

TEST_CASE("oversample by 1 runs its subgraph as it is") {
    const auto d = around("oversample", R"("factor":{"const":"1"})", "", edge("sub_in:out", "sub_out:in"));
    const auto engine = makeEngine(d);
    engine->activate(48000, 64);
    CHECK(engine->latencySamples() == 0);
    const auto input = noise(2000);
    CHECK(largestDifference(run(*engine, input, 64), input) == 0);
}

TEST_CASE("oversample keeps the passband and reports its latency") {
    for (const char* filter : {"minimum", "linear"})
        for (const char* factor : {"2", "4", "8", "16"})
            for (const bool delayInside : {false, true}) {
                CAPTURE(filter);
                CAPTURE(factor);
                CAPTURE(delayInside);
                const auto settings = R"("factor":{"const":")" + std::string(factor) + R"("},"filter":{"const":")" + filter + "\"}";
                const auto d = around("oversample", settings,
                                      delayInside ? node("d", "delaySamples", reportedDelay) : node("d", "gain"),
                                      edge("sub_in:out", "d:in") + "," + edge("d:out", "sub_out:in"));
                const auto engine = makeEngine(d);
                engine->activate(48000, 512);
                CHECK(engine->latencySamples() > 0);
                const auto expected = std::polar(1.0, -2 * std::numbers::pi * 100 * engine->latencySamples() / 48000);
                CHECK(std::abs(response(d, 100) - expected) < 0.005);
                CHECK(std::fabs(20 * std::log10(std::abs(response(d, 21500)))) < 0.05);
            }
}

TEST_CASE("feedback repeats after exactly the delay inside it") {
    const auto time = R"({"id":"time","hostId":)" + std::to_string(hashHostId("time")) +
                      R"(,"type":"int","name":"P","group":null,"unit":"samples","min":40,"max":100,"default":100,)"
                      R"("automatable":true,"flags":[]})";
    const Document cases[] = {echo(R"("amount":{"const":-50})", R"({"const":100})"),
                              echo(R"("amount":{"const":-50})", R"({"param":"time"})", time)};
    for (const auto& d : cases) {
        const auto engine = makeEngine(d);
        // The delay may only be shortened once, however often the engine is activated.
        for (const int size : {512, 7}) {
            CAPTURE(size);
            engine->activate(48000, size);
            CHECK(engine->latencySamples() == 0);
            auto expected = constant(450, 0, 0);
            for (auto& channel : expected) {
                channel[100] = 1;
                channel[200] = -0.5f;
                channel[300] = 0.25f;
                channel[400] = -0.125f;
            }
            CHECK(largestDifference(run(*engine, impulse(450), size), expected) < 1e-6f);
            engine->deactivate();
        }
    }
}

TEST_CASE("the feedback limiter keeps a loop at 100 % from growing") {
    const auto peak = [](const char* limit) {
        const auto out = render(echo(R"("amount":{"const":100},"limit":{"const":)" + std::string(limit) + "}", R"({"const":100})"),
                                constant(48000, 0.5f, 0.5f));
        return *std::max_element(out[0].begin(), out[0].end());
    };
    CHECK(peak("true") > 2);
    CHECK(peak("true") <= 3.5f);
    CHECK(peak("false") > 100);
}

TEST_CASE("feedback does not fall asleep while a long delay inside still holds sound") {
    const auto out = render(echo(R"("amount":{"const":50})", R"({"const":96000})"), impulse(200000));
    CHECK(out[0][96000] == doctest::Approx(1));
    CHECK(out[0][192000] == doctest::Approx(0.5));
}

TEST_CASE("nested structure nodes do not depend on the buffer size") {
    for (const char* filter : {"minimum", "linear"}) {
        auto d = around("oversample", R"("factor":{"const":"4"},"filter":{"const":")" + std::string(filter) + "\"}",
                        node("tone", "filter", R"("type":{"param":"shape"},"frequency":{"param":"tone"},"gain":{"const":6})") + "," +
                            node("loop", "feedback", R"("amount":{"param":"amount"},"limit":{"param":"limit"},"subgraph":{"const":"inner"})"),
                        edge("sub_in:out", "tone:in") + "," + edge("tone:out", "loop:in") + "," + edge("loop:out", "sub_out:in") + "," +
                            edge("tone:out", "sub_out:in"),
                        floatParam("tone", "Hz", "200", "9000") + "," + floatParam("amount", "%", "-80", "80") + "," +
                            floatParam("level", "dB", "-60", "0") + "," + boolParam("limit", true) + "," + boolParam("off", true) + "," +
                            choiceParam("shape", R"("lowpass","peak")", "lowpass"));
        d.subgraphs += "," + subgraph("inner",
                                      node("wait", "delaySamples", R"("samples":{"const":333})") + "," +
                                          replaceAll(node("quiet", "gain", R"("db":{"param":"level"})"), R"("bypass":null)", R"("bypass":{"param":"off"})"),
                                      edge("sub_in:out", "wait:in") + "," + edge("wait:out", "quiet:in") + "," + edge("quiet:out", "sub_out:in"));
        const std::vector<Event> events{{101, "tone", 500}, {1003, "amount", -70}, {2000, "off", 1}, {2500, "level", -6},
                                        {3001, "off", 0}, {4000, "limit", 1}, {4100, "shape", 1}, {5003, "tone", 4000}, {6000, "amount", 60}};
        const auto input = noise(10000);
        for (const double sampleRate : {44100.0, 96000.0}) {
            const auto expected = render(d, input, 512, events, sampleRate);
            CHECK(largestDifference(expected, constant(10000, 0, 0)) > 0.1f);
            for (const int size : {1, 37, 4096}) {
                CAPTURE(filter);
                CAPTURE(sampleRate);
                CAPTURE(size);
                CHECK(largestDifference(render(d, input, size, events, sampleRate), expected) < 1e-5f);
            }
        }
    }
}

TEST_CASE("fast decibel conversions stay within 0.01 dB") {
    float worst = 0;
    for (float db = -190; db <= 60; db += 0.0137f) {
        const auto level = static_cast<float>(std::pow(10.0, db / 20.0));
        worst = std::max({worst, std::fabs(toDecibels(level) - db),
                          static_cast<float>(std::fabs(20 * std::log10(static_cast<double>(fromDecibels(db))) - db))});
    }
    CHECK(worst < 0.01f);
    CHECK(fromDecibels(0) == 1);
    CHECK(toDecibels(0) == doctest::Approx(-200));
}

namespace {

// The left and right output level in dB after a second of constant input.
std::array<double, 2> settled(const Document& d, float left = 1, float right = 1) {
    const auto out = render(d, constant(48000, left, right));
    return {20 * std::log10(std::fabs(out[0].back()) + 1e-12), 20 * std::log10(std::fabs(out[1].back()) + 1e-12)};
}

// The block's sidechain gets the input, changed by `db`.
Document withKey(const std::string& type, const std::string& settings, const std::string& db) {
    auto d = chain(type, settings);
    d.nodes += "," + node("key", "gain", R"("db":{"const":)" + db + "}");
    d.edges += "," + edge("input_main:out", "key:in") + "," + edge("key:out", "n:sidechain");
    return d;
}

}  // namespace

TEST_CASE("compressor follows its curve") {
    const std::string hard = R"("threshold":{"const":-20},"knee":{"const":0},"release":{"const":20})";
    const auto level = [&](const std::string& more, float input = 1) { return settled(chain("compressor", hard + more), input, input)[0]; };
    CHECK(level("") == doctest::Approx(-15).epsilon(0.002));
    CHECK(level("", 0.05f) == doctest::Approx(20 * std::log10(0.05)).epsilon(0.0001));  // Below the threshold.
    CHECK(level(R"(,"detector":{"const":"rms"})") == doctest::Approx(-15).epsilon(0.002));
    CHECK(level(R"(,"makeup":{"const":6})") == doctest::Approx(-9).epsilon(0.002));
    CHECK(std::fabs(level(R"(,"autoMakeup":{"const":true})")) < 0.02);
    CHECK(level(R"(,"autoRelease":{"const":true})") == doctest::Approx(-15).epsilon(0.002));
    CHECK(level(R"(,"topology":{"const":"feedback"})") == doctest::Approx(-15 / 1.75).epsilon(0.002));
    // In the middle of a 12 dB knee, the reduction is slope * knee / 8.
    CHECK(settled(chain("compressor", R"("threshold":{"const":-20},"knee":{"const":12})"), 0.1f, 0.1f)[0] ==
          doctest::Approx(-20 - 0.75 * 12 / 8).epsilon(0.002));
}

TEST_CASE("compressor reaches 63 % of the reduction in its attack time") {
    const auto out = render(chain("compressor", R"("threshold":{"const":-20},"knee":{"const":0},"attack":{"const":10})"),
                            constant(2000, 1, 1));
    CHECK(20 * std::log10(out[0][479]) == doctest::Approx(-15 * (1 - std::exp(-1))).epsilon(0.002));
}

TEST_CASE("compressor links channels, uses its sidechain and looks ahead") {
    const std::string hard = R"("threshold":{"const":-20},"knee":{"const":0})";
    const auto linked = settled(chain("compressor", hard), 1, 0.05f);
    CHECK(linked[1] == doctest::Approx(20 * std::log10(0.05) - 15).epsilon(0.002));
    const auto apart = settled(chain("compressor", hard + R"(,"stereoLink":{"const":0})"), 1, 0.05f);
    CHECK(apart[0] == doctest::Approx(-15).epsilon(0.002));
    CHECK(apart[1] == doctest::Approx(20 * std::log10(0.05)).epsilon(0.0001));

    CHECK(settled(withKey("compressor", hard, "-10"))[0] == doctest::Approx(-7.5).epsilon(0.002));
    CHECK(std::fabs(settled(withKey("compressor", hard, "-120"))[0]) < 0.001);  // Connected but silent.

    const auto engine = makeEngine(chain("compressor", hard + R"(,"lookahead":{"const":"5"},"attack":{"const":0.1})"));
    engine->activate(48000, 128);
    CHECK(engine->latencySamples() == 240);
    const auto out = run(*engine, constant(2000, 1, 1), 128);
    CHECK(out[0][239] == 0);
    CHECK(20 * std::log10(out[0][240]) == doctest::Approx(-15).epsilon(0.002));  // Already turned down.
}

TEST_CASE("gate opens, holds and closes") {
    const std::string settings = R"("threshold":{"const":-20},"hysteresis":{"const":6},"release":{"const":5},"hold":{"const":10})";
    CHECK(settled(chain("gate", settings), 0.2f, 0.2f)[0] == doctest::Approx(20 * std::log10(0.2)).epsilon(0.001));
    CHECK(settled(chain("gate", settings), 0.07f, 0.07f)[0] < -200);
    CHECK(settled(chain("gate", settings + R"(,"range":{"const":-12})"), 0.05f, 0.05f)[0] ==
          doctest::Approx(20 * std::log10(0.05) - 12).epsilon(0.001));
    CHECK(settled(chain("gate", settings + R"(,"range":{"const":-12},"mode":{"const":"duck"})"))[0] ==
          doctest::Approx(-12).epsilon(0.001));
    CHECK(settled(withKey("gate", settings, "-40"))[0] < -200);

    auto input = constant(12000, 0.2f, 0.2f);
    for (auto& channel : input) {
        std::fill(channel.begin() + 4000, channel.begin() + 8000, 0.07f);  // Within the hysteresis.
        std::fill(channel.begin() + 8000, channel.end(), 0.02f);
    }
    const auto out = render(chain("gate", settings), input);
    CHECK(out[0][7999] == doctest::Approx(0.07).epsilon(0.001));
    CHECK(out[0][8470] == doctest::Approx(0.02).epsilon(0.001));
    CHECK(out[0][8700] < 0.01f);
    CHECK(out[0][11999] == 0);
}

namespace {

Stereo scaled(Stereo audio, float factor) {
    for (auto& channel : audio)
        for (auto& sample : channel) sample *= factor;
    return audio;
}

float loudest(const Stereo& audio, size_t from = 0) {
    return largestDifference(audio, constant(static_cast<int>(audio[0].size()), 0, 0), from);
}

}  // namespace

TEST_CASE("limiter keeps samples under the ceiling and leaves quiet sound alone") {
    const auto ceiling = static_cast<float>(std::pow(10.0, -1 / 20.0));
    const auto loud = scaled(noise(48000), 8 / loudest(noise(48000)));
    const auto quiet = scaled(loud, 0.05f);
    for (const char* time : {"1", "2", "5", "10"})
        for (const char* link : {"0", "50", "100"}) {
            CAPTURE(time);
            CAPTURE(link);
            const auto d = chain("limiter", R"("ceiling":{"const":-1},"release":{"const":5},"lookahead":{"const":")" + std::string(time) +
                                                R"("},"stereoLink":{"const":)" + link + "}");
            const auto out = render(d, loud);
            CHECK(loudest(out) <= ceiling * 1.000001f);
            CHECK(loudest(out) > ceiling * 0.5f);
            CHECK(largestDifference(render(d, quiet), delayed(quiet, 48 * std::stoi(time))) < 1e-6f);
        }
}

TEST_CASE("limiter turns down before a peak instead of clipping it") {
    // A step to twice the ceiling: the output rises to the ceiling and never bends sharply.
    auto input = constant(4000, 0.5f, 0.5f);
    for (auto& channel : input) std::fill(channel.begin() + 2000, channel.end(), 2.0f);
    const auto out = render(chain("limiter", R"("ceiling":{"const":0})"), input);
    CHECK(out[0][1990] == doctest::Approx(0.5));
    CHECK(out[0][2095] == doctest::Approx(0.25).epsilon(0.03));  // The last sample before the step.
    CHECK(out[0][2096] == doctest::Approx(1).epsilon(0.0001));
    CHECK(out[0][3999] == doctest::Approx(1).epsilon(0.0001));
}

TEST_CASE("limiter holds true peaks within 0.1 dB of the ceiling") {
    const std::string settings = R"("ceiling":{"const":-6},"truePeak":{"const":true})";
    const auto engine = makeEngine(chain("limiter", settings));
    engine->activate(48000, 128);
    CHECK(engine->latencySamples() == 96 + 17);
    // The amplitude of a steady sine is its true peak, wherever the samples fall.
    for (const double turns : {0.02, 0.125, 0.25, 0.3333, 0.4, 0.45})
        for (const double phase : {0.0, 0.06, 0.125}) {
            CAPTURE(turns);
            CAPTURE(phase);
            const auto out = render(chain("limiter", settings), sine(48000, turns, 1, phase));
            const double db = 20 * std::log10(amplitudeAt(out[0], turns));
            CHECK(db < -5.9);
            CHECK(db > -6.3);
        }
}

TEST_CASE("transient shapes attacks and sustain whatever the level") {
    auto burst = sine(24000, 0.02, 0.5);
    for (auto& channel : burst)
        for (size_t i = 0; i < channel.size(); ++i)
            channel[i] *= i < 4800 ? 0.0f : static_cast<float>(std::exp(-static_cast<double>(i - 4800) / 4800));
    CHECK(largestDifference(render(chain("transient", ""), burst), burst) < 1e-6f);

    const auto energy = [](const Stereo& audio, size_t from, size_t to) {
        double sum = 0;
        for (size_t i = from; i < to; ++i) sum += static_cast<double>(audio[0][i]) * static_cast<double>(audio[0][i]);
        return 10 * std::log10(sum);
    };
    const auto change = [&](const std::string& settings, size_t from, size_t to) {
        return energy(render(chain("transient", settings), burst), from, to) - energy(burst, from, to);
    };
    const std::string attack = R"("attack":{"const":100})", sustain = R"("sustain":{"const":100})";
    CHECK(change(attack, 4800, 5000) > 4);
    CHECK(change(R"("attack":{"const":-100})", 4800, 5000) < -4);
    CHECK(std::fabs(change(attack, 14000, 20000)) < 0.5);
    CHECK(change(sustain, 14000, 20000) > 4);
    CHECK(change(R"("sustain":{"const":-100})", 14000, 20000) < -4);
    CHECK(std::fabs(change(sustain, 4800, 5000)) < 0.5);

    const auto d = chain("transient", attack + "," + sustain);
    CHECK(largestDifference(scaled(render(d, scaled(burst, 0.01f)), 100), render(d, burst)) < 0.01f);
}

TEST_CASE("dynamicEq changes a band by its range once the threshold is passed") {
    const double turns = 1000.0 / 48000;
    const auto change = [&](const Document& d, double amplitude, double at) {
        return 20 * std::log10(amplitudeAt(render(d, sine(48000, at, amplitude))[0], at) / amplitude);
    };
    const std::string band = R"("bands":{"const":1},"band1Frequency":{"const":1000},"band1Threshold":{"const":-40})";
    const auto cut = chain("dynamicEq", band);
    CHECK(std::fabs(change(cut, 0.5, turns) + 6) < 0.05);
    CHECK(std::fabs(change(cut, 0.001, turns)) < 0.02);        // Below the threshold.
    CHECK(std::fabs(change(cut, 0.5, turns / 50)) < 0.1);       // Outside the band.
    CHECK(std::fabs(change(chain("dynamicEq", band + R"(,"band1Range":{"const":6})"), 0.5, turns) - 6) < 0.05);
    CHECK(std::fabs(change(chain("dynamicEq", band + R"(,"band1Gain":{"const":4})"), 0.5, turns) + 2) < 0.05);
    // The RMS of the sine is 4 dB over the threshold, and a ratio of 4 takes off three quarters of it.
    CHECK(std::fabs(change(cut, std::numbers::sqrt2 * std::pow(10.0, -36 / 20.0), turns) + 3) < 0.05);
    CHECK(std::fabs(change(withKey("dynamicEq", band, "-120"), 0.5, turns)) < 0.02);

    // Without a link, only the loud channel changes.
    auto input = sine(48000, turns, 0.5);
    for (auto& sample : input[1]) sample *= 0.002f;
    const auto apart = render(chain("dynamicEq", band + R"(,"stereoLink":{"const":0})"), input);
    CHECK(std::fabs(20 * std::log10(amplitudeAt(apart[0], turns) / 0.5) + 6) < 0.05);
    CHECK(std::fabs(20 * std::log10(amplitudeAt(apart[1], turns) / 0.001)) < 0.05);
    const auto linked = render(cut, input);
    CHECK(std::fabs(20 * std::log10(amplitudeAt(linked[1], turns) / 0.001) + 6) < 0.05);
}

TEST_CASE("moving limiter, transient and dynamicEq settings do not depend on the buffer size") {
    auto d = chain("dynamicEq",
                   R"("bands":{"const":2},"band1Threshold":{"param":"level"},"band1Frequency":{"param":"cut"},"band1Enabled":{"param":"flag"},)"
                   R"("band2Enabled":{"const":true},"band2Type":{"const":"highshelf"},"band2Attack":{"param":"time"},"band2Range":{"const":9},)"
                   R"("stereoLink":{"param":"link"},"lookahead":{"const":"1"})",
                   floatParam("level", "dB", "-60", "0") + "," + floatParam("top", "dB", "-30", "0") + "," +
                       floatParam("time", "ms", "1", "50") + "," + floatParam("cut", "Hz", "20", "5000") + "," +
                       floatParam("link", "%", "0", "100") + "," + floatParam("amount", "%", "-100", "100") + "," + boolParam("flag", true));
    d.nodes += "," + node("t", "transient", R"("attack":{"param":"amount"},"sustain":{"const":50},"speed":{"param":"time"},"stereoLink":{"param":"link"})");
    d.nodes += "," + node("l", "limiter", R"("ceiling":{"param":"top"},"release":{"param":"time"},"truePeak":{"const":true},"stereoLink":{"param":"link"})");
    d.edges = edge("input_main:out", "n:in") + "," + edge("n:out", "t:in") + "," + edge("t:out", "l:in") + "," + edge("l:out", "output_main:in");
    const std::vector<Event> events{{101, "level", -30}, {900, "flag", 1}, {1003, "top", -20}, {2001, "cut", 300}, {3000, "time", 5}, {3500, "link", 20},
                                    {4500, "amount", -40}, {5001, "top", -6}, {6000, "link", 100}, {7000, "flag", 0}, {8000, "level", -10}, {9001, "flag", 1}};
    const auto input = noise(12000);
    for (const double sampleRate : {44100.0, 96000.0}) {
        const auto expected = render(d, input, 512, events, sampleRate);
        CHECK(loudest(expected) > 0.05f);
        for (const int size : {1, 37, 4096}) {
            CAPTURE(sampleRate);
            CAPTURE(size);
            CHECK(largestDifference(render(d, input, size, events, sampleRate), expected) < 1e-5f);
        }
    }
}

TEST_CASE("moving dynamics settings do not depend on the buffer size") {
    auto d = chain("compressor",
                   R"("threshold":{"param":"level"},"attack":{"param":"time"},"release":{"param":"time"},"detectorLowCut":{"param":"cut"},)"
                   R"("topology":{"param":"way"},"detector":{"param":"measure"},"autoRelease":{"param":"flag"},"autoMakeup":{"param":"flag"},)"
                   R"("stereoLink":{"param":"link"},"lookahead":{"const":"1"})",
                   floatParam("level", "dB", "-60", "0") + "," + floatParam("time", "ms", "1", "50") + "," +
                       floatParam("cut", "Hz", "20", "500") + "," + floatParam("link", "%", "0", "100") + "," + boolParam("flag", true) + "," +
                       choiceParam("way", R"("feedforward","feedback")", "feedforward") + "," +
                       choiceParam("measure", R"("peak","rms")", "peak") + "," + choiceParam("mode", R"("gate","duck")", "gate"));
    d.nodes += "," + node("g", "gate", R"("threshold":{"param":"level"},"range":{"const":-20},"release":{"param":"time"},"hold":{"const":2},"mode":{"param":"mode"})");
    d.edges = edge("input_main:out", "n:in") + "," + edge("n:out", "g:in") + "," + edge("input_main:out", "g:sidechain") + "," + edge("g:out", "output_main:in");
    const std::vector<Event> events{{101, "level", -30}, {1003, "way", 1}, {1500, "flag", 1}, {2001, "cut", 20}, {3000, "time", 5}, {3500, "link", 20},
                                    {4000, "measure", 1}, {5001, "way", 0}, {5500, "mode", 1}, {6000, "cut", 300}, {7000, "flag", 0}, {8000, "level", -10}, {9001, "mode", 0}};
    const auto input = noise(12000);
    for (const double sampleRate : {44100.0, 96000.0}) {
        const auto expected = render(d, input, 512, events, sampleRate);
        CHECK(largestDifference(expected, constant(12000, 0, 0)) > 0.05f);
        for (const int size : {1, 37, 4096}) {
            CAPTURE(sampleRate);
            CAPTURE(size);
            CHECK(largestDifference(render(d, input, size, events, sampleRate), expected) < 1e-5f);
        }
    }
}

TEST_CASE("fast tanh stays within 1e-4") {
    double worst = 0;
    for (double x = -20; x <= 20; x += 0.001)
        worst = std::max(worst, std::fabs(static_cast<double>(fastTanh(static_cast<float>(x))) - std::tanh(x)));
    CHECK(worst < 1e-4);
}

TEST_CASE("saturator curves") {
    const auto shaped = [](const std::string& curve, float input, const std::string& more = R"(,"drive":{"const":0})") {
        const auto d = chain("saturator", R"("curve":{"const":")" + curve + "\"}" + more);
        return static_cast<double>(render(d, constant(4800, input, input))[0].back());
    };
    CHECK(shaped("tanh", 1) == doctest::Approx(std::tanh(1.0)).epsilon(0.0002));
    CHECK(shaped("tape", 1) == doctest::Approx(0.5).epsilon(0.0001));
    CHECK(shaped("tube", 1) == doctest::Approx(std::tanh(1.0)).epsilon(0.0002));
    CHECK(shaped("tube", -1) == doctest::Approx(-1 / 1.5).epsilon(0.0001));
    CHECK(shaped("hardClip", 3) == doctest::Approx(1));
    CHECK(shaped("hardClip", -0.5f) == doctest::Approx(-0.5));
    CHECK(shaped("fold", 0.5f) == doctest::Approx(0.5));
    CHECK(shaped("fold", 1.5f) == doctest::Approx(0.5));
    CHECK(shaped("fold", -3.5f) == doctest::Approx(0.5));

    // The compensation takes the drive back off, so quiet sound keeps its level.
    const std::string driven = R"(,"drive":{"const":20})";
    CHECK(shaped("tanh", 0.001f, driven) == doctest::Approx(0.001).epsilon(0.001));
    CHECK(shaped("tanh", 0.001f, driven + R"(,"compensate":{"const":false})") == doctest::Approx(0.01).epsilon(0.001));
    CHECK(shaped("hardClip", 1, driven + R"(,"compensate":{"const":false},"output":{"const":-20})") == doctest::Approx(0.1));
}

TEST_CASE("saturator bias adds even harmonics but no offset") {
    const auto input = sine(96000, 0.01, 0.5);
    const auto plain = render(chain("saturator", ""), input);
    const auto biased = render(chain("saturator", R"("bias":{"const":50})"), input);
    CHECK(amplitudeAt(plain[0], 0.02) < 1e-4);
    CHECK(amplitudeAt(biased[0], 0.02) > 0.01);
    CHECK(amplitudeAt(biased[0], 0) / 2 < 1e-3);  // The mean.
    CHECK(loudest(render(chain("saturator", R"("bias":{"const":50})"), constant(4800, 0, 0))) == 0);
}

TEST_CASE("waveshaper follows its table") {
    const auto input = noise(4800);
    CHECK(largestDifference(render(chain("waveshaper", ""), input), input) < 1e-6f);
    auto expected = input;
    for (auto& channel : expected)
        for (auto& sample : channel) sample = std::fabs(sample);
    CHECK(largestDifference(render(chain("waveshaper", R"("table":{"const":[1,0,1]})"), input), expected) < 1e-6f);
    // Beyond the ends the last value stays.
    CHECK(render(chain("waveshaper", R"("table":{"const":[-0.5,0,2]})"), constant(100, 3, -3))[0][99] == doctest::Approx(2));
    CHECK(render(chain("waveshaper", R"("table":{"const":[-0.5,0,2]})"), constant(100, 3, -3))[1][99] == doctest::Approx(-0.5));
    // The block has no tail, so silence stays silent even when the table does not map 0 to 0.
    auto stopping = constant(48000, 0, 0);
    for (auto& channel : stopping) std::fill_n(channel.begin(), 1000, 0.5f);
    const auto offset = render(chain("waveshaper", R"("table":{"const":[0.25,0.25]})"), stopping);
    CHECK(offset[0][999] == doctest::Approx(0.25));
    CHECK(offset[0].back() == 0);
}

TEST_CASE("bitcrusher rounds, holds and dithers") {
    const auto input = noise(4800);
    CHECK(largestDifference(render(chain("bitcrusher", ""), input), input) == 0);
    CHECK(render(chain("bitcrusher", R"("bits":{"const":2})"), constant(100, 0.3f, -0.2f))[0][99] == doctest::Approx(0.5));
    CHECK(render(chain("bitcrusher", R"("bits":{"const":2})"), constant(100, 0.3f, -0.2f))[1][99] == doctest::Approx(0));
    CHECK(render(chain("bitcrusher", R"("bits":{"const":2},"mix":{"const":50})"), constant(100, 0.3f, 0.3f))[0][99] == doctest::Approx(0.4));

    auto held = input;
    for (size_t c = 0; c < 2; ++c)
        for (size_t i = 0; i < held[c].size(); ++i) held[c][i] = input[c][i - i % 4];
    CHECK(largestDifference(render(chain("bitcrusher", R"("rate":{"const":12000})"), input), held) < 1e-6f);

    // Dither turns the rounding error into noise around the right value.
    const auto mean = [](const std::string& dither) {
        const auto out = render(chain("bitcrusher", R"("bits":{"const":8},"dither":{"const":)" + dither + "}"), constant(48000, 0.3f, 0.3f));
        double sum = 0;
        for (const float sample : out[0]) sum += static_cast<double>(sample);
        return sum / 48000;
    };
    CHECK(std::fabs(mean("false") - 0.3) > 1e-3);
    CHECK(std::fabs(mean("true") - 0.3) < 2e-4);
}

TEST_CASE("moving distortion settings do not depend on the buffer size") {
    const auto parameters =
        floatParam("drive", "dB", "0", "30") + "," + floatParam("bias", "%", "-100", "100") + "," +
        choiceParam("curve", R"("tanh","tape","tube","hardClip","fold")", "tape") + "," + boolParam("flag", true) + "," +
        replaceAll(floatParam("bits", "none", "2", "24"), R"("none")", "null") + "," + floatParam("rate", "Hz", "1000", "192000") + "," +
        floatParam("mix", "%", "0", "100");
    const auto nodes =
        node("s", "saturator", R"("drive":{"param":"drive"},"bias":{"param":"bias"},"curve":{"param":"curve"},"compensate":{"param":"flag"})") + "," +
        node("w", "waveshaper", R"("table":{"const":[-1,-0.2,0,0.7,0.8]},"output":{"const":3})") + "," +
        node("b", "bitcrusher", R"("bits":{"param":"bits"},"rate":{"param":"rate"},"dither":{"param":"flag"},"mix":{"param":"mix"})");
    const auto edges = edge("sub_in:out", "s:in") + "," + edge("s:out", "w:in") + "," + edge("w:out", "b:in") + "," + edge("b:out", "sub_out:in");
    const std::vector<Event> events{{101, "drive", 12}, {900, "curve", 0}, {1000, "curve", 4}, {1503, "bias", 0}, {2500, "flag", 1}, {3001, "bits", 6},
                                    {4000, "rate", 9000}, {5000, "mix", 60}, {5500, "bias", 40}, {6100, "curve", 1}, {7000, "flag", 0},
                                    {8000, "rate", 192000}, {8500, "bits", 24}, {9001, "curve", 2}};
    const auto input = noise(12000);
    for (const char* factor : {"1", "4"})
        for (const double sampleRate : {44100.0, 96000.0}) {
            const auto d = around("oversample", R"("factor":{"const":")" + std::string(factor) + "\"}", nodes, edges, parameters);
            const auto expected = render(d, input, 512, events, sampleRate);
            CHECK(loudest(expected) > 0.05f);
            for (const int size : {1, 37, 4096}) {
                CAPTURE(factor);
                CAPTURE(sampleRate);
                CAPTURE(size);
                CHECK(largestDifference(render(d, input, size, events, sampleRate), expected) < 1e-5f);
            }
        }
}

TEST_CASE("delay modes send the echoes where they belong") {
    const std::string wet = R"("time":{"const":10},"feedback":{"const":50},"mix":{"const":100})";
    auto left = impulse(3000);
    left[1][0] = 0;

    const auto stereo = render(chain("delay", wet), left);
    CHECK(stereo[0][0] == 0);
    CHECK(stereo[0][480] == doctest::Approx(1));
    CHECK(stereo[0][960] == doctest::Approx(0.5));
    CHECK(stereo[0][1440] == doctest::Approx(0.25));
    CHECK(loudest({stereo[1], stereo[1]}) == 0);

    const auto pingPong = render(chain("delay", wet + R"(,"mode":{"const":"pingPong"})"), left);
    CHECK(pingPong[0][480] == doctest::Approx(0.5));
    CHECK(pingPong[1][480] == 0);
    CHECK(pingPong[1][960] == doctest::Approx(0.25));
    CHECK(pingPong[0][960] == 0);
    CHECK(pingPong[0][1440] == doctest::Approx(0.125));

    const auto mono = render(chain("delay", wet + R"(,"mode":{"const":"mono"})"), left);
    CHECK(mono[0][480] == doctest::Approx(0.5));
    CHECK(mono[0][960] == doctest::Approx(0.25));
    CHECK(largestDifference(mono, {mono[0], mono[0]}) == 0);

    const auto apart = render(chain("delay", wet + R"(,"link":{"const":false},"timeRight":{"const":15})"), impulse(3000));
    CHECK(apart[0][480] == doctest::Approx(1));
    CHECK(apart[1][480] == 0);
    CHECK(apart[1][720] == doctest::Approx(1));
}

TEST_CASE("delay follows the tempo and blends with the input") {
    // A sixteenth at 120 BPM lasts 125 ms.
    const auto out = render(chain("delay", R"("time":{"beats":"1/16"},"mix":{"const":25})"), impulse(8000));
    CHECK(out[0][0] == doctest::Approx(0.75));
    CHECK(out[0][6000] == doctest::Approx(0.25));
}

TEST_CASE("delay filters its echoes") {
    const std::string wet = R"("time":{"const":10},"feedback":{"const":0},"mix":{"const":100})";
    const auto level = [&](const std::string& more, double hz) { return std::abs(response(chain("delay", wet + more), hz)); };
    CHECK(level("", 50) == doctest::Approx(1).epsilon(0.001));
    CHECK(level("", 15000) == doctest::Approx(1).epsilon(0.001));
    const std::string low = R"(,"lowCut":{"const":500})", high = R"(,"highCut":{"const":2000})";
    CHECK(level(low, 500) == doctest::Approx(std::sqrt(0.5)).epsilon(0.01));
    CHECK(level(low, 50) < 0.11);
    CHECK(level(high, 2000) == doctest::Approx(std::sqrt(0.5)).epsilon(0.05));
    CHECK(level(high, 15000) < 0.2);
}

TEST_CASE("delay reaches a new time without a click") {
    const auto input = sine(192000, 1.0 / 4800, 0.5);
    for (const char* smoothing : {"interpolate", "crossfade", "pitch"}) {
        CAPTURE(smoothing);
        const auto d = chain("delay",
                             R"("time":{"param":"time"},"feedback":{"const":0},"mix":{"const":100},"smoothing":{"const":")" +
                                 std::string(smoothing) + "\"}",
                             floatParam("time", "ms", "5", "20"));
        const auto out = render(d, input, 100, {{24000, "time", 10}});
        CHECK(largestStep(out[0]) < 0.002f);
        CHECK(out[0][23000] == doctest::Approx(input[0][23000 - 960]));
        CHECK(largestDifference(out, delayed(input, 480), 180000) < 1e-4f);
    }
}

TEST_CASE("delay wow and flutter bend the pitch within their depth") {
    // On a ramp the output shows the delay itself.
    auto ramp = constant(192000, 0, 0);
    for (auto& channel : ramp)
        for (size_t i = 0; i < channel.size(); ++i) channel[i] = static_cast<float>(i) / 192000;
    const auto range = [&](const std::string& settings) {
        const auto out = render(chain("delay", R"("time":{"const":20},"feedback":{"const":0},"mix":{"const":100},)" + settings), ramp);
        double least = 1e9, most = -1e9;
        for (size_t i = 4800; i < out[0].size(); ++i) {
            const double delay = static_cast<double>(i) - static_cast<double>(out[0][i]) * 192000;
            least = std::min(least, delay);
            most = std::max(most, delay);
        }
        return std::pair{least - 960, most - 960};
    };
    const auto [flutterLeast, flutterMost] = range(R"("flutter":{"const":100})");
    CHECK(flutterLeast == doctest::Approx(-24).epsilon(0.02));
    CHECK(flutterMost == doctest::Approx(24).epsilon(0.02));
    const auto [wowLeast, wowMost] = range(R"("wow":{"const":100})");
    CHECK(wowLeast >= -240.1);
    CHECK(wowMost <= 240.1);
    CHECK(wowMost - wowLeast > 48);
}

TEST_CASE("delay stays bounded with more than 100 % feedback") {
    const auto out = render(chain("delay", R"("time":{"const":5},"feedback":{"const":110},"mix":{"const":100})"), noise(192000));
    CHECK(loudest(out) > 1);
    CHECK(loudest(out) <= 3);
}

TEST_CASE("the delay is silent after its tail") {
    for (const char* settings : {R"("time":{"const":5},"feedback":{"const":90})", R"("time":{"const":20},"feedback":{"const":0})",
                                 R"("time":{"const":1},"feedback":{"const":80},"highCut":{"const":1000})",
                                 R"("time":{"const":5},"feedback":{"const":70},"lowCut":{"const":100})",
                                 R"("time":{"const":5},"feedback":{"const":70},"wow":{"const":100},"flutter":{"const":100})",
                                 R"("time":{"const":5},"timeRight":{"const":30},"link":{"const":false},"mode":{"const":"pingPong"})"}) {
        CAPTURE(settings);
        const auto engine = makeEngine(chain("delay", settings));
        engine->activate(48000, 480);
        const auto tail = static_cast<size_t>(engine->tailSamples());
        const auto output = run(*engine, impulse(static_cast<int>(tail) + 4800), 480);
        CHECK(loudest(output, tail + 1) <= 1.01e-6f);
    }
    const auto endless = makeEngine(chain("delay", R"("feedback":{"const":100})"));
    endless->activate(48000, 480);
    CHECK(endless->tailSamples() == std::numeric_limits<int64_t>::max());
}

TEST_CASE("moving delay settings do not depend on the buffer size") {
    const auto parameters =
        floatParam("time", "ms", "1", "40") + "," + floatParam("right", "ms", "1", "30") + "," + floatParam("amount", "%", "0", "100") + "," +
        floatParam("low", "Hz", "20", "2000") + "," + floatParam("high", "Hz", "1000", "20000") + "," + boolParam("flag", true) + "," +
        choiceParam("mode", R"("stereo","pingPong","mono")", "stereo") + "," +
        choiceParam("smoothing", R"("interpolate","crossfade","pitch")", "crossfade");
    const auto d = chain("delay",
                         R"("time":{"param":"time"},"timeRight":{"param":"right"},"link":{"param":"flag"},"feedback":{"param":"amount"},)"
                         R"("mode":{"param":"mode"},"lowCut":{"param":"low"},"highCut":{"param":"high"},"saturation":{"param":"amount"},)"
                         R"("limit":{"param":"flag"},"wow":{"param":"amount"},"flutter":{"param":"amount"},)"
                         R"("smoothing":{"param":"smoothing"},"mix":{"const":70})",
                         parameters);
    const std::vector<Event> events{{101, "amount", 60}, {900, "time", 12}, {1503, "low", 20}, {3001, "mode", 1}, {4100, "flag", 1},
                                    {5000, "smoothing", 2}, {5003, "time", 25}, {8000, "high", 3000}, {9001, "right", 5}, {9500, "flag", 0},
                                    {11000, "smoothing", 0}, {11007, "time", 3}, {13000, "mode", 2}, {14001, "low", 300}, {15000, "amount", 0}};
    const auto input = noise(20000);
    for (const double sampleRate : {44100.0, 96000.0}) {
        const auto expected = render(d, input, 512, events, sampleRate);
        CHECK(loudest(expected) > 0.1f);
        CHECK(loudest(expected) < 4);
        for (const int size : {1, 37, 4096}) {
            CAPTURE(sampleRate);
            CAPTURE(size);
            CHECK(largestDifference(render(d, input, size, events, sampleRate), expected) < 1e-5f);
        }
    }
}

TEST_CASE("a tail that gets shorter during silence is not cut off") {
    const auto d = chain("delay", R"("time":{"const":100},"feedback":{"param":"amount"},"mix":{"const":100})",
                         floatParam("amount", "%", "50", "100"));
    const auto out = render(d, impulse(480000), 512, {{240000, "amount", 50}});
    CHECK(out[0][235200] == doctest::Approx(1));
    CHECK(out[0][240000 + 4800 * 5] == doctest::Approx(1.0 / 32).epsilon(0.1));
}

namespace {

const std::vector<std::string> reverbNames{"room", "hall", "plate", "spring"};

std::string reverbSettings(const std::string& name, const std::string& more) {
    return R"("mix":{"const":100},"algorithm":{"const":")" + name + "\"}," + more;
}

// The mean power of both channels, in dB.
double powerIn(const Stereo& audio, size_t from, size_t length) {
    double sum = 0;
    for (const auto& channel : audio)
        for (size_t i = from; i < from + length; ++i)
            sum += static_cast<double>(channel[i]) * static_cast<double>(channel[i]);
    return 10 * std::log10(sum / static_cast<double>(2 * length) + 1e-30);
}

// Noise that stops after `sounding` samples.
Stereo burst(int length, int sounding) {
    auto out = noise(length);
    for (auto& channel : out) std::fill(channel.begin() + sounding, channel.end(), 0.0f);
    return out;
}

}  // namespace

TEST_CASE("reverb falls by 60 dB in its decay time") {
    for (const auto& name : reverbNames)
        for (const char* size : {"0", "100"}) {
            CAPTURE(name);
            CAPTURE(size);
            const auto d = chain("reverb", reverbSettings(name, R"("decay":{"const":2},"damping":{"const":20000},"highCut":{"const":1000},"size":{"const":)" +
                                                                    std::string(size) + "}"));
            const auto out = render(d, burst(144000, 24000));
            const double fall = powerIn(out, 36000, 12000) - powerIn(out, 84000, 12000);  // One second apart.
            CHECK(fall == doctest::Approx(30).epsilon(0.15));
        }
}

TEST_CASE("reverb keeps the level of steady noise and stays bounded") {
    for (const auto& name : reverbNames)
        for (const std::string decay : {"0.1", "2.5", "30"}) {
            CAPTURE(name);
            CAPTURE(decay);
            const auto d = chain("reverb", reverbSettings(name, R"("lowDecay":{"const":200},"decay":{"const":)" + decay + "}"));
            const auto input = noise(480000);
            const auto out = render(d, input);
            const double change = powerIn(out, 384000, 96000) - powerIn(input, 384000, 96000);
            CHECK(change < 6);
            CHECK(change > -15);
            // A constant input is in resonance with the lines, so it builds up much further than noise:
            // at most 2 * sqrt(8) * input gain / (1 - low gain), about 125 for the plate at 30 s.
            CHECK(loudest(render(d, constant(480000, 1, 1))) < 125);
        }
}

TEST_CASE("reverb predelay, mix and width") {
    const auto late = render(chain("reverb", reverbSettings("plate", R"("predelay":{"const":100})")), impulse(48000));
    CHECK(loudest({Channel(late[0].begin(), late[0].begin() + 4800), Channel(late[1].begin(), late[1].begin() + 4800)}) == 0);
    CHECK(loudest(late) > 0.01f);
    CHECK(largestDifference(late, {late[1], late[0]}) > 0.01f);
    const auto narrow = render(chain("reverb", reverbSettings("hall", R"("width":{"const":0})")), noise(48000));
    CHECK(largestDifference(narrow, {narrow[1], narrow[0]}) == 0);
    const auto input = noise(4800);
    CHECK(largestDifference(render(chain("reverb", R"("mix":{"const":0})"), input), input) < 1e-6f);
}

TEST_CASE("reverb freeze holds the sound and lets it go again") {
    for (const auto& name : reverbNames) {
        CAPTURE(name);
        const auto d = chain("reverb", reverbSettings(name, R"("decay":{"const":1},"modulation":{"const":100},"freeze":{"param":"hold"})"),
                             boolParam("hold", true));
        const std::vector<Event> events{{48000, "hold", 1}, {480000, "hold", 0}};
        const auto out = render(d, burst(576000, 48000), 512, events);
        const double held = powerIn(out, 96000, 48000);
        CHECK(held > -40);
        CHECK(std::fabs(powerIn(out, 432000, 48000) - held) < 0.5);
        CHECK(powerIn(out, 480000, 4800) > held - 10);
        CHECK(powerIn(out, 556800, 19200) < held - 50);

        // Nothing gets in while it is frozen.
        auto more = burst(576000, 48000);
        for (auto& channel : more) std::fill(channel.begin() + 60000, channel.begin() + 400000, 0.5f);
        const auto same = render(d, more, 512, events);
        CHECK(std::fabs(powerIn(same, 432000, 48000) - powerIn(out, 432000, 48000)) < 0.01);
    }
}

TEST_CASE("reverb is silent after its tail") {
    for (const auto& name : reverbNames)
        for (const char* more : {R"("decay":{"const":0.1},"size":{"const":0},"diffusion":{"const":100})",
                                 R"("decay":{"const":0.1},"size":{"const":100},"predelay":{"const":200})",
                                 R"("decay":{"const":1},"lowDecay":{"const":200},"lowCut":{"const":50})"}) {
            CAPTURE(name);
            CAPTURE(more);
            const auto engine = makeEngine(chain("reverb", reverbSettings(name, more)));
            engine->activate(48000, 480);
            const auto tail = static_cast<int>(engine->tailSamples());
            const auto out = run(*engine, burst(4800 + tail + 9600, 4800), 480);
            CHECK(loudest(out, static_cast<size_t>(4800 + tail)) <= 1.01e-6f);
        }
}

TEST_CASE("changing the reverb algorithm or size does not click") {
    const auto d = chain("reverb", R"("algorithm":{"param":"kind"},"size":{"param":"size"},"mix":{"const":100})",
                         choiceParam("kind", R"("room","hall","plate","spring")", "hall") + "," + floatParam("size", "%", "0", "100"));
    const auto out = render(d, sine(192000, 1.0 / 480, 0.5), 512,
                            {{48000, "kind", 0}, {72000, "kind", 3}, {96000, "kind", 2}, {120000, "size", 10}});
    CHECK(loudest(out) > 0.05f);
    // A 100 Hz sine of amplitude 1 moves by 0.013 per sample.
    CHECK(largestStep(out[0]) < 0.04f);
    CHECK(largestStep(out[1]) < 0.04f);
}

TEST_CASE("moving reverb settings do not depend on the buffer size") {
    const auto parameters = choiceParam("kind", R"("room","hall","plate","spring")", "hall") + "," + floatParam("size", "%", "0", "100") + "," +
                            floatParam("decay", "s", "0.1", "10") + "," + floatParam("late", "ms", "0", "50") + "," +
                            floatParam("tone", "Hz", "1000", "20000") + "," + floatParam("amount", "%", "25", "100") + "," + boolParam("hold", true);
    const auto d = chain("reverb",
                         R"("algorithm":{"param":"kind"},"size":{"param":"size"},"decay":{"param":"decay"},"predelay":{"param":"late"},)"
                         R"("damping":{"param":"tone"},"lowDecay":{"param":"amount"},"diffusion":{"param":"amount"},"modulation":{"param":"amount"},)"
                         R"("width":{"param":"amount"},"highCut":{"param":"tone"},"freeze":{"param":"hold"},"mix":{"const":80})",
                         parameters);
    const std::vector<Event> events{{101, "size", 40}, {900, "decay", 1}, {2503, "late", 7}, {4001, "kind", 3}, {6000, "tone", 4000}, {9001, "amount", 50},
                                    {15000, "hold", 1}, {17003, "size", 90}, {19000, "hold", 0}, {26001, "kind", 0}, {27000, "kind", 2}, {33000, "late", 30}};
    // Starts with silence, because blocks first run in the buffer that holds the first sound.
    auto input = noise(50000);
    for (auto& channel : input) std::fill_n(channel.begin(), 700, 0.0f);
    for (const double sampleRate : {44100.0, 96000.0}) {
        const auto expected = render(d, input, 512, events, sampleRate);
        CHECK(loudest(expected) > 0.1f);
        for (const int size : {1, 37, 4096}) {
            CAPTURE(sampleRate);
            CAPTURE(size);
            CHECK(largestDifference(render(d, input, size, events, sampleRate), expected) < 1e-5f);
        }
    }
}

namespace {

Document convolution(const std::string& more, const std::string& parameters = "") {
    auto d = chain("convolution", R"("ir":{"resource":"room"})" + (more.empty() ? "" : "," + more), parameters);
    d.resources = R"({"id":"room","kind":"impulse","default":null,"userSelectable":true})";
    return d;
}

std::shared_ptr<const Impulse> impulseOf(std::vector<std::vector<float>> channels) {
    auto out = std::make_shared<Impulse>();
    out->channels = std::move(channels);
    return out;
}

// Noise that fades out over its length.
std::shared_ptr<const Impulse> roomImpulse(int length) {
    auto channels = noise(length);
    for (auto& channel : channels)
        for (size_t i = 0; i < channel.size(); ++i)
            channel[i] *= std::exp(-5 * static_cast<float>(i) / static_cast<float>(length));
    return impulseOf({channels[0], channels[1]});
}

Stereo renderWith(const Document& document, const std::shared_ptr<const Impulse>& impulse, const Stereo& input, int bufferSize = 512,
                  const std::vector<Event>& events = {}, double sampleRate = 48000) {
    const auto engine = makeEngine(document);
    REQUIRE(engine->setImpulse("room", impulse));
    engine->activate(sampleRate, bufferSize);
    return run(*engine, input, bufferSize, events);
}

const std::array<std::pair<std::string, int>, 3> convolutionLatencies{{{"zero", 0}, {"low", 256}, {"efficient", 1024}}};

}  // namespace

TEST_CASE("convolution applies the impulse response") {
    const auto impulse = roomImpulse(3000);
    const auto input = noise(8000);
    Stereo expected = constant(8000, 0, 0);
    for (size_t c = 0; c < 2; ++c)
        for (size_t i = 0; i < 8000; ++i) {
            double sum = 0;
            for (size_t t = 0; t <= std::min<size_t>(i, 2999); ++t)
                sum += static_cast<double>(impulse->channels[c][t]) * static_cast<double>(input[c][i - t]);
            expected[c][i] = static_cast<float>(sum);
        }
    for (const auto& [name, latency] : convolutionLatencies) {
        CAPTURE(name);
        const auto d = convolution(R"("normalize":{"const":false},"latency":{"const":")" + name + R"("})");
        const auto engine = makeEngine(d);
        engine->setImpulse("room", impulse);
        engine->activate(48000, 512);
        CHECK(engine->latencySamples() == latency);
        CHECK(largestDifference(run(*engine, input, 512), delayed(expected, latency)) < 1e-4f);

        const auto dry = convolution(R"("mix":{"const":0},"latency":{"const":")" + name + R"("})");
        CHECK(largestDifference(renderWith(dry, impulse, input), delayed(input, latency)) < 1e-6f);
    }
    const auto late = convolution(R"("normalize":{"const":false},"predelay":{"const":10})");
    CHECK(largestDifference(renderWith(late, impulse, input), delayed(expected, 480)) < 1e-4f);
}

TEST_CASE("convolution without an impulse response is silent") {
    const auto input = noise(4800);
    CHECK(loudest(render(convolution(""), input)) == 0);
    auto half = input;
    for (auto& channel : half)
        for (auto& sample : channel) sample *= 0.5f;
    CHECK(largestDifference(render(convolution(R"("mix":{"const":50})"), input), half) < 1e-6f);

    const auto engine = makeEngine(convolution(""));
    CHECK(!engine->setImpulse("other", roomImpulse(10)));
}

TEST_CASE("changing the impulse response while playing does not click") {
    for (const auto& [name, latency] : convolutionLatencies) {
        CAPTURE(name);
        const auto d = convolution(R"("normalize":{"const":false},"latency":{"const":")" + name + R"("})");
        const auto engine = makeEngine(d);
        engine->setImpulse("room", impulseOf({{1}}));
        engine->activate(48000, 512);
        // Whole periods, so that the parts join up.
        const auto input = sine(24000, 1.0 / 480, 0.5);
        auto out = run(*engine, input, 512);
        const auto append = [&] {
            const auto more = run(*engine, input, 512);
            for (size_t c = 0; c < 2; ++c) out[c].insert(out[c].end(), more[c].begin(), more[c].end());
            return more;
        };
        engine->setImpulse("room", impulseOf({{-1}}));
        const auto swapped = append();
        for (size_t i = 20000; i < 24000; ++i)
            REQUIRE(std::fabs(swapped[0][i] + input[0][i - static_cast<size_t>(latency)]) < 1e-5f);
        engine->setImpulse("room", nullptr);
        CHECK(loudest(append(), 20000) < 1e-6f);
        // The sine itself moves by up to 0.0066 per sample.
        CHECK(largestStep(out[0]) < 0.01f);
    }
}

TEST_CASE("convolution is silent after its tail") {
    for (const char* more : {"", R"("predelay":{"const":100})", R"("lowCut":{"const":100},"highCut":{"const":2000})",
                             R"("latency":{"const":"efficient"})"}) {
        CAPTURE(more);
        const auto engine = makeEngine(convolution(more));
        engine->setImpulse("room", impulseOf({std::vector<float>(9600, 1.0f)}));
        engine->activate(48000, 480);
        const int end = 4800 + engine->latencySamples() + static_cast<int>(engine->tailSamples());
        CHECK(engine->tailSamples() >= 9600);
        const auto out = run(*engine, burst(end + 24000, 4800), 480);
        CHECK(loudest(out) > 0.01f);
        CHECK(loudest(out, static_cast<size_t>(end)) < 2e-6f);
    }
}

TEST_CASE("moving convolution settings do not depend on the buffer size") {
    const auto parameters = floatParam("from", "%", "0", "90") + "," + floatParam("part", "%", "1", "100") + "," + floatParam("slow", "%", "50", "200") + "," +
                            floatParam("late", "ms", "0", "50") + "," + floatParam("tone", "Hz", "1000", "20000") + "," + floatParam("amount", "%", "0", "100");
    const std::vector<Event> events{{100, "slow", 100}, {101, "part", 80}, {102, "amount", 100}, {5003, "late", 7}, {9001, "from", 20},
                                    {20000, "slow", 130}, {26001, "tone", 4000}, {33000, "part", 40}, {41003, "amount", 60}};
    // Starts with silence, because blocks first run in the buffer that holds the first sound.
    auto input = noise(60000);
    for (auto& channel : input) std::fill_n(channel.begin(), 700, 0.0f);
    const auto impulse = roomImpulse(12000);
    for (const auto& [name, latency] : convolutionLatencies) {
        const auto d = convolution(R"("start":{"param":"from"},"length":{"param":"part"},"stretch":{"param":"slow"},"predelay":{"param":"late"},)"
                                   R"("highCut":{"param":"tone"},"mix":{"param":"amount"},"latency":{"const":")" + name + R"("})", parameters);
        for (const double sampleRate : {44100.0, 96000.0}) {
            const auto expected = renderWith(d, impulse, input, 512, events, sampleRate);
            CHECK(loudest(expected) > 0.1f);
            for (const int size : {1, 37, 4096}) {
                CAPTURE(name);
                CAPTURE(sampleRate);
                CAPTURE(size);
                CHECK(largestDifference(renderWith(d, impulse, input, size, events, sampleRate), expected) < 1e-5f);
            }
        }
    }
}

TEST_CASE("parameter values are limited to their range and steps") {
    Parameter p;
    p.min = -10;
    p.max = 10;
    p.step = 0.5;
    CHECK(constrainValue(p, 3.3) == 3.5);
    CHECK(constrainValue(p, 99) == 10);
    p.type = ParamType::bool_;
    CHECK(constrainValue(p, 0.7) == 1);
}

namespace {

std::string streamOf(const std::string& id, const std::string& kind) {
    return R"({"id":")" + id + R"(","node":"n","kind":")" + kind + (kind == "spectrum" ? R"(","size":2048})" : "\"}");
}

Document watched(const std::string& type, const std::string& kind, const std::string& settings = "",
                 const std::string& parameters = "") {
    auto d = chain(type, settings, parameters);
    d.streams = streamOf("s", kind);
    return d;
}

const std::vector<std::pair<std::string, std::string>> analysisBlocks{
    {"analyzer", "spectrum"}, {"meter", "meter"}, {"loudness", "meter"}, {"scope", "waveform"}, {"correlation", "correlation"}};

constexpr int screenFrame = 800;  // 60 per second at 48 kHz.

// Plays and reads the streams after each screen frame. Returns everything that came in.
template <typename Data>
std::vector<Data> watch(Engine& engine, const Stereo& audio, const std::vector<Event>& events = {}) {
    std::vector<Data> out;
    const int length = static_cast<int>(audio[0].size());
    for (int start = 0; start < length; start += screenFrame) {
        const int end = std::min(length, start + screenFrame);
        Stereo part;
        for (size_t c = 0; c < 2; ++c) part[c].assign(audio[c].begin() + start, audio[c].begin() + end);
        run(engine, part, screenFrame, start == 0 ? events : std::vector<Event>{});
        engine.readStreams((end - start) / 48000.0, [&](const Stream&, const StreamData& data) {
            REQUIRE(std::holds_alternative<Data>(data));
            out.push_back(std::get<Data>(data));
        });
    }
    REQUIRE(!out.empty());
    return out;
}

std::unique_ptr<Engine> watchedEngine(const Document& document) {
    auto engine = makeEngine(document);
    REQUIRE(engine->setSubscribed("s", true));
    engine->activate(48000, screenFrame);
    return engine;
}

template <typename Data>
Data lastOf(const Document& document, const Stereo& audio) {
    return watch<Data>(*watchedEngine(document), audio).back();
}

// 1 kHz tones one after another, each with a level in dBFS and a length in seconds.
Stereo tones(const std::vector<std::pair<double, double>>& parts) {
    Stereo out;
    for (const auto& [level, seconds] : parts) {
        const auto part = sine(static_cast<int>(std::lround(seconds * 48000)), 1.0 / 48, std::pow(10, level / 20));
        for (size_t c = 0; c < 2; ++c) out[c].insert(out[c].end(), part[c].begin(), part[c].end());
    }
    return out;
}

}  // namespace

TEST_CASE("analysis blocks leave the sound alone") {
    const auto input = noise(9600);
    for (const auto& [type, kind] : analysisBlocks) {
        CAPTURE(type);
        const auto d = watched(type, kind);
        CHECK(largestDifference(render(d, input), input) == 0);
        const auto engine = watchedEngine(d);
        CHECK(engine->latencySamples() == 0);
        CHECK(largestDifference(run(*engine, input, 37), input) == 0);
    }
}

TEST_CASE("streams only flow while subscribed") {
    auto d = watched("meter", "meter");
    d.streams += "," + streamOf("t", "meter");
    const auto engine = makeEngine(d);
    std::string received;
    const auto play = [&] {
        received.clear();
        run(*engine, constant(screenFrame, 0.5f, 0.5f), screenFrame);
        engine->readStreams(1.0 / 60, [&](const Stream& stream, const StreamData&) { received += stream.id; });
        return received;
    };
    CHECK(!engine->setSubscribed("other", true));
    engine->activate(48000, screenFrame);
    CHECK(play() == "");
    CHECK(engine->setSubscribed("t", true));
    CHECK(play() == "t");
    CHECK(engine->setSubscribed("s", true));
    CHECK(play() == "st");
    engine->activate(44100, screenFrame);
    CHECK(play() == "st");
    CHECK(engine->setSubscribed("t", false));
    CHECK(play() == "s");
    CHECK(engine->setSubscribed("s", false));
    CHECK(play() == "");
}

TEST_CASE("streams work inside subgraphs") {
    Document d = chain("oversample", R"("factor":{"const":"2"},"subgraph":{"const":"body"})");
    d.subgraphs = subgraph("body", node("m", "meter"), edge("sub_in:out", "m:in") + "," + edge("m:out", "sub_out:in"));
    d.streams = R"({"id":"s","node":"m","kind":"meter"})";
    CHECK(lastOf<MeterData>(d, constant(24000, 0.5f, 0.5f)).peak[0] == doctest::Approx(-6.02).epsilon(0.01));
}

TEST_CASE("streams can be read while the audio thread runs") {
    for (const auto& [type, kind] : analysisBlocks) {
        CAPTURE(type);
        const auto engine = watchedEngine(watched(type, kind));
        std::atomic<bool> done{false};
        std::thread audio([&] {
            run(*engine, noise(96000), 128);
            done = true;
        });
        int received = 0;
        const auto read = [&] { engine->readStreams(0.001, [&](const Stream&, const StreamData&) { ++received; }); };
        while (!done) read();
        audio.join();
        read();
        CHECK(received > 0);
    }
}

TEST_CASE("meter") {
    const auto engine = watchedEngine(watched("meter", "meter"));
    const auto loud = watch<MeterData>(*engine, constant(24000, 0.5f, 0.25f)).back();
    CHECK(loud.channels == 2);
    CHECK(loud.peak[0] == doctest::Approx(-6.02).epsilon(0.001));
    CHECK(loud.rms[0] == doctest::Approx(-6.02).epsilon(0.001));
    CHECK(loud.peak[1] == doctest::Approx(-12.04).epsilon(0.001));
    CHECK(loud.rms[1] == doctest::Approx(-12.04).epsilon(0.001));
    const auto silent = watch<MeterData>(*engine, constant(96000, 0, 0)).back();
    CHECK(silent.peak[0] == silentDecibels);
    CHECK(silent.rms[0] == silentDecibels);

    // The samples miss the tops of this sine by 3 dB.
    const auto between = sine(24000, 0.25, 0.5, 0.125);
    CHECK(lastOf<MeterData>(watched("meter", "meter"), between).peak[0] == doctest::Approx(-9.03).epsilon(0.01));
    CHECK(lastOf<MeterData>(watched("meter", "meter", R"("truePeak":{"const":true})"), between).peak[0] ==
          doctest::Approx(-6.02).epsilon(0.02));
}

TEST_CASE("gain reduction") {
    const auto reduction = [](const std::string& type, const std::string& settings, const Stereo& audio) {
        return lastOf<ReductionData>(watched(type, "meter", settings), audio).decibels[0];
    };
    const auto loud = constant(48000, 1, 1);
    const std::string compressing = R"("threshold":{"const":-20},"ratio":{"const":4},"knee":{"const":0})";
    CHECK(reduction("compressor", compressing, loud) == doctest::Approx(15).epsilon(0.01));
    CHECK(reduction("compressor", compressing + R"(,"makeup":{"const":10})", loud) == doctest::Approx(15).epsilon(0.01));
    CHECK(reduction("limiter", R"("ceiling":{"const":-6})", loud) == doctest::Approx(6).epsilon(0.01));
    CHECK(reduction("gate", "", loud) == doctest::Approx(0).epsilon(0.01));
    CHECK(reduction("gate", "", constant(48000, 0.001f, 0.001f)) == doctest::Approx(80).epsilon(0.01));
    CHECK(reduction("dynamicEq", R"("band1Frequency":{"const":1000})", sine(48000, 1.0 / 48, 1)) ==
          doctest::Approx(6).epsilon(0.03));

    const auto softened = watchedEngine(watched("transient", "meter", R"("attack":{"const":-100})"));
    CHECK(watch<ReductionData>(*softened, loud).front().decibels[0] > 3);

    // In silence, a compressor lets go and a gate stays closed, unless it is bypassed.
    const auto thenSilent = [](Engine& engine) {
        watch<ReductionData>(engine, constant(24000, 1, 1));
        return watch<ReductionData>(engine, constant(192000, 0, 0)).back().decibels[0];
    };
    CHECK(thenSilent(*watchedEngine(watched("compressor", "meter", compressing))) == doctest::Approx(0));
    CHECK(thenSilent(*watchedEngine(watched("gate", "meter"))) == doctest::Approx(80));
    auto bypassed = watched("gate", "meter");
    bypassed.nodes = replaceAll(bypassed.nodes, R"("bypass":null)", R"("bypass":{"const":true})");
    CHECK(thenSilent(*watchedEngine(bypassed)) == 0);
}

TEST_CASE("correlation") {
    const auto input = noise(48000);
    auto opposite = input[0];
    for (auto& sample : opposite) sample = -sample;
    const auto d = watched("correlation", "correlation");
    const auto same = lastOf<CorrelationData>(d, {input[0], input[0]});
    CHECK(same.value == doctest::Approx(1));
    REQUIRE(same.points.size() == 2048);
    CHECK(same.points[2046] == 0);
    CHECK(same.points[2047] == input[0].back());
    CHECK(lastOf<CorrelationData>(d, {input[0], opposite}).value == doctest::Approx(-1));
    CHECK(std::fabs(lastOf<CorrelationData>(d, input).value) < 0.05f);
    CHECK(lastOf<CorrelationData>(d, constant(48000, 0, 0)).value == 0);
    CHECK(lastOf<CorrelationData>(d, constant(48000, 0.5f, 0)).points[2046] < 0);
}

TEST_CASE("analyzer") {
    const auto input = sine(48000, 64.0 / 2048, 1);  // 1500 Hz.
    for (const char* window : {"hann", "blackmanHarris", "flatTop"}) {
        CAPTURE(window);
        const auto d = watched("analyzer", "spectrum", R"("average":{"const":0},"window":{"const":")" + std::string(window) + "\"}");
        const auto spectrum = lastOf<SpectrumData>(d, input).decibels;
        REQUIRE(spectrum.size() == 1024);
        CHECK(std::fabs(spectrum[64]) < 0.01f);
        CHECK(spectrum[300] < -90);
    }
    const auto sloped = lastOf<SpectrumData>(watched("analyzer", "spectrum", R"("slope":{"const":6})"), input).decibels;
    CHECK(sloped[64] == doctest::Approx(6 * std::log2(1.5)).epsilon(0.01));
    CHECK(lastOf<SpectrumData>(watched("analyzer", "spectrum", R"("channel":{"const":"side"})"), input).decibels[64] == silentDecibels);

    const auto engine = watchedEngine(watched("analyzer", "spectrum"));
    watch<SpectrumData>(*engine, input);
    CHECK(watch<SpectrumData>(*engine, constant(144000, 0, 0)).back().decibels[64] == doctest::Approx(silentDecibels));
}

TEST_CASE("scope") {
    const auto input = sine(48000, 1.0 / 480, 1, 0.3);
    const auto engine = watchedEngine(watched("scope", "waveform", R"("length":{"const":5})"));
    const auto pictures = watch<WaveformData>(*engine, input);
    for (size_t i = 10; i < pictures.size(); ++i) {
        REQUIRE(pictures[i].channels.size() == 2);
        REQUIRE(pictures[i].channels[0].size() == 240);
        CHECK(pictures[i].channels[0][0] > 0);
        CHECK(pictures[i].channels[0][0] < 0.014f);
    }
    const auto silent = watch<WaveformData>(*engine, constant(48000, 0, 0)).back();
    CHECK(*std::max_element(silent.channels[0].begin(), silent.channels[0].end()) == 0);

    // Long pictures have a minimum and a maximum for each stretch.
    const auto shrunk = lastOf<WaveformData>(watched("scope", "waveform", R"("length":{"const":500},"points":{"const":64})"), input);
    REQUIRE(shrunk.channels[0].size() == 64);
    for (size_t i = 0; i < 64; i += 2) {
        CHECK(shrunk.channels[0][i] == doctest::Approx(-1).epsilon(0.001));
        CHECK(shrunk.channels[0][i + 1] == doctest::Approx(1).epsilon(0.001));
    }
}

TEST_CASE("scope starts at the beat") {
    const auto engine = watchedEngine(
        watched("scope", "waveform", R"("trigger":{"const":"beat"},"length":{"const":20},"points":{"const":4096})"));
    // A click on every beat at 120 BPM.
    auto audio = constant(96000, 0.01f, 0.01f);
    for (size_t beat = 0; beat < 4; ++beat) audio[0][beat * 24000] = audio[1][beat * 24000] = 1;
    WaveformData picture;
    for (int start = 0; start < 96000; start += screenFrame) {
        const HostInput input{{audio[0].data() + start, audio[1].data() + start}};
        const HostOutput output{{audio[0].data() + start, audio[1].data() + start}};
        engine->process({{&input, 1}, {&output, 1}, {}, screenFrame, 120, true, start / 24000.0});
        engine->readStreams(1.0 / 60, [&](const Stream&, const StreamData& data) { picture = std::get<WaveformData>(data); });
    }
    REQUIRE(picture.channels.at(0).size() == 960);
    CHECK(picture.channels[0][0] == 1);
}

// The signals of EBU Tech 3341, table 1. Number 6 needs five channels and 7 and 8 are recordings.
TEST_CASE("loudness meets EBU Tech 3341") {
    const auto measured = [](const std::vector<std::pair<double, double>>& parts) {
        return watch<LoudnessData>(*watchedEngine(watched("loudness", "meter")), tones(parts));
    };
    const auto isNear = [](float value, double wanted) { return std::fabs(value - wanted) <= 0.1; };
    for (const double level : {-23.0, -33.0}) {
        const auto last = measured({{level, 20}}).back();
        CHECK(isNear(last.momentary, level));
        CHECK(isNear(last.shortTerm, level));
        CHECK(isNear(last.integrated, level));
    }
    CHECK(isNear(measured({{-36, 10}, {-23, 60}, {-36, 10}}).back().integrated, -23));
    CHECK(isNear(measured({{-72, 10}, {-36, 10}, {-23, 60}, {-36, 10}, {-72, 10}}).back().integrated, -23));
    CHECK(isNear(measured({{-26, 20}, {-20, 20.1}, {-26, 20}}).back().integrated, -23));

    std::vector<std::pair<double, double>> parts;
    for (int i = 0; i < 5; ++i) parts.insert(parts.end(), {{-20, 1.34}, {-30, 1.66}});
    auto all = measured(parts);
    for (size_t i = all.size() / 4; i < all.size(); ++i) REQUIRE(isNear(all[i].shortTerm, -23));
    parts.clear();
    for (int i = 0; i < 25; ++i) parts.insert(parts.end(), {{-20, 0.18}, {-30, 0.22}});
    all = measured(parts);
    for (size_t i = all.size() / 8; i < all.size(); ++i) REQUIRE(isNear(all[i].momentary, -23));

    for (int i = 0; i < 20; ++i) {
        CAPTURE(i);
        float shortTerm = silentDecibels, momentary = silentDecibels;
        for (const auto& data : measured({{-400, i * 0.15}, {-23, 3}, {-400, 1}})) shortTerm = std::max(shortTerm, data.shortTerm);
        for (const auto& data : measured({{-400, i * 0.02}, {-23, 0.4}, {-400, 1}})) momentary = std::max(momentary, data.momentary);
        CHECK(isNear(shortTerm, -23));
        CHECK(isNear(momentary, -23));
    }
}

TEST_CASE("resetting the loudness") {
    const auto d = watched("loudness", "meter", R"("reset":{"param":"zero"})", boolParam("zero", true));
    const auto engine = watchedEngine(d);
    CHECK(watch<LoudnessData>(*engine, tones({{-20, 5}})).back().integrated == doctest::Approx(-20).epsilon(0.005));
    CHECK(watch<LoudnessData>(*engine, tones({{-28, 5}}), {{0, "zero", 1}}).back().integrated ==
          doctest::Approx(-28).epsilon(0.01));
    // Also while the block sleeps.
    watch<LoudnessData>(*engine, constant(96000, 0, 0), {{0, "zero", 0}});
    CHECK(watch<LoudnessData>(*engine, constant(96000, 0, 0), {{0, "zero", 1}}).back().integrated == silentDecibels);
}

TEST_CASE("a restored state applies at once and without smoothing") {
    const auto parameters = floatParam("level", "dB", "-60", "0") + "," + floatParam("other", "dB", "-60", "0");
    const auto engine = makeEngine(chain("gain", R"("db":{"param":"level"})", parameters));
    engine->activate(48000, 64);
    run(*engine, constant(640, 1, 1), 64);
    engine->parameters().restore(std::vector<double>{-20, -30});
    CHECK(engine->parameters().get(1) == -30);
    const auto restored = run(*engine, constant(640, 1, 1), 64);
    CHECK(restored[0][0] == doctest::Approx(0.1));
    CHECK(restored[0][639] == doctest::Approx(0.1));

    // Also in the middle of a movement, and later changes are smooth again.
    engine->parameters().set(0, 0);
    run(*engine, constant(320, 1, 1), 64);
    engine->parameters().restore(std::vector<double>{-40, -30});
    CHECK(run(*engine, constant(640, 1, 1), 64)[0][0] == doctest::Approx(0.01));
    engine->parameters().set(0, 0);
    CHECK(run(*engine, constant(640, 1, 1), 64)[0][0] < 0.1f);
}

TEST_CASE("the audio thread never sees half of a restored state") {
    // Both gains always add up to 0 dB.
    const auto parameters = floatParam("a", "dB", "-20", "20") + "," + floatParam("b", "dB", "-20", "20");
    auto d = chain("gain", R"("db":{"param":"a"})", parameters);
    d.nodes += "," + node("m", "gain", R"("db":{"param":"b"})");
    d.edges = edge("input_main:out", "n:in") + "," + edge("n:out", "m:in") + "," + edge("m:out", "output_main:in");
    const auto engine = makeEngine(d);
    engine->parameters().restore(std::vector<double>{0, 0});
    engine->activate(48000, 16);
    std::atomic<bool> stop{false};
    std::thread message([&] {
        for (int i = 0; !stop; ++i) engine->parameters().restore(std::vector<double>{i % 21 - 10.0, 10.0 - i % 21});
    });
    const auto out = run(*engine, constant(160000, 0.5f, 0.5f), 16);
    stop = true;
    message.join();
    CHECK(largestDifference(out, constant(160000, 0.5f, 0.5f)) < 1e-5f);
}

TEST_CASE("a reset engine sounds like a new one") {
    auto d = busyGraph();
    d.nodes += "," + node("room", "reverb") + "," + node("loop", "delay", R"("feedback":{"const":80})");
    d.edges += "," + edge("mix:out", "room:in") + "," + edge("room:out", "output_main:in") + "," + edge("mix:out", "loop:in") +
               "," + edge("loop:out", "output_main:in");
    const auto input = noise(9000);
    const auto engine = makeEngine(d);
    engine->activate(48000, 512);
    const auto first = run(*engine, input, 512);
    allocations = 0;
    countAllocations = true;
    engine->reset();
    countAllocations = false;
    CHECK(allocations == 0);
    CHECK(largestDifference(run(*engine, input, 512), first) == 0);
}
