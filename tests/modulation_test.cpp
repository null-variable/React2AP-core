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
Document gainFrom(const std::string& type, const std::string& settings) {
    return modulatedGain(mod("l", "0.25", R"({"const":-48})"), node("l", type, settings));
}

Document gainFromLfo(const std::string& settings) { return gainFrom("lfo", settings); }

// The value of the source at a grid point.
double lfoValue(const Stereo& out, size_t point) { return (decibels(out[0][point * 16]) + 48) / 36; }

Document gainFromMidi(const std::string& type, const std::string& settings) {
    auto d = gainFrom(type, settings);
    d.hasKeys = true;
    d.edges += "," + edge("input_keys:midiOut", "l:midiIn");
    return d;
}

// The source hears the same input as the gain.
Document gainFromAudio(const std::string& type, const std::string& settings) {
    auto d = gainFrom(type, settings);
    d.edges += "," + edge("input_main:out", "l:in");
    return d;
}

// The events are in time order.
Stereo playMidi(const Document& d, const std::vector<MidiEvent>& events, int bufferSize = 512, int length = 9600) {
    const auto engine = makeEngine(d);
    engine->activate(48000, bufferSize);
    auto audio = constant(length, 1, 1);
    allocations = 0;
    for (int start = 0; start < length; start += bufferSize) {
        const int frames = std::min(bufferSize, length - start);
        std::vector<MidiEvent> now;
        for (auto event : events) {
            if (event.time < start || event.time >= start + frames) continue;
            event.time -= start;
            now.push_back(event);
        }
        const HostInput input{{audio[0].data() + start, audio[1].data() + start}};
        const HostOutput output{{audio[0].data() + start, audio[1].data() + start}};
        countAllocations = true;
        engine->process({{&input, 1}, {&output, 1}, {}, frames, 120, true, std::nullopt, now});
        countAllocations = false;
    }
    CHECK(allocations == 0);
    return audio;
}

void checkValues(const Stereo& out, const std::vector<std::pair<size_t, double>>& expected) {
    for (const auto& [point, value] : expected) {
        CAPTURE(point);
        CHECK(std::fabs(lfoValue(out, point) - value) < 1e-4);
    }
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
    const auto play = [](const std::string& settings, std::optional<double> beat) {
        return playFrom(gainFromLfo(R"("rate":{"beats":"1/4"})" + settings), beat);
    };
    const auto playing = play("", 3.25);
    CHECK(std::fabs(lfoValue(playing, 0) - 1) < 1e-4);
    CHECK(std::fabs(lfoValue(playing, 375)) < 1e-4);
    const auto stopped = play("", std::nullopt);
    CHECK(std::fabs(lfoValue(stopped, 0)) < 1e-4);
    CHECK(std::fabs(lfoValue(stopped, 375) - 1) < 1e-4);
    CHECK(largestDifference(play(R"(,"sync":{"const":false})", 3.25), stopped) == 0);
}

TEST_CASE("stepSequencer") {
    // 30 Hz makes a step of 100 grid points.
    const std::string steps =
        R"("steps":{"const":4},"step1":{"const":100},"step2":{"const":-50},"step3":{"const":0},"step4":{"const":50})";
    const auto check = [&](const std::string& settings, const std::vector<std::pair<size_t, double>>& expected) {
        const auto out = render(gainFrom("stepSequencer", steps + R"(,"rate":{"const":30})" + settings), constant(9600, 1, 1));
        for (const auto& [point, value] : expected) {
            CAPTURE(settings);
            CAPTURE(point);
            CHECK(std::fabs(lfoValue(out, point) - value) < 1e-4);
        }
    };
    check("", {{0, 1}, {50, 1}, {99, 1}, {150, -0.5}, {250, 0}, {350, 0.5}, {450, 1}, {550, -0.5}});
    check(R"(,"glide":{"const":50})", {{40, 1}, {75, 0.25}, {140, -0.5}, {375, 0.75}});
    check(R"(,"swing":{"const":50})", {{140, 1}, {160, -0.5}, {195, -0.5}, {210, 0}, {340, 0}, {360, 0.5}});
    // The glide covers the end of the longer step.
    check(R"(,"swing":{"const":50},"glide":{"const":50})", {{70, 1}, {120, 0.1}, {160, -0.5}});

    const auto synced = gainFrom("stepSequencer", steps + R"(,"rate":{"beats":"1/4"})");
    CHECK(std::fabs(lfoValue(playFrom(synced, 3.5), 0) - 0.5) < 1e-4);
    CHECK(std::fabs(lfoValue(playFrom(synced, 5.5), 0) + 0.5) < 1e-4);
    CHECK(std::fabs(lfoValue(playFrom(synced, -0.5), 0) - 0.5) < 1e-4);  // Before the song starts.
    CHECK(std::fabs(lfoValue(playFrom(synced, std::nullopt), 0) - 1) < 1e-4);
}

TEST_CASE("random") {
    const auto play = [](const std::string& settings) {
        return render(gainFrom("random", R"("rate":{"const":30})" + settings), constant(48000, 1, 1));
    };
    const auto held = play("");
    const auto smooth = play(R"(,"mode":{"const":"smooth"})");
    double lowest = 1, highest = -1;
    for (size_t step = 0; step + 1 < 30; ++step) {
        CAPTURE(step);
        const double value = lfoValue(held, step * 100 + 50);
        const double next = lfoValue(held, step * 100 + 150);
        CHECK(std::fabs(value) <= 1.0001);
        CHECK(std::fabs(lfoValue(held, step * 100 + 5) - value) < 1e-4);
        CHECK(std::fabs(lfoValue(held, step * 100 + 95) - value) < 1e-4);
        CHECK(std::fabs(next - value) > 1e-4);
        CHECK(std::fabs(lfoValue(smooth, step * 100 + 50) - (value + next) / 2) < 1e-3);
        lowest = std::min(lowest, value);
        highest = std::max(highest, value);
    }
    CHECK(lowest < -0.5);
    CHECK(highest > 0.5);
    CHECK(largestDifference(play(""), held) == 0);
    CHECK(largestDifference(play(R"(,"seed":{"const":1})"), held) > 0.01f);
}

TEST_CASE("envelope") {
    // 10 ms last 30 grid points.
    const std::string times =
        R"("attack":{"const":10},"hold":{"const":10},"decay":{"const":10},"sustain":{"const":50},"release":{"const":10})";
    const auto straight = times + R"(,"curve":{"const":0})";
    const auto on = midiAt(0, 0x90, 60, 100);
    const auto off = midiAt(150 * 16, 0x80, 60);

    SUBCASE("stages") {
        checkValues(playMidi(gainFromMidi("envelope", straight), {on, off}),
                    {{0, 0}, {15, 0.5}, {30, 1}, {60, 1}, {75, 0.75}, {90, 0.5}, {150, 0.5}, {165, 0.25}, {180, 0}, {300, 0}});
        checkValues(playMidi(gainFromMidi("envelope", straight + R"(,"delay":{"const":10})"), {on}),
                    {{30, 0}, {45, 0.5}, {60, 1}, {120, 0.5}});
    }
    SUBCASE("an event between two grid points counts from the second") {
        checkValues(playMidi(gainFromMidi("envelope", straight), {midiAt(5, 0x90, 60, 100)}), {{1, 0}, {16, 0.5}, {31, 1}});
    }
    SUBCASE("curve") {
        const double half = (1 - std::exp(-2)) / (1 - std::exp(-4));
        checkValues(playMidi(gainFromMidi("envelope", times), {on, off}), {{15, half}, {75, 1 - half / 2}, {165, (1 - half) / 2}});
        checkValues(playMidi(gainFromMidi("envelope", times + R"(,"curve":{"const":-50})"), {on}), {{15, 1 - half}, {30, 1}});
    }
    SUBCASE("stages shorter than the grid") {
        const auto quick = R"("attack":{"const":0.1},"decay":{"const":1},"sustain":{"const":50},"curve":{"const":0})";
        // One grid point is a third of a millisecond.
        checkValues(playMidi(gainFromMidi("envelope", quick), {on}), {{0, 0}, {1, 1 - 0.5 * (1.0 / 3 - 0.1)}, {4, 0.5}});
    }
    SUBCASE("several notes") {
        const std::vector<MidiEvent> notes{on, midiAt(120 * 16, 0x90, 64, 100), off, midiAt(240 * 16, 0x90, 64, 0)};
        checkValues(playMidi(gainFromMidi("envelope", straight), notes),
                    {{120, 0.5}, {135, 0.75}, {150, 1}, {240, 0.5}, {255, 0.25}, {270, 0}});
        checkValues(playMidi(gainFromMidi("envelope", straight + R"(,"retrigger":{"const":false})"), notes),
                    {{135, 0.5}, {165, 0.5}, {240, 0.5}, {255, 0.25}});
        // All notes off.
        checkValues(playMidi(gainFromMidi("envelope", straight), {on, midiAt(150 * 16, 0xB0, 123)}), {{165, 0.25}, {180, 0}});
    }
}

TEST_CASE("midiSource") {
    const auto play = [](const std::string& source, const std::vector<MidiEvent>& events, const std::string& more = "") {
        return playMidi(gainFromMidi("midiSource", R"("source":{"const":")" + source + R"("},"smoothing":{"const":0})" + more), events);
    };
    const std::vector<MidiEvent> notes{midiAt(160, 0x90, 60, 127), midiAt(320, 0x91, 127, 64), midiAt(480, 0x80, 60),
                                       midiAt(640, 0x81, 127)};
    checkValues(play("velocity", notes), {{10, 0}, {11, 1}, {21, 64 / 127.0}, {100, 64 / 127.0}});
    checkValues(play("note", notes), {{10, 0}, {11, 60 / 127.0}, {21, 1}, {100, 1}});
    checkValues(play("gate", notes), {{10, 0}, {11, 1}, {31, 1}, {40, 1}, {41, 0}});
    checkValues(play("gate", notes, R"(,"channel":{"const":1})"), {{11, 1}, {30, 1}, {31, 0}});
    checkValues(play("velocity", notes, R"(,"channel":{"const":2})"), {{11, 0}, {21, 64 / 127.0}});
    checkValues(play("cc", {midiAt(0, 0xB0, 1, 127), midiAt(160, 0xB0, 2, 0), midiAt(320, 0xB0, 1, 0)}),
                {{0, 0}, {1, 1}, {11, 1}, {21, 0}});
    checkValues(play("cc", {midiAt(0, 0xB0, 74, 127)}, R"(,"controller":{"const":74})"), {{1, 1}});
    checkValues(play("aftertouch", {midiAt(0, 0xD0, 127)}), {{0, 0}, {1, 1}});
    checkValues(play("pitchBend", {midiAt(160, 0xE0, 127, 127), midiAt(320, 0xE0, 0, 0), midiAt(480, 0xE0, 0, 64)}),
                {{0, 0.5}, {10, 0.5}, {11, 1}, {21, 0}, {31, 0.5}});

    const auto smooth = playMidi(gainFromMidi("midiSource", R"("smoothing":{"const":10})"), {midiAt(0, 0x90, 60, 127)});
    checkValues(smooth, {{0, 0}, {30, 1 - std::exp(-1)}, {60, 1 - std::exp(-2)}});
}

TEST_CASE("the buffer size has no influence on sources that listen to MIDI") {
    const std::vector<MidiEvent> events{midiAt(0, 0x90, 60, 90),   midiAt(16, 0x90, 64, 30),   midiAt(1001, 0x80, 60),
                                        midiAt(1003, 0x80, 64),    midiAt(1007, 0x90, 70, 120), midiAt(2047, 0x80, 70),
                                        midiAt(2048, 0x90, 50, 1), midiAt(5555, 0x80, 50)};
    for (const std::string type : {"envelope", "midiSource"}) {
        CAPTURE(type);
        const auto d = gainFromMidi(type, "");
        const auto whole = playMidi(d, events, 9600);
        for (const int size : {1, 16, 37, 512}) {
            CAPTURE(size);
            CHECK(largestDifference(playMidi(d, events, size), whole) < 1e-5f);
        }
    }
}

TEST_CASE("resetting forgets the held notes") {
    const auto engine = makeEngine(gainFromMidi("midiSource", R"("source":{"const":"gate"},"smoothing":{"const":0})"));
    engine->activate(48000, 512);
    auto audio = constant(512, 1, 1);
    const HostInput input{{audio[0].data(), audio[1].data()}};
    const HostOutput output{{audio[0].data(), audio[1].data()}};
    const std::vector<MidiEvent> events{midiAt(0, 0x90, 60, 100)};
    engine->process({{&input, 1}, {&output, 1}, {}, 512, 120, true, std::nullopt, events});
    CHECK(std::fabs(lfoValue(audio, 31) - 1) < 1e-4);
    engine->reset();
    CHECK(std::fabs(lfoValue(run(*engine, constant(512, 1, 1), 512), 31)) < 1e-4);
}

// A level of 0 dB lies in the middle of this range. Values come one grid point late.
const std::string middleRange = R"("floor":{"const":-24},"ceiling":{"const":24})";

TEST_CASE("envelopeFollower") {
    const auto out = render(gainFromAudio("envelopeFollower", middleRange), constant(9600, 1, 0.1f));
    checkValues(out, {{0, 0}, {1, 0}, {31, 0.5 * (1 - std::exp(-1))}, {61, 0.5 * (1 - std::exp(-2))}});

    // The sidechain replaces the input once it is connected.
    auto d = gainFrom("envelopeFollower", middleRange);
    d.nodes += "," + node("quiet", "gain", R"("db":{"const":-12})");
    d.edges += "," + edge("input_main:out", "l:in") + "," + edge("input_main:out", "quiet:in") + "," +
               edge("quiet:out", "l:sidechain");
    CHECK(std::fabs(lfoValue(render(d, constant(9600, 1, 1)), 590) - 0.25) < 1e-3);
}

TEST_CASE("meter and correlation as sources") {
    // A tenth of the window is filled, so the mean square is -10 dB.
    checkValues(render(gainFromAudio("meter", ""), constant(9600, 1, 0.1f)), {{1, 0}, {91, 5.0 / 6}});
    checkValues(render(gainFromAudio("correlation", ""), constant(9600, 1, 1)), {{1, 0}, {2, 1}, {500, 1}});
    checkValues(render(gainFromAudio("correlation", ""), constant(9600, 1, -1)), {{1, 0}, {2, -1}, {500, -1}});
}

TEST_CASE("pitchDetect") {
    // The gain that the source set, read where the sine is not close to 0.
    const auto valueFor = [](const std::string& settings, const Stereo& input) {
        const auto out = render(gainFromAudio("pitchDetect", settings), input);
        size_t at = input[0].size() - 1;
        while (std::fabs(input[0][at]) < 0.3f) --at;
        return (decibels(out[0][at] / input[0][at]) + 48) / 36;
    };
    const auto a4 = sine(9600, 440.0 / 48000, 0.5);
    CHECK(std::fabs(valueFor("", a4) - 0.15) < 5e-4);  // Note 69.
    CHECK(std::fabs(valueFor(R"("range":{"const":"low"})", sine(9600, 110.0 / 48000, 0.5)) + 0.25) < 5e-4);
    CHECK(valueFor(R"("source":{"const":"confidence"})", a4) > 0.95);
    CHECK(std::fabs(valueFor("", constant(9600, 1, 1))) < 1e-4);
    CHECK(std::fabs(valueFor(R"("source":{"const":"confidence"})", constant(9600, 1, 1))) < 1e-4);

    // A level without a pitch keeps the last one.
    auto stops = sine(19200, 440.0 / 48000, 0.5);
    for (auto& channel : stops) std::fill(channel.begin() + 9600, channel.end(), 1.0f);
    CHECK(std::fabs(valueFor(R"("threshold":{"const":95})", stops) - 0.15) < 2e-3);
}

TEST_CASE("the buffer size has no influence on sources that listen to audio") {
    const auto input = noise(24000);
    const auto check = [&](const Document& d) {
        const auto whole = render(d, input);
        CHECK(largestDifference(whole, input) > 0.01f);
        for (const int size : {1, 16, 37, 1000}) {
            CAPTURE(size);
            CHECK(largestDifference(render(d, input, size), whole) < 1e-5f);
        }
    };
    for (const std::string type : {"envelopeFollower", "meter", "correlation", "pitchDetect"}) {
        CAPTURE(type);
        check(gainFromAudio(type, ""));

        // Another source and a subgraph that depend on the first one.
        auto d = chain("oversample", R"("factor":{"const":"2"},"subgraph":{"const":"body"})");
        d.nodes += "," + node("m", "macro", R"("value":)" + mod("l", "0.5", R"({"const":10})")) + "," + node("l", type);
        d.edges += "," + edge("input_main:out", "l:in");
        d.subgraphs = subgraph("body", node("g", "gain", R"("db":)" + mod("m", "0.2", R"({"const":-30})")),
                               edge("sub_in:out", "g:in") + "," + edge("g:out", "sub_out:in"));
        check(d);

        // The source itself inside a subgraph.
        d = chain("oversample", R"("factor":{"const":"2"},"subgraph":{"const":"body"})");
        d.subgraphs = subgraph("body", node("g", "gain", R"("db":)" + mod("l", "0.2", R"({"const":-30})")) + "," + node("l", type),
                               edge("sub_in:out", "g:in") + "," + edge("sub_in:out", "l:in") + "," + edge("g:out", "sub_out:in"));
        check(d);
    }
}

TEST_CASE("a bypassed source that listens to audio passes it on and gives 0") {
    auto d = gainFrom("envelopeFollower", middleRange);
    d.edges = edge("input_main:out", "l:in") + "," + edge("l:out", "n:in") + "," + edge("n:out", "output_main:in");
    CHECK(std::fabs(lfoValue(render(d, constant(9600, 1, 1)), 590) - 0.5) < 1e-3);
    d.nodes = replaceAll(d.nodes, R"("type":"envelopeFollower","version":1,"bypass":null)",
                         R"("type":"envelopeFollower","version":1,"bypass":{"const":true})");
    checkValues(render(d, constant(9600, 1, 1)), {{0, 0}, {31, 0}, {590, 0}});
}

TEST_CASE("resetting forgets the audio that was heard") {
    for (const std::string type : {"envelopeFollower", "meter", "correlation", "pitchDetect"}) {
        CAPTURE(type);
        const auto engine = makeEngine(gainFromAudio(type, ""));
        engine->activate(48000, 512);
        const auto first = run(*engine, constant(5000, 1, 1), 512);
        engine->reset();
        CHECK(largestDifference(run(*engine, constant(5000, 1, 1), 512), first) == 0);
    }
}

TEST_CASE("audio and modulation together must not form a loop") {
    auto d = gainFrom("envelopeFollower", "");
    d.edges += "," + edge("n:out", "l:in");
    CHECK(codes(d) == "E_MOD_CYCLE");
    CHECK(codes(gainFromAudio("envelopeFollower", "")) == "");
}

TEST_CASE("the buffer size has no influence on any free source") {
    const std::vector<std::pair<std::string, std::string>> sources{
        {"stepSequencer", R"("step1":{"const":80},"step2":{"const":-60},"glide":{"const":30},"swing":{"const":20})"},
        {"random", R"("rate":{"const":20},"mode":{"const":"smooth"})"},
    };
    for (const auto& [type, settings] : sources) {
        CAPTURE(type);
        const auto d = gainFrom(type, settings);
        const auto whole = render(d, noise(24000));
        for (const int size : {1, 37, 1000}) CHECK(largestDifference(render(d, noise(24000), size), whole) < 1e-5f);
    }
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
