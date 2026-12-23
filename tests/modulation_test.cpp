#include <cmath>
#include <numbers>
#include <set>

#include "rendering.h"

using namespace react2ap;
using namespace react2ap::test;

namespace {

std::string mod(const std::string& source, const std::string& amount, const std::string& base) {
    return R"({"mod":")" + source + R"(","amount":)" + amount + R"(,"base":)" + base + "}";
}

std::string macro(const std::string& id, const std::string& value) {
    return node(id, "macro", R"("value":{"const":)" + value + "}");
}

std::string amountParam(const std::string& id, const std::string& min, const std::string& max) {
    return replaceAll(floatParam(id, "", min, max), R"("unit":"")", R"("unit":null)");
}

// A gain whose level is `db`, listed before its sources.
Document modulatedGain(const std::string& db, const std::string& sources, const std::string& parameters = "") {
    auto d = chain("gain", R"("db":)" + db, parameters);
    d.nodes += "," + sources;
    return d;
}

double decibels(float gain) { return 20 * std::log10(static_cast<double>(gain)); }

double lastLevel(const Document& d, const std::vector<Event>& events = {}) {
    return decibels(render(d, constant(9600, 1, 1), 512, events)[0].back());
}

// The gain ranges over 144 dB, so a source moves this one by 36 dB each way from the middle.
Document gainFromLfo(const std::string& settings) {
    return modulatedGain(mod("l", "0.25", R"({"const":-48})"), node("l", "lfo", settings));
}

double lfoValue(const Stereo& out, size_t point) { return (decibels(out[0][point * 16]) + 48) / 36; }

std::string codes(const Document& d) {
    const auto result = parseGraph(d.json());
    std::set<std::string> unique;
    for (const auto& e : result.errors) unique.insert(e.code);
    std::string out;
    for (const auto& code : unique) out += (out.empty() ? "" : " ") + code;
    return out;
}

}  // namespace

TEST_CASE("modulation adds the source to the base on the scale of the setting") {
    CHECK(lastLevel(modulatedGain(mod("m", "-0.25", R"({"const":0})"), macro("m", "100"))) == doctest::Approx(-36));
    CHECK(lastLevel(modulatedGain(mod("m", "0.5", R"({"const":-48})"), macro("m", "50"))) == doctest::Approx(-12));
    CHECK(lastLevel(modulatedGain(mod("m", "1", R"({"const":0})"), macro("m", "100"))) == doctest::Approx(24));

    const auto list = R"({"mod":[{"source":"a","amount":-0.25},{"source":"b","amount":0.125}],"base":{"const":0}})";
    CHECK(lastLevel(modulatedGain(list, macro("a", "100") + "," + macro("b", "100"))) == doctest::Approx(-18));

    // Logarithmic settings multiply.
    const auto& frequency = *findBlock("filter")->findSetting("frequency");
    CHECK(fromShare(frequency, toShare(frequency, 200) + 1.0 / 3) == doctest::Approx(2000));
}

TEST_CASE("modulation amounts and bases follow parameters") {
    const auto amount = modulatedGain(mod("m", R"({"param":"depth"})", R"({"const":-120})"), macro("m", "100"),
                                      amountParam("depth", "0", "0.5"));
    CHECK(lastLevel(amount) == doctest::Approx(-48));
    CHECK(lastLevel(amount, {{0, "depth", 0.25}}) == doctest::Approx(-84).epsilon(0.001));

    const auto base = modulatedGain(mod("m", "-0.25", R"({"param":"level"})"), macro("m", "100"),
                                    floatParam("level", "dB", "-60", "0"));
    CHECK(lastLevel(base) == doctest::Approx(-36));
    CHECK(lastLevel(base, {{0, "level", -20}}) == doctest::Approx(-56).epsilon(0.001));
}

TEST_CASE("sources can modulate sources") {
    const auto second = node("b", "macro", R"("value":)" + mod("a", "0.5", R"({"const":0})"));
    const auto d = modulatedGain(mod("b", "-0.5", R"({"const":0})"), second + "," + macro("a", "100"));
    CHECK(lastLevel(d) == doctest::Approx(-36));
}

TEST_CASE("a bypassed source gives 0") {
    const auto off = replaceAll(macro("m", "100"), R"("bypass":null)", R"("bypass":{"const":true})");
    CHECK(lastLevel(modulatedGain(mod("m", "-0.25", R"({"const":-6})"), off)) == doctest::Approx(-6));
}

TEST_CASE("lfo shapes") {
    // 30 Hz makes a period of 100 grid points.
    const std::vector<std::pair<std::string, std::array<double, 5>>> shapes{
        {"sine", {0, 0.587785, 0.951057, -0.587785, -0.587785}},
        {"triangle", {0, 0.4, 0.8, -0.4, -0.4}},
        {"sawUp", {-1, -0.8, -0.4, 0.2, 0.8}},
        {"sawDown", {1, 0.8, 0.4, -0.2, -0.8}},
        {"square", {1, 1, 1, -1, -1}},
    };
    const std::array<size_t, 5> points{0, 10, 30, 60, 90};
    for (const auto& [shape, values] : shapes) {
        CAPTURE(shape);
        const auto out = render(gainFromLfo(R"("rate":{"const":30},"shape":{"const":")" + shape + "\"}"), constant(9600, 1, 1));
        for (size_t i = 0; i < points.size(); ++i) {
            CAPTURE(points[i]);
            CHECK(std::fabs(lfoValue(out, points[i]) - values[i]) < 1e-4);
            CHECK(std::fabs(lfoValue(out, points[i] + (i == 0 ? 0 : 500)) - values[i]) < 1e-4);
        }
    }

    const auto shifted = render(gainFromLfo(R"("rate":{"const":30},"phase":{"const":90})"), constant(1600, 1, 1));
    CHECK(std::fabs(lfoValue(shifted, 0) - 1) < 1e-4);
    const auto narrow = render(
        gainFromLfo(R"("rate":{"const":30},"shape":{"const":"square"},"pulseWidth":{"const":25})"), constant(1600, 1, 1));
    CHECK(std::fabs(lfoValue(narrow, 20) - 1) < 1e-4);
    CHECK(std::fabs(lfoValue(narrow, 30) + 1) < 1e-4);
}

TEST_CASE("an lfo in beats follows the song position while the host plays") {
    // A quarter note at 120 BPM lasts 24000 samples.
    const auto play = [](const std::string& settings, std::optional<double> beat) {
        const auto engine = makeEngine(gainFromLfo(R"("rate":{"beats":"1/4"})" + settings));
        engine->activate(48000, 480);
        auto audio = constant(9600, 1, 1);
        for (int start = 0; start < 9600; start += 480) {
            const HostInput input{{audio[0].data() + start, audio[1].data() + start}};
            const HostOutput output{{audio[0].data() + start, audio[1].data() + start}};
            engine->process({{&input, 1}, {&output, 1}, {}, 480, 120, true, beat});
            if (beat) *beat += 480 / 24000.0;
        }
        return audio;
    };
    const auto playing = play("", 3.25);
    CHECK(std::fabs(lfoValue(playing, 0) - 1) < 1e-4);
    CHECK(std::fabs(lfoValue(playing, 375)) < 1e-4);
    const auto stopped = play("", std::nullopt);
    CHECK(std::fabs(lfoValue(stopped, 0)) < 1e-4);
    CHECK(std::fabs(lfoValue(stopped, 375) - 1) < 1e-4);
    CHECK(largestDifference(play(R"(,"sync":{"const":false})", 3.25), stopped) == 0);
}

TEST_CASE("the buffer size has no influence on modulation") {
    auto d = chain("filter", R"("frequency":)" + mod("l", R"({"param":"depth"})", R"({"const":1000})"),
                   amountParam("depth", "0", "0.4"));
    d.nodes += "," + node("l", "lfo", R"("rate":)" + mod("slow", "0.2", R"({"const":5})")) + "," +
               node("slow", "lfo", R"("rate":{"const":3})");
    const std::vector<Event> events{{4000, "depth", 0.1}};
    const auto whole = render(d, noise(24000), 512, events);
    for (const int size : {1, 37, 128, 1000}) {
        CAPTURE(size);
        CHECK(largestDifference(render(d, noise(24000), size, events), whole) < 1e-5f);
    }
}

TEST_CASE("activating and resetting start the sources anew") {
    const auto engine = makeEngine(gainFromLfo(R"("rate":{"const":7})"));
    engine->activate(48000, 512);
    const auto first = run(*engine, constant(5000, 1, 1), 512);
    engine->reset();
    CHECK(largestDifference(run(*engine, constant(5000, 1, 1), 512), first) == 0);
    engine->activate(48000, 512);
    CHECK(largestDifference(run(*engine, constant(5000, 1, 1), 512), first) == 0);
}

TEST_CASE("sources reach into subgraphs") {
    const auto gain = R"("db":)" + mod("l", "0.05", R"({"const":-6})");
    const auto lfo = node("l", "lfo", R"("rate":{"const":2})");
    auto plain = chain("gain", gain);
    plain.nodes += "," + lfo;
    auto nested = chain("oversample", R"("factor":{"const":"4"},"subgraph":{"const":"body"})");
    nested.nodes += "," + lfo;
    nested.subgraphs = subgraph("body", node("g", "gain", gain), edge("sub_in:out", "g:in") + "," + edge("g:out", "sub_out:in"));

    const auto engine = makeEngine(nested);
    engine->activate(48000, 512);
    const auto out = run(*engine, constant(48000, 1, 1), 512);
    const auto expected = delayed(render(plain, constant(48000, 1, 1)), engine->latencySamples());
    CHECK(largestDifference(out, expected, 4000) < 0.002f);
}

TEST_CASE("modValue streams send the latest value when it changes") {
    Document d;
    d.nodes = node("m", "macro", R"("value":{"param":"p"})");
    d.edges = edge("input_main:out", "output_main:in");
    d.parameters = floatParam("p", "%", "0", "50");
    d.streams = R"({"id":"s","node":"m","kind":"modValue"})";
    const auto engine = makeEngine(d);
    engine->activate(48000, 800);
    std::vector<float> received;
    const auto play = [&](const std::vector<Event>& events = {}) {
        run(*engine, constant(4800, 1, 1), 800, events);
        engine->readStreams(0.1, [&](const Stream&, const StreamData& data) {
            received.push_back(std::get<ModData>(data).value);
        });
    };
    play();
    CHECK(received.empty());
    REQUIRE(engine->setSubscribed("s", true));
    play();
    play();
    CHECK(received == std::vector<float>{0.5f});
    play({{0, "p", 25}});
    REQUIRE(received.size() == 2);
    CHECK(received[1] == doctest::Approx(0.25));
}

TEST_CASE("modulation references are checked") {
    const auto zero = R"({"const":0})";
    const auto check = [&](const std::string& db, const std::string& others) { return codes(modulatedGain(db, others)); };
    CHECK(check(mod("m", "0.5", zero), macro("m", "0")) == "");
    CHECK(check(mod("x", "0.5", zero), macro("m", "0")) == "E_PARAM_REF");
    CHECK(check(mod("g", "0.5", zero), node("g", "gain")) == "E_PARAM_REF");
    CHECK(check(mod("m", "1.5", zero), macro("m", "0")) == "E_RANGE");
    CHECK(check(mod("m", R"({"param":"x"})", zero), macro("m", "0")) == "E_PARAM_REF");
    CHECK(check(R"({"mod":[],"base":{"const":0}})", macro("m", "0")) == "E_SCHEMA");
    CHECK(check(mod("m", "0.5", mod("m", "0.5", zero)), macro("m", "0")) == "E_SCHEMA");
    CHECK(codes(modulatedGain(mod("m", R"({"param":"p"})", zero), macro("m", "0"), floatParam("p", "dB", "0", "1"))) == "E_UNIT");

    Document latency = chain("limiter", R"("lookahead":)" + mod("m", "0.5", R"({"const":"1"})"));
    latency.nodes += "," + macro("m", "0");
    CHECK(codes(latency) == "E_LATENCY_PARAM");

    const auto from = [&](const std::string& id, const std::string& source) {
        return node(id, "macro", R"("value":)" + mod(source, "0.5", zero));
    };
    CHECK(check(mod("a", "0.5", zero), from("a", "a")) == "E_MOD_CYCLE");
    CHECK(check(mod("a", "0.5", zero), from("a", "b") + "," + from("b", "a")) == "E_MOD_CYCLE");

    // A source inside a subgraph cannot be used outside.
    auto inner = modulatedGain(mod("m", "0.5", zero), node("o", "oversample", R"("subgraph":{"const":"body"})"));
    inner.subgraphs = subgraph("body", macro("m", "0"), edge("sub_in:out", "sub_out:in"));
    CHECK(codes(inner) == "E_PARAM_REF");
}

TEST_CASE("the feedback check counts the shortest modulated delay") {
    const auto check = [](const std::string& amount, const std::string& base) {
        Document d;
        d.nodes = node("loop", "feedback", R"("subgraph":{"const":"body"})") + "," + macro("m", "0");
        d.subgraphs = subgraph("body", node("d", "comb", R"("delay":)" + mod("m", amount, base)),
                               edge("sub_in:out", "d:in") + "," + edge("d:out", "sub_out:in"));
        return codes(d);
    };
    CHECK(check("0.1", R"({"const":50})") == "");
    CHECK(check("0.5", R"({"const":1})") == "E_FEEDBACK_DELAY");
    CHECK(check("-0.5", R"({"const":1})") == "E_FEEDBACK_DELAY");
}
