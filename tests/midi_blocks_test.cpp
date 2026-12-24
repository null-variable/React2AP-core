// Sends notes through the MIDI blocks.
#include <map>
#include <optional>
#include <random>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "engine/catalog.h"
#include "rendering.h"

using namespace react2ap;
using namespace react2ap::test;

namespace {

// A MIDI plugin with one block, which the parameter `off` bypasses if there is one.
Document midiChain(const std::string& type, const std::string& settings = "", const std::string& parameters = "") {
    Document d;
    d.isMidi = true;
    d.parameters = parameters;
    d.nodes = node("n", type, settings);
    if (parameters.find(R"("id":"off")") != std::string::npos)
        d.nodes = replaceAll(d.nodes, R"("bypass":null)", R"("bypass":{"param":"off"})");
    d.edges = edge("input_keys:midiOut", "n:midiIn") + "," + edge("n:midiOut", "output_keys:midiIn");
    return d;
}

struct Playback {
    int length = 14400;
    int bufferSize = 512;
    std::vector<Event> changes = {};
    std::optional<double> beat = std::nullopt;  // At 120 BPM, where a quarter note lasts 24000 samples.
};

// The events and changes are in time order. The times of the result count from the start.
std::vector<MidiEvent> send(const Document& d, const std::vector<MidiEvent>& events, const Playback& playback = {}) {
    const auto engine = makeEngine(d);
    engine->activate(48000, playback.bufferSize);
    std::vector<MidiEvent> sent, all;
    sent.reserve(engine->midiOutputCapacity());
    allocations = 0;
    for (int start = 0; start < playback.length; start += playback.bufferSize) {
        const int frames = std::min(playback.bufferSize, playback.length - start);
        const auto isNow = [&](int time) { return time >= start && time < start + frames; };
        std::vector<MidiEvent> now;
        for (auto event : events) {
            if (!isNow(event.time)) continue;
            event.time -= start;
            now.push_back(event);
        }
        std::vector<ParameterEvent> changes;
        for (const auto& change : playback.changes)
            if (isNow(change.time)) changes.push_back({change.time - start, parameterIndex(*engine, change.parameter), change.value});
        auto beat = playback.beat;
        if (beat) *beat += start / 24000.0;
        sent.clear();
        countAllocations = true;
        engine->process({{}, {}, changes, frames, 120, true, beat, now, &sent});
        countAllocations = false;
        for (auto event : sent) {
            event.time += start;
            all.push_back(event);
        }
    }
    CHECK(allocations == 0);
    return all;
}

// Such as "0 on 60 100, 480 off 60".
std::string describe(const std::vector<MidiEvent>& events) {
    std::ostringstream out;
    for (const auto& event : events) {
        const int kind = event.bytes[0] & 0xF0;
        if (out.tellp() > 0) out << ", ";
        out << event.time << ' ';
        if (kind == 0x90) out << "on " << int{event.bytes[1]} << ' ' << int{event.bytes[2]};
        else if (kind == 0x80) out << "off " << int{event.bytes[1]};
        else out << "message " << int{event.bytes[0]} << ' ' << int{event.bytes[1]} << ' ' << int{event.bytes[2]};
    }
    return out.str();
}

std::string startedKeys(const std::vector<MidiEvent>& events) {
    std::string out;
    for (const auto& event : events)
        if ((event.bytes[0] & 0xF0) == 0x90) out += (out.empty() ? "" : " ") + std::to_string(event.bytes[1]);
    return out;
}

MidiEvent press(int time, int key, int velocity = 100, int channel = 0) { return midiAt(time, 0x90 | channel, key, velocity); }
MidiEvent lift(int time, int key, int channel = 0) { return midiAt(time, 0x80 | channel, key); }

std::string text(double value) {
    std::ostringstream out;
    out << value;
    return out.str();
}

std::string intParam(const std::string& id, const std::string& unit, double min, double max) {
    const auto json = replaceAll(replaceAll(floatParam(id, unit, text(min), text(max)), R"("type":"float")", R"("type":"int")"),
                                 R"("scale":{"kind":"linear"},"step":null,"smoothingMs":20,)", "");
    return replaceAll(json, R"("unit":"")", R"("unit":null)");
}

std::vector<const BlockSpec*> midiBlocks() {
    std::vector<const BlockSpec*> found;
    for (const auto& block : blockCatalog())
        if (block.name != "busIn" && block.findPort("midiOut", false)) found.push_back(&block);
    return found;
}

}  // namespace

TEST_CASE("transpose moves notes and drops those outside the range") {
    const auto up = midiChain("transpose", R"("semitones":{"const":12})");
    CHECK(describe(send(up, {press(101, 60), lift(700, 60)})) == "101 on 72 100, 700 off 72");
    CHECK(describe(send(up, {press(0, 120), lift(700, 120)})) == "");
}

TEST_CASE("everything but notes passes the MIDI blocks unchanged") {
    const std::vector<MidiEvent> messages{midiAt(5, 0xB3, 1, 64), midiAt(600, 0xE0, 3, 80), midiAt(700, 0xA0, 60, 9)};
    for (const auto* block : midiBlocks()) {
        CAPTURE(block->name);
        CHECK(describe(send(midiChain(block->name), messages)) == describe(messages));
    }
}

TEST_CASE("a note-off reaches the note that its key made") {
    const auto d = midiChain("transpose", R"("semitones":{"param":"by"})", intParam("by", "semitones", 0, 12));
    const auto out = send(d, {press(100, 60), lift(2000, 60), press(3000, 60), lift(3100, 60)}, {.changes = {{1000, "by", 0}}});
    CHECK(describe(out) == "100 on 72 100, 2000 off 72, 3000 on 60 100, 3100 off 60");
}

TEST_CASE("a note made twice ends with its last key") {
    const auto d = midiChain("scaleQuantize", R"("mode":{"const":"down"})");
    const auto out = send(d, {press(0, 60), press(100, 61), lift(200, 60), lift(300, 61)});
    CHECK(describe(out) == "0 on 60 100, 100 off 60, 100 on 60 100, 300 off 60");
}

TEST_CASE("bypassing a MIDI block ends its notes and passes what follows") {
    const auto d = midiChain("transpose", R"("semitones":{"const":12})", boolParam("off", true));
    const auto out = send(d, {press(0, 60), lift(500, 60), press(600, 60), lift(700, 60)}, {.changes = {{160, "off", 1}}});
    CHECK(describe(out) == "0 on 72 100, 160 off 72, 600 on 60 100, 700 off 60");
}

TEST_CASE("chord") {
    const std::vector<MidiEvent> key{press(0, 60), lift(2000, 60)};
    CHECK(describe(send(midiChain("chord"), key)) ==
          "0 on 60 100, 0 on 64 100, 0 on 67 100, 2000 off 60, 2000 off 64, 2000 off 67");
    CHECK(startedKeys(send(midiChain("chord", R"("note2":{"const":0})"), key)) == "60 67");

    const auto strummed = midiChain("chord", R"("strum":{"const":10})");
    CHECK(describe(send(strummed, key)) ==
          "0 on 60 100, 480 on 64 100, 960 on 67 100, 2000 off 60, 2000 off 64, 2000 off 67");
    // What is still to come is left out.
    CHECK(describe(send(strummed, {press(0, 60), lift(600, 60)})) == "0 on 60 100, 480 on 64 100, 600 off 60, 600 off 64");
}

TEST_CASE("scaleQuantize") {
    const auto quantized = [](const std::string& settings, int key) {
        return startedKeys(send(midiChain("scaleQuantize", settings), {press(0, key)}));
    };
    CHECK(quantized("", 64) == "64");
    CHECK(quantized("", 61) == "60");  // As far from 62.
    CHECK(quantized(R"("mode":{"const":"up"})", 61) == "62");
    CHECK(quantized(R"("mode":{"const":"down"})", 66) == "65");
    CHECK(quantized(R"("mode":{"const":"drop"})", 61) == "");
    CHECK(quantized(R"("mode":{"const":"up"},"root":{"const":"D"})", 60) == "61");
    CHECK(quantized(R"("mode":{"const":"up"},"scale":{"const":"minorPentatonic"})", 61) == "63");
}

TEST_CASE("velocityCurve") {
    const auto velocity = [](const std::string& settings, int played) {
        const auto out = send(midiChain("velocityCurve", settings), {press(0, 60, played)});
        REQUIRE(out.size() == 1);
        return int{out[0].bytes[2]};
    };
    CHECK(velocity("", 37) == 37);
    CHECK(velocity(R"("curve":{"const":50})", 64) == 90);   // 1 + 126 * sqrt(0.5)
    CHECK(velocity(R"("curve":{"const":-50})", 64) == 33);  // 1 + 126 * 0.5^2 = 32.5
    CHECK(velocity(R"("min":{"const":40},"max":{"const":80})", 1) == 40);
    CHECK(velocity(R"("min":{"const":127},"max":{"const":1})", 127) == 1);
}

TEST_CASE("noteFilter") {
    const std::vector<MidiEvent> notes{press(0, 40, 20), press(1, 60, 100), press(2, 80, 127), press(3, 61, 100, 1)};
    const auto passed = [&](const std::string& settings) { return startedKeys(send(midiChain("noteFilter", settings), notes)); };
    CHECK(passed("") == "40 60 80 61");
    CHECK(passed(R"("keyLow":{"const":60},"keyHigh":{"const":61})") == "60 61");
    CHECK(passed(R"("velocityLow":{"const":20},"velocityHigh":{"const":100})") == "40 60 61");
    CHECK(passed(R"("channel":{"const":2})") == "61");
}

TEST_CASE("arpeggiator patterns") {
    // Six steps.
    const auto played = [](const std::string& settings) {
        const auto d = midiChain("arpeggiator", R"("rate":{"const":10},)" + settings);
        return startedKeys(send(d, {press(0, 60), press(0, 67), press(0, 64)}, {.length = 28800}));
    };
    CHECK(played(R"("pattern":{"const":"up"})") == "60 64 67 60 64 67");
    CHECK(played(R"("pattern":{"const":"down"})") == "67 64 60 67 64 60");
    CHECK(played(R"("pattern":{"const":"upDown"})") == "60 64 67 64 60 64");
    CHECK(played(R"("pattern":{"const":"played"})") == "60 67 64 60 67 64");
    CHECK(played(R"("pattern":{"const":"chord"})") == "60 64 67 60 64 67 60 64 67 60 64 67 60 64 67 60 64 67");
    CHECK(played(R"("octaves":{"const":2})") == "60 64 67 72 76 79");
    const auto random = R"("pattern":{"const":"random"},"octaves":{"const":4})";
    CHECK(played(random) == played(random));
    CHECK(played(random) != played(std::string(random) + R"(,"seed":{"const":1})"));
}

TEST_CASE("arpeggiator timing") {
    const std::string rate = R"("rate":{"const":10})";
    CHECK(describe(send(midiChain("arpeggiator", rate), {press(101, 60), lift(5000, 60)})) ==
          "101 on 60 100, 2501 off 60, 4901 on 60 100, 7301 off 60");
    CHECK(describe(send(midiChain("arpeggiator", rate + R"(,"swing":{"const":50},"gate":{"const":25})"), {press(0, 60)})) ==
          "0 on 60 100, 1200 off 60, 7200 on 60 100, 8400 off 60, 9600 on 60 100, 10800 off 60");

    SUBCASE("follows the song") {
        const auto d = midiChain("arpeggiator", R"("rate":{"beats":"1/16"})");
        CHECK(describe(send(d, {press(0, 60)}, {.beat = 0.1})) == "3600 on 60 100, 6600 off 60, 9600 on 60 100, 12600 off 60");
        CHECK(describe(send(d, {press(500, 60)}, {.length = 6000})) == "500 on 60 100, 3500 off 60");  // The host is stopped.
        const auto free = midiChain("arpeggiator", R"("rate":{"beats":"1/16"},"sync":{"const":false})");
        CHECK(describe(send(free, {press(500, 60)}, {.length = 6000, .beat = 0.1})) == "500 on 60 100, 3500 off 60");
    }
    SUBCASE("hold keeps the keys until new ones come") {
        const auto d = midiChain("arpeggiator", rate + R"(,"hold":{"const":true})");
        const auto out = send(d, {press(0, 60), lift(100, 60), press(10000, 64), lift(10100, 64)}, {.length = 24000});
        CHECK(startedKeys(out) == "60 60 60 64 64");
    }
}

TEST_CASE("MIDI blocks send the same in every buffer size and end every note") {
    struct Case {
        const BlockSpec* block;
        bool synced;
    };
    std::vector<Case> cases;
    for (const auto* block : midiBlocks()) {
        cases.push_back({block, false});
        if (block->findSetting("rate")) cases.push_back({block, true});
    }
    constexpr int length = 96000;
    constexpr int quietFrom = 72000;

    for (const auto& [block, synced] : cases) {
        CAPTURE(block->name);
        CAPTURE(synced);
        std::mt19937 random(1);
        const auto below = [&](int limit) { return static_cast<int>(random() % static_cast<unsigned>(limit)); };

        std::string settings, parameters = boolParam("off", true);
        std::vector<std::pair<std::string, std::pair<double, double>>> ranges{{"off", {0, 1}}};
        for (const auto& s : block->settings) {
            if (!(s.accepts & acceptsParam) || s.minCount > 3) continue;
            if (synced && s.name == "rate") {
                settings += R"("rate":{"beats":"1/16"},)";
                continue;
            }
            std::string options;
            for (const auto& option : s.options) options += (options.empty() ? "\"" : ",\"") + option + "\"";
            double low = s.min, high = s.max;
            if (s.kind == SettingKind::bool_) low = 0, high = 1;
            if (s.kind == SettingKind::choice) low = 0, high = static_cast<double>(s.options.size() - 1);
            parameters += "," + (s.kind == SettingKind::bool_    ? boolParam(s.name, true)
                                 : s.kind == SettingKind::choice ? choiceParam(s.name, options, s.options[0])
                                 : s.kind == SettingKind::int_   ? intParam(s.name, s.unit, low, high)
                                                                 : floatParam(s.name, s.unit, text(low), text(high)));
            settings += "\"" + s.name + R"(":{"param":")" + s.name + "\"},";
            ranges.push_back({s.name, {low, high}});
        }
        if (!settings.empty()) settings.pop_back();
        const auto d = midiChain(block->name, settings, parameters);

        std::vector<MidiEvent> events;
        std::vector<bool> down(128);
        for (int time = 0; time < quietFrom; time += 1 + below(700)) {
            const int key = 40 + below(40);
            events.push_back(down[static_cast<size_t>(key)] ? lift(time, key) : press(time, key, 1 + below(127)));
            down[static_cast<size_t>(key)] = !down[static_cast<size_t>(key)];
        }
        for (int key = 0; key < 128; ++key)
            if (down[static_cast<size_t>(key)]) events.push_back(lift(quietFrom, key));

        std::vector<Event> changes;
        for (int time = 0; time < quietFrom; time += 1 + below(1500)) {
            const auto& [name, range] = ranges[static_cast<size_t>(below(static_cast<int>(ranges.size())))];
            const bool isWhole = name == "off" || block->findSetting(name)->kind != SettingKind::float_;
            const double value = range.first + (range.second - range.first) * below(1001) / 1000;
            changes.push_back({time, name, isWhole ? std::round(value) : value});
        }
        // Ends what hold keeps.
        changes.push_back({quietFrom + 100, "off", 0});
        changes.push_back({quietFrom + 200, "off", 1});

        const auto expected = send(d, events, {length, 512, changes, 0.3});
        CHECK(expected.size() > 20);
        for (const int bufferSize : {1, 37, 4096}) {
            CAPTURE(bufferSize);
            CHECK(describe(send(d, events, {length, bufferSize, changes, 0.3})) == describe(expected));
        }

        std::map<int, int> sounding;
        bool matched = true;
        for (const auto& event : expected) {
            const bool isOn = (event.bytes[0] & 0xF0) == 0x90;
            auto& count = sounding[event.bytes[1]];
            matched = matched && count == (isOn ? 0 : 1);
            count = isOn ? 1 : 0;
        }
        CHECK(matched);
        for (const auto& [key, count] : sounding) CHECK(count == 0);
    }
}

TEST_CASE("MIDI blocks play the voices behind them") {
    Document d;
    d.isInstrument = true;
    d.nodes = node("t", "transpose", R"("semitones":{"const":12})") + "," + node("v", "voices", R"("subgraph":{"const":"body"})");
    d.edges = edge("input_keys:midiOut", "t:midiIn") + "," + edge("t:midiOut", "v:midiIn") + "," + edge("v:out", "output_main:in");
    d.subgraphs = subgraph("body", node("o", "oscillator", R"("shape":{"const":"sine"},"level":{"const":0})"),
                           edge("sub_in:midiOut", "o:midiIn") + "," + edge("o:out", "sub_out:in"));
    const auto engine = makeEngine(d);
    engine->activate(48000, 9600);
    auto audio = constant(9600, 0, 0);
    const HostOutput output{{audio[0].data(), audio[1].data()}};
    const std::vector<MidiEvent> keys{press(0, 69)};
    engine->process({{}, {&output, 1}, {}, 9600, 120, true, std::nullopt, keys});
    CHECK(std::fabs(amplitudeAt(audio[0], 880.0 / 48000) - 1) < 0.01);
    CHECK(amplitudeAt(audio[0], 440.0 / 48000) < 0.01);

    SUBCASE("but not inside them") {
        d.subgraphs = replaceAll(d.subgraphs, R"("nodes":[)", R"("nodes":[)" + node("inner", "transpose") + ",");
        CHECK(codes(d) == "E_VOICES");
    }
    SUBCASE("and not modulation sources") {
        d.nodes += "," + node("e", "envelope");
        CHECK(codes(d) == "");
        d.edges += "," + edge("t:midiOut", "e:midiIn");
        CHECK(codes(d) == "E_PORT");
    }
}
