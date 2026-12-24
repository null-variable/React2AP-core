// Plays notes through the voices block and the sound sources inside it.
#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <memory>
#include <string>
#include <vector>

#include "dsp/noise_filter.h"
#include "rendering.h"
#include "resources/sample.h"
#include "resources/wavetable.h"

using namespace react2ap;
using namespace react2ap::test;

namespace {

const std::string sineAtFull = R"("shape":{"const":"sine"},"level":{"const":0})";

// The keys used here lie octaves apart around A4, so amplitudeAt tells them apart exactly.
constexpr double hertz(double frequency) { return frequency / 48000; }

// An instrument whose voices play the oscillator o. `sources` are further nodes inside the voice, and
// those with a MIDI input are named in `listeners`.
Document instrument(const std::string& voicesSettings, const std::string& oscillator, const std::string& sources = "",
                    const std::vector<std::string>& listeners = {}) {
    Document d;
    d.isInstrument = true;
    d.nodes = node("v", "voices", R"("subgraph":{"const":"body"})" + (voicesSettings.empty() ? "" : "," + voicesSettings));
    d.edges = edge("input_keys:midiOut", "v:midiIn") + "," + edge("v:out", "output_main:in");
    auto edges = edge("sub_in:midiOut", "o:midiIn") + "," + edge("o:out", "sub_out:in");
    for (const auto& listener : listeners) edges += "," + edge("sub_in:midiOut", listener + ":midiIn");
    d.subgraphs = subgraph("body", node("o", "oscillator", oscillator) + (sources.empty() ? "" : "," + sources), edges);
    return d;
}

// The level is silent at 0 and full at 1 of the envelope.
Document withEnvelope(const std::string& voicesSettings, const std::string& envelope) {
    return instrument(voicesSettings,
                      R"("shape":{"const":"sine"},"level":{"mod":"e","amount":0.9090909,"base":{"const":-120}})",
                      node("e", "envelope", envelope), {"e"});
}

// The events are in time order. The engine is active.
Stereo play(Engine& engine, const std::vector<MidiEvent>& events, int length, int bufferSize) {
    auto audio = constant(length, 0, 0);
    allocations = 0;
    for (int start = 0; start < length; start += bufferSize) {
        const int frames = std::min(bufferSize, length - start);
        std::vector<MidiEvent> now;
        for (auto event : events) {
            if (event.time < start || event.time >= start + frames) continue;
            event.time -= start;
            now.push_back(event);
        }
        const HostOutput output{{audio[0].data() + start, audio[1].data() + start}};
        countAllocations = true;
        engine.process({{}, {&output, 1}, {}, frames, 120, true, std::nullopt, now});
        countAllocations = false;
    }
    CHECK(allocations == 0);
    return audio;
}

Stereo play(const Document& d, const std::vector<MidiEvent>& events, int length = 14400, int bufferSize = 512) {
    const auto engine = makeEngine(d);
    engine->activate(48000, bufferSize);
    return play(*engine, events, length, bufferSize);
}

MidiEvent press(int time, int key, int velocity = 127, int channel = 0) { return midiAt(time, 0x90 | channel, key, velocity); }
MidiEvent lift(int time, int key, int channel = 0) { return midiAt(time, 0x80 | channel, key); }

float loudest(const Stereo& audio, size_t from, size_t to) {
    float largest = 0;
    for (const auto& channel : audio)
        for (size_t i = from; i < to; ++i) largest = std::max(largest, std::fabs(channel[i]));
    return largest;
}

// Compares the last 4800 samples with the expected amplitudes at 220, 440 and 880 Hz.
void checkNotes(const Stereo& audio, double at220, double at440, double at880) {
    CHECK(std::fabs(amplitudeAt(audio[0], hertz(220)) - at220) < 0.01);
    CHECK(std::fabs(amplitudeAt(audio[0], hertz(440)) - at440) < 0.01);
    CHECK(std::fabs(amplitudeAt(audio[0], hertz(880)) - at880) < 0.01);
}

}  // namespace

TEST_CASE("a voice starts at the sample of its note and fades out after the release") {
    const auto out = play(instrument("", sineAtFull + R"(,"phase":{"const":90})"), {press(101, 69), lift(7001, 69)});
    CHECK(loudest(out, 0, 101) == 0);
    CHECK(std::fabs(out[0][101] - 1) < 1e-3f);
    CHECK(loudest(out, 6800, 7001) > 0.99f);
    CHECK(loudest(out, 7001, 7241) > 0.5f);
    CHECK(loudest(out, 7241, 14400) == 0);
}

TEST_CASE("oscillator shapes") {
    const auto amplitude = [](const std::string& settings, int key, double frequency) {
        const auto out = play(instrument("", R"("level":{"const":0},)" + settings), {press(0, key)});
        return amplitudeAt(out[0], hertz(frequency));
    };
    const double pi = std::numbers::pi;
    CHECK(std::fabs(amplitude(R"("shape":{"const":"sine"})", 69, 440) - 1) < 0.01);
    CHECK(std::fabs(amplitude(R"("shape":{"const":"saw"})", 69, 440) - 2 / pi) < 0.01);
    CHECK(std::fabs(amplitude(R"("shape":{"const":"saw"})", 69, 880) - 1 / pi) < 0.01);
    CHECK(std::fabs(amplitude(R"("shape":{"const":"triangle"})", 69, 440) - 8 / (pi * pi)) < 0.01);
    CHECK(std::fabs(amplitude(R"("shape":{"const":"square"})", 69, 440) - 4 / pi) < 0.01);
    CHECK(amplitude(R"("shape":{"const":"square"})", 69, 880) < 0.01);
    CHECK(std::fabs(amplitude(R"("shape":{"const":"sine"},"transpose":{"const":12})", 69, 880) - 1) < 0.01);
    CHECK(std::fabs(amplitude(R"("shape":{"const":"sine"},"keyTrack":{"const":false},"transpose":{"const":9})", 81, 440) - 1) < 0.01);

    // The fourth harmonic of 7040 Hz would fold to 19840 Hz.
    CHECK(amplitude(R"("shape":{"const":"saw"})", 117, 7040) > 0.6);
    CHECK(amplitude(R"("shape":{"const":"saw"})", 117, 19840) < 1e-3);
}

TEST_CASE("a bypassed oscillator is silent") {
    auto d = instrument("", sineAtFull);
    d.subgraphs = replaceAll(d.subgraphs, R"("type":"oscillator","version":1,"bypass":null)",
                             R"("type":"oscillator","version":1,"bypass":{"const":true})");
    CHECK(loudest(play(d, {press(0, 69)}), 0, 14400) == 0);
}

TEST_CASE("voices play several notes and steal when there are too many") {
    const std::vector<MidiEvent> notes{press(0, 57), press(100, 69), press(4800, 81)};
    checkNotes(play(instrument("", sineAtFull), notes), 1, 1, 1);
    checkNotes(play(instrument(R"("count":{"const":2})", sineAtFull), notes), 0, 1, 1);

    SUBCASE("the quietest") {
        // From -36 dB up to -3 dB with the velocity.
        const auto d = instrument(R"("count":{"const":2},"steal":{"const":"quietest"})",
                                  R"("shape":{"const":"sine"},"level":{"mod":"s","amount":0.25,"base":{"const":-36}})",
                                  node("s", "voice"));
        const double full = std::pow(10.0, -3 / 20.0);
        checkNotes(play(d, {press(0, 57), press(100, 69, 1), press(14400, 81)}, 24000), full, 0, full);
    }
    SUBCASE("a released one first") {
        const auto d = withEnvelope(R"("count":{"const":2})",
                                    R"("attack":{"const":0.1},"sustain":{"const":100},"release":{"const":20000})");
        checkNotes(play(d, {press(0, 57), press(100, 69), lift(2400, 69), press(4800, 81)}), 1, 0, 1);
    }
}

TEST_CASE("mono and legato play the last key that is held") {
    for (const std::string mode : {"mono", "legato"}) {
        CAPTURE(mode);
        const auto d = instrument(R"("mode":{"const":")" + mode + "\"}", sineAtFull);
        checkNotes(play(d, {press(0, 69), press(4000, 57)}), 0 + 1, 0, 0);
        checkNotes(play(d, {press(0, 69), press(2000, 57), lift(6000, 57)}), 0, 1, 0);
        checkNotes(play(d, {press(0, 69), press(2000, 57), lift(6000, 69)}), 1, 0, 0);
        CHECK(loudest(play(d, {press(0, 69), press(2000, 57), lift(5000, 57), lift(6000, 69)}), 6300, 14400) == 0);
    }
}

TEST_CASE("only mono restarts the envelope while a key is held") {
    const auto second = [](const std::string& mode) {
        const auto d = withEnvelope(R"("mode":{"const":")" + mode + "\"}",
                                    R"("attack":{"const":0.1},"decay":{"const":100},"sustain":{"const":0})");
        return loudest(play(d, {press(0, 69), press(9600, 57)}), 9600, 14400);
    };
    CHECK(second("mono") > 0.5f);
    CHECK(second("legato") < 1e-4f);
}

TEST_CASE("glide moves evenly in semitones") {
    const auto out = play(instrument(R"("mode":{"const":"legato"},"glideMs":{"const":1000})", sineAtFull),
                          {press(0, 57), press(9600, 81)}, 67200);
    int periods = 0;
    for (size_t i = 9600 + 24000 - 1200; i < 9600 + 24000 + 1200; ++i)
        if (out[0][i - 1] < 0 && out[0][i] >= 0) ++periods;
    CHECK(std::abs(periods - 22) <= 1);  // 440 Hz halfway.
    checkNotes(out, 0, 0, 1);
}

TEST_CASE("pitch bend reaches notes before and after their start") {
    const auto d = instrument(R"("bendRange":{"const":12})", sineAtFull);
    checkNotes(play(d, {midiAt(0, 0xE0, 127, 127), press(100, 69)}), 0, 0, 1);
    checkNotes(play(d, {press(0, 69), midiAt(100, 0xE0, 0, 0)}), 1, 0, 0);
}

TEST_CASE("the pedal and the channel messages that end notes") {
    const auto d = instrument("", sineAtFull);
    const auto down = midiAt(0, 0xB0, 64, 127);
    checkNotes(play(d, {down, press(100, 69), lift(200, 69)}), 0, 1, 0);
    CHECK(loudest(play(d, {down, press(100, 69), lift(200, 69), midiAt(5000, 0xB0, 64, 0)}), 5240, 14400) == 0);
    CHECK(loudest(play(d, {press(100, 69), midiAt(5000, 0xB0, 123)}), 5240, 14400) == 0);
    CHECK(loudest(play(d, {down, press(100, 69), midiAt(5000, 0xB0, 120)}), 5240, 14400) == 0);
}

TEST_CASE("MPE bends each note on its own and all of them with the master channel") {
    const auto d = instrument(R"("mpe":{"const":true},"bendRange":{"const":12})", sineAtFull);
    // A quarter of 48 semitones up.
    const auto bend = midiAt(0, 0xE1, 0, 80);
    checkNotes(play(d, {bend, press(100, 57, 127, 1), press(100, 81, 127, 2)}), 0, 1, 1);
    checkNotes(play(d, {press(100, 57, 127, 1), press(100, 69, 127, 2), midiAt(200, 0xE0, 127, 127)}), 0, 1, 1);
}

TEST_CASE("unison spreads the copies of a note over pitch and sides") {
    const auto together = play(instrument(R"("unison":{"const":2},"unisonDetune":{"const":0},"unisonSpread":{"const":0})",
                                          sineAtFull), {press(0, 69)});
    CHECK(std::fabs(amplitudeAt(together[0], hertz(440)) - std::numbers::sqrt2) < 0.01);

    const auto apart = play(instrument(R"("unison":{"const":2},"unisonDetune":{"const":100},"unisonSpread":{"const":100})",
                                       sineAtFull), {press(0, 69)});
    const double quarterTone = std::exp2(0.5 / 12);
    CHECK(std::fabs(amplitudeAt(apart[0], hertz(440 / quarterTone)) - 1) < 0.02);
    CHECK(std::fabs(amplitudeAt(apart[1], hertz(440 * quarterTone)) - 1) < 0.02);
}

TEST_CASE("the voice source") {
    // The value of the source, from the level it gives.
    const auto valueOf = [](const std::string& source, std::vector<MidiEvent> events) {
        const auto d = instrument("", R"("shape":{"const":"sine"},"level":{"mod":"s","amount":0.25,"base":{"const":-36}})",
                                  node("s", "voice", R"("source":{"const":")" + source + "\"}"));
        return (20 * std::log10(amplitudeAt(play(d, events)[0], hertz(440))) + 36) / 33;
    };
    const auto isNear = [](double value, double expected) { return std::fabs(value - expected) < 0.005; };
    CHECK(isNear(valueOf("pitch", {press(0, 69)}), 0.15));
    CHECK(isNear(valueOf("velocity", {press(0, 69, 64)}), 64 / 127.0));
    CHECK(isNear(valueOf("gate", {press(0, 69)}), 1));
    CHECK(isNear(valueOf("pressure", {press(0, 69), midiAt(100, 0xD0, 127)}), 1));
    CHECK(isNear(valueOf("pressure", {press(0, 69), midiAt(100, 0xA0, 69, 64), midiAt(200, 0xD0, 127)}), 64 / 127.0));
    CHECK(isNear(valueOf("timbre", {midiAt(0, 0xB0, 74, 127), press(100, 69)}), 1));

    const double first = valueOf("random", {press(0, 69)});
    CHECK(std::fabs(first) <= 1.005);
    CHECK(first == valueOf("random", {press(0, 69)}));
    CHECK(!isNear(first, valueOf("random", {press(0, 69), lift(1000, 69), press(4000, 69)})));
}

TEST_CASE("every note has its own modulation sources") {
    const auto d = instrument("", R"("shape":{"const":"sine"},"level":{"mod":"l","amount":0.2,"base":{"const":-24}})",
                              node("l", "lfo", R"("rate":{"const":7})"));
    CHECK(largestDifference(play(d, {press(1600, 69)}), delayed(play(d, {press(0, 69)}), 1600)) < 1e-6f);
}

TEST_CASE("voices do not depend on the buffer size") {
    const std::vector<MidiEvent> events{press(5, 57), press(333, 69, 90), midiAt(700, 0xE0, 10, 100), lift(1201, 57),
                                        press(1999, 81), press(2003, 64), midiAt(2500, 0xB0, 64, 127), lift(3100, 69),
                                        press(4001, 60, 20), midiAt(5003, 0xB0, 64, 0), lift(7000, 81), lift(7001, 64)};
    for (const std::string mode : {"poly", "mono", "legato"}) {
        CAPTURE(mode);
        const auto d = withEnvelope(R"("count":{"const":3},"unison":{"const":2},"glideMs":{"const":30},"mode":{"const":")" + mode + "\"}",
                                    R"("release":{"const":50})");
        const auto whole = play(d, events);
        CHECK(loudest(whole, 0, 14400) > 0.1f);
        for (const int size : {1, 37, 1000}) {
            CAPTURE(size);
            CHECK(largestDifference(play(d, events, 14400, size), whole) < 1e-5f);
        }
    }
}

namespace {

Document fmInstrument(const std::string& settings, const std::string& sources = "") {
    auto d = instrument("", R"("level":{"const":0},)" + settings, sources);
    d.subgraphs = replaceAll(d.subgraphs, R"("type":"oscillator")", R"("type":"fm")");
    return d;
}

// Noise straight to the output of an effect whose input is not used.
Document noiseEffect(const std::string& settings, const std::string& parameters = "") {
    Document d;
    d.parameters = parameters;
    d.nodes = node("n", "noise", settings);
    d.edges = edge("n:out", "output_main:in");
    return d;
}

double rms(const Channel& channel) {
    double sum = 0;
    for (const float x : channel) sum += static_cast<double>(x) * static_cast<double>(x);
    return std::sqrt(sum / static_cast<double>(channel.size()));
}

}  // namespace

TEST_CASE("fm algorithms follow their formulas") {
    const std::array<double, 4> ratios{1, 2, 3, 0.5}, levels{0.8, 0.1, 0.15, 0.2};
    std::string settings = R"("feedback":{"const":60})";
    for (size_t n = 0; n < 4; ++n) {
        const auto number = std::to_string(n + 1);
        settings += ",\"ratio" + number + "\":{\"const\":" + std::to_string(ratios[n]) + "},\"level" + number +
                    "\":{\"const\":" + std::to_string(levels[n] * 100) + "}";
    }
    const double pi = std::numbers::pi;
    for (int algorithm = 1; algorithm <= 8; ++algorithm) {
        CAPTURE(algorithm);
        const auto out = play(fmInstrument(R"("algorithm":{"const":")" + std::to_string(algorithm) + "\"}," + settings),
                              {press(0, 69)}, 4800);
        Stereo expected = constant(4800, 0, 0);
        double last = 0, before = 0;
        for (size_t i = 0; i < 4800; ++i) {
            // An operator with the sum of its modulators, each already scaled by its level.
            const auto wave = [&](size_t n, double sum) {
                return levels[n - 1] * std::sin(2 * pi * hertz(440) * ratios[n - 1] * static_cast<double>(i) + 4 * pi * sum);
            };
            const double raw = std::sin(2 * pi * hertz(440) * ratios[3] * static_cast<double>(i) + 0.6 * pi * (last + before) / 2);
            before = last;
            last = raw;
            const double four = levels[3] * raw;
            double value = 0;
            switch (algorithm) {
                case 1: value = wave(1, wave(2, wave(3, four))); break;
                case 2: value = wave(1, wave(2, four + wave(3, 0))); break;
                case 3: value = wave(1, four + wave(2, wave(3, 0))); break;
                case 4: value = wave(1, wave(3, four) + wave(2, 0)); break;
                case 5: value = (wave(3, four) + wave(1, wave(2, 0))) / 2; break;
                case 6: value = (wave(3, four) + wave(2, four) + wave(1, four)) / 3; break;
                case 7: value = (wave(3, four) + wave(2, 0) + wave(1, 0)) / 3; break;
                default: value = (four + wave(3, 0) + wave(2, 0) + wave(1, 0)) / 4;
            }
            expected[0][i] = expected[1][i] = static_cast<float>(value);
        }
        CHECK(largestDifference(out, expected) < 2e-3f);
    }
}

TEST_CASE("fm does not depend on the buffer size, also while it changes") {
    auto d = fmInstrument(R"("algorithm":{"param":"way"},"level2":{"mod":"l","amount":0.4,"base":{"const":30}},)"
                          R"("ratio2":{"mod":"l","amount":0.05,"base":{"const":2}},"level4":{"const":40},"feedback":{"const":80})",
                          node("l", "lfo", R"("rate":{"const":7})"));
    d.parameters = choiceParam("way", R"("1","2","3","4","5","6","7","8")", "3");
    const std::vector<MidiEvent> events{press(5, 57), midiAt(700, 0xE0, 10, 100), press(1999, 81), lift(3100, 57)};
    const auto whole = play(d, events);
    CHECK(loudest(whole, 0, 14400) > 0.1f);
    for (const int size : {1, 37, 1000}) {
        CAPTURE(size);
        CHECK(largestDifference(play(d, events, 14400, size), whole) < 1e-4f);
    }
}

namespace {

using Table = std::shared_ptr<const Wavetable>;

const std::string wavesResource = R"({"id":"waves","kind":"wavetable","default":null,"userSelectable":true})";

Document tableInstrument(const std::string& settings, const std::string& sources = "") {
    auto d = instrument("", R"("table":{"resource":"waves"},"level":{"const":0},)" + settings, sources);
    d.subgraphs = replaceAll(d.subgraphs, R"("type":"oscillator")", R"("type":"wavetable")");
    d.resources = wavesResource;
    return d;
}

// Frame n holds only harmonic n + 1, at full level.
Table harmonicFrames(int frames) {
    std::vector<float> samples;
    for (int n = 1; n <= frames; ++n)
        for (int i = 0; i < 2048; ++i) samples.push_back(static_cast<float>(std::sin(2 * std::numbers::pi * n * i / 2048)));
    return std::make_shared<Wavetable>(samples, 2048);
}

Stereo playTable(const Document& d, const Table& table, const std::vector<MidiEvent>& events, int bufferSize = 512) {
    const auto engine = makeEngine(d);
    REQUIRE(engine->setWavetable("waves", table));
    engine->activate(48000, bufferSize);
    return play(*engine, events, 14400, bufferSize);
}

}  // namespace

TEST_CASE("the wavetable position blends neighbouring frames") {
    const auto table = harmonicFrames(3);
    const auto check = [&](const std::string& position, double first, double second, double third) {
        CAPTURE(position);
        const auto out = playTable(tableInstrument(R"("position":{"const":)" + position + "}"), table, {press(0, 69)});
        CHECK(std::fabs(amplitudeAt(out[0], hertz(440)) - first) < 0.01);
        CHECK(std::fabs(amplitudeAt(out[0], hertz(880)) - second) < 0.01);
        CHECK(std::fabs(amplitudeAt(out[0], hertz(1320)) - third) < 0.01);
    };
    check("0", 1, 0, 0);
    check("12.5", 0.75, 0.25, 0);
    check("50", 0, 1, 0);
    check("75", 0, 0.5, 0.5);
    check("100", 0, 0, 1);
}

TEST_CASE("a wavetable does not alias") {
    std::vector<float> saw(2048);
    for (size_t i = 0; i < saw.size(); ++i) saw[i] = static_cast<float>(i) / 1024 - 1;
    const auto out = playTable(tableInstrument(R"("position":{"const":0})"), std::make_shared<Wavetable>(saw, 2048), {press(0, 117)});
    const double fundamental = amplitudeAt(out[0], hertz(7040));
    CHECK(fundamental > 0.6);
    // Where harmonics 4 to 6 of 7040 Hz would fold to.
    for (const double folded : {19840.0, 12800.0, 5760.0}) CHECK(amplitudeAt(out[0], hertz(folded)) < fundamental * 1e-4);
}

TEST_CASE("a wavetable is silent while its resource is empty and fades to a new table") {
    const auto engine = makeEngine(tableInstrument(R"("position":{"const":0})"));
    engine->activate(48000, 512);
    CHECK(loudest(play(*engine, {press(0, 69)}, 4800, 512), 0, 4800) == 0);

    engine->setWavetable("waves", harmonicFrames(1));
    const auto in = play(*engine, {}, 9600, 512);
    CHECK(std::fabs(amplitudeAt(in[0], hertz(440)) - 1) < 0.01);
    // A sine at 440 Hz moves by up to 0.058 per sample.
    CHECK(largestStep(in[0]) < 0.065f);

    engine->setWavetable("waves", nullptr);
    const auto out = play(*engine, {}, 9600, 512);
    CHECK(loudest(out, 0, 240) > 0.4f);
    CHECK(largestStep(out[0]) < 0.065f);
    CHECK(loudest(out, 4800, 9600) == 0);
}

TEST_CASE("a wavetable does not depend on the buffer size") {
    const auto d = tableInstrument(R"("position":{"mod":"l","amount":0.5,"base":{"const":50}},"unison":{"const":3},)"
                                   R"("randomPhase":{"const":true},"fine":{"mod":"l","amount":0.2,"base":{"const":0}})",
                                   node("l", "lfo", R"("rate":{"const":7})"));
    const auto table = harmonicFrames(5);
    const std::vector<MidiEvent> events{press(5, 57), midiAt(700, 0xE0, 10, 100), press(1999, 81), lift(3100, 57)};
    const auto whole = playTable(d, table, events);
    CHECK(loudest(whole, 0, 14400) > 0.1f);
    for (const int size : {1, 37, 1000}) {
        CAPTURE(size);
        CHECK(largestDifference(playTable(d, table, events, size), whole) < 1e-5f);
    }
}

TEST_CASE("a resource setting takes only its own kind") {
    auto d = tableInstrument(R"("position":{"const":0})");
    CHECK(codes(d) == "");
    d.resources = replaceAll(d.resources, R"("kind":"wavetable")", R"("kind":"impulse")");
    CHECK(codes(d) == "E_UNIT");

    auto room = chain("convolution", R"("ir":{"resource":"waves"})");
    room.resources = wavesResource;
    CHECK(codes(room) == "E_UNIT");
}

namespace {

Document samplerInstrument(const std::string& settings, const std::string& voicesSettings = "", const std::string& sources = "",
                           const std::vector<std::string>& listeners = {}) {
    auto d = instrument(voicesSettings, R"("zone1Sample":{"resource":"sound"})" + (settings.empty() ? "" : "," + settings),
                        sources, listeners);
    if (settings.find("\"level\"") == std::string::npos)
        d.subgraphs = replaceAll(d.subgraphs, R"("zone1Sample")", R"("level":{"const":0},"zone1Sample")");
    d.subgraphs = replaceAll(d.subgraphs, R"("type":"oscillator")", R"("type":"sampler")");
    d.resources = R"({"id":"sound","kind":"sample","default":null,"userSelectable":true})";
    return d;
}

std::shared_ptr<const Sample> sampleOf(const std::vector<float>& samples, double rate = 48000) {
    return std::make_shared<Sample>(std::vector<std::vector<float>>{samples}, rate);
}

std::shared_ptr<const Sample> sineSample(double frequency, size_t length, double rate = 48000) {
    std::vector<float> samples(length);
    for (size_t i = 0; i < length; ++i)
        samples[i] = static_cast<float>(std::sin(2 * std::numbers::pi * frequency / rate * static_cast<double>(i)));
    return sampleOf(samples, rate);
}

Stereo playSample(const Document& d, const std::shared_ptr<const Sample>& sample, const std::vector<MidiEvent>& events,
                  int bufferSize = 512) {
    const auto engine = makeEngine(d);
    REQUIRE(engine->setSample("sound", sample));
    engine->activate(48000, bufferSize);
    return play(*engine, events, 14400, bufferSize);
}

}  // namespace

TEST_CASE("a sampler follows the key, whatever the rate of the file is") {
    const auto d = samplerInstrument(R"("zone1Root":{"const":69})");
    for (const double rate : {24000.0, 48000.0, 96000.0}) {
        CAPTURE(rate);
        const auto sample = sineSample(440, static_cast<size_t>(rate), rate);
        checkNotes(playSample(d, sample, {press(0, 57)}), 1, 0, 0);
        checkNotes(playSample(d, sample, {press(0, 69)}), 0, 1, 0);
        checkNotes(playSample(d, sample, {press(0, 81)}), 0, 0, 1);
    }
    const auto fixed = samplerInstrument(R"("zone1Root":{"const":69},"keyTrack":{"const":false})");
    checkNotes(playSample(fixed, sineSample(440, 48000), {press(0, 81)}), 0, 1, 0);
}

TEST_CASE("a sampler played higher leaves out what would fold") {
    // Two octaves up, 9000 Hz becomes 36000 Hz and would fold to 12000 Hz.
    const auto out = playSample(samplerInstrument(""), sineSample(9000, 96000), {press(0, 84)});
    CHECK(amplitudeAt(out[0], hertz(12000)) < 1e-3);
}

TEST_CASE("a sampler starts at the sample of its note and ends with the file") {
    std::vector<float> ramp(4800);
    for (size_t i = 0; i < ramp.size(); ++i) ramp[i] = 0.1f + static_cast<float>(i) / 9600;
    const auto forward = playSample(samplerInstrument(""), sampleOf(ramp), {press(101, 60)});
    CHECK(loudest(forward, 0, 101) == 0);
    for (const size_t i : {0, 1000, 4799}) CHECK(std::fabs(forward[0][101 + i] - ramp[i]) < 1e-4f);
    CHECK(loudest(forward, 101 + 4800 + 8, 14400) == 0);

    const auto late = playSample(samplerInstrument(R"("start":{"const":50})"), sampleOf(ramp), {press(101, 60)});
    CHECK(std::fabs(late[0][101] - ramp[2400]) < 1e-4f);
    CHECK(loudest(late, 101 + 2400 + 8, 14400) == 0);

    const auto backward = playSample(samplerInstrument(R"("reverse":{"const":true})"), sampleOf(ramp), {press(101, 60)});
    for (const size_t i : {0, 1000, 4799}) CHECK(std::fabs(backward[0][101 + i] - ramp[4799 - i]) < 1e-4f);
}

TEST_CASE("sampler zones are chosen by key and velocity and sound together") {
    const auto d = samplerInstrument(
        R"("zones":{"const":3},"keyTrack":{"const":false},"zone1KeyHigh":{"const":60},)"
        R"("zone2Sample":{"resource":"sound"},"zone2KeyLow":{"const":60},"zone2VelocityLow":{"const":100},"zone2Gain":{"const":-20})");
    CHECK(codes(d) == "");  // The third zone has no sample.
    const auto levelOf = [&](int key, int velocity) {
        return playSample(d, sampleOf(std::vector<float>(14400, 0.5f)), {press(0, key, velocity)})[0][7000];
    };
    CHECK(std::fabs(levelOf(59, 127) - 0.5f) < 1e-3f);
    CHECK(std::fabs(levelOf(60, 99) - 0.5f) < 1e-3f);
    CHECK(std::fabs(levelOf(60, 100) - 0.55f) < 1e-3f);
    CHECK(std::fabs(levelOf(61, 100) - 0.05f) < 1e-3f);
    CHECK(levelOf(61, 99) == 0);
}

TEST_CASE("only a one-shot plays on after the release") {
    const auto sample = sampleOf(std::vector<float>(9600, 0.5f));
    const std::vector<MidiEvent> events{press(0, 60), lift(1000, 60)};
    for (const std::string mode : {"normal", "loop"}) {
        CAPTURE(mode);
        const auto out = playSample(samplerInstrument(R"("playback":{"const":")" + mode + "\"}"), sample, events);
        CHECK(loudest(out, 0, 1000) > 0.49f);
        CHECK(loudest(out, 1240, 14400) == 0);
    }
    const auto d = samplerInstrument(R"("playback":{"const":"oneShot"})");
    const auto whole = playSample(d, sample, events);
    CHECK(std::fabs(whole[0][9500] - 0.5f) < 1e-3f);
    CHECK(loudest(whole, 9608, 14400) == 0);
    for (const int size : {1, 37, 1000}) {
        CAPTURE(size);
        CHECK(largestDifference(playSample(d, sample, events, size), whole) < 1e-5f);
    }
    // A release at the very sample of the start does not end it either.
    CHECK(std::fabs(playSample(d, sample, {press(0, 60), lift(0, 60)})[0][9500] - 0.5f) < 1e-3f);
}

TEST_CASE("a sampler loop goes on without a jump") {
    // Periods of 100 samples, so both ends of the loop have the same phase.
    const auto sample = sineSample(480, 4800);
    for (const std::string reverse : {"false", "true"}) {
        CAPTURE(reverse);
        const auto out = playSample(samplerInstrument(R"("playback":{"const":"loop"},"loopStart":{"const":25},"loopEnd":{"const":75},"reverse":{"const":)" +
                                                      reverse + "}"),
                                    sample, {press(0, 60)});
        CHECK(std::fabs(amplitudeAt(out[0], hertz(480)) - 1) < 0.01);
        CHECK(largestStep(out[0]) < 0.066f);
    }
    // Nothing lies before a loop over the whole file, so there is nothing to fade to.
    for (const std::string reverse : {"false", "true"}) {
        CAPTURE(reverse);
        const auto whole = playSample(samplerInstrument(R"("playback":{"const":"loop"},"reverse":{"const":)" + reverse + "}"),
                                      sampleOf(std::vector<float>(4800, 0.5f)), {press(0, 60)});
        CHECK(std::fabs(whole[0][4700] - 0.5f) < 1e-3f);
        CHECK(std::fabs(whole[0][9500] - 0.5f) < 1e-3f);
    }
    // An empty loop is made 10 ms long.
    const auto shortest = playSample(samplerInstrument(R"("playback":{"const":"loop"},"loopStart":{"const":50},"loopEnd":{"const":0})"),
                                     sampleOf(std::vector<float>(4800, 0.5f)), {press(0, 60)});
    CHECK(std::fabs(shortest[0][14000] - 0.5f) < 1e-3f);
}

TEST_CASE("a sampler is silent while its resource is empty and fades when that changes") {
    const auto engine = makeEngine(samplerInstrument(""));
    engine->activate(48000, 512);
    CHECK(loudest(play(*engine, {press(0, 60)}, 4800, 512), 0, 4800) == 0);
    engine->setSample("sound", sampleOf(std::vector<float>(48000, 0.5f)));
    CHECK(loudest(play(*engine, {press(0, 60)}, 4800, 512), 4000, 4800) > 0.49f);
    engine->setSample("sound", nullptr);
    const auto out = play(*engine, {}, 4800, 512);
    CHECK(largestStep(out[0]) < 0.01f);
    CHECK(loudest(out, 300, 4800) == 0);
}

TEST_CASE("a sampler does not depend on the buffer size") {
    const auto sample = sineSample(480, 4800);
    const std::vector<MidiEvent> events{press(5, 57), midiAt(700, 0xE0, 10, 100), press(1999, 81), press(3007, 64), lift(3100, 57)};
    for (const std::string mode : {"poly", "mono"}) {
        CAPTURE(mode);
        const auto d = samplerInstrument(
            R"("playback":{"const":"loop"},"loopStart":{"const":20},"loopEnd":{"const":61},"loopCrossfade":{"const":20},)"
            R"("fine":{"mod":"l","amount":0.4,"base":{"const":0}},"level":{"mod":"l","amount":0.05,"base":{"const":-12}})",
            R"("mode":{"const":")" + mode + "\"}", node("l", "lfo", R"("rate":{"const":7})"));
        const auto whole = playSample(d, sample, events);
        CHECK(loudest(whole, 0, 14400) > 0.1f);
        for (const int size : {1, 37, 1000}) {
            CAPTURE(size);
            CHECK(largestDifference(playSample(d, sample, events, size), whole) < 1e-5f);
        }
    }
}

TEST_CASE("noise colors have the right slope and level at every sample rate") {
    for (const double rate : {44100.0, 48000.0, 96000.0, 192000.0})
        for (const bool isBrown : {false, true}) {
            CAPTURE(rate);
            CAPTURE(isBrown);
            NoiseFilter filter;
            filter.prepare(isBrown, rate);
            std::vector<double> response(static_cast<size_t>(rate * 2));
            double energy = 0;
            for (size_t i = 0; i < response.size(); ++i) {
                response[i] = static_cast<double>(filter.next(i == 0 ? 1.0f : 0.0f));
                energy += response[i] * response[i];
            }
            CHECK(std::fabs(10 * std::log10(energy)) < 0.05);

            double lowest = 1e9, highest = -1e9;
            for (int n = 0; n <= 20; ++n) {
                const double frequency = 20 * std::pow(1000.0, n / 20.0);
                const auto turn = std::polar(1.0, -2 * std::numbers::pi * frequency / rate);
                std::complex<double> sum = 0;
                for (size_t i = response.size(); i-- > 0;) sum = sum * turn + response[i];
                const double level = 20 * std::log10(std::abs(sum)) + (isBrown ? 20 : 10) * std::log10(frequency / 1000);
                lowest = std::min(lowest, level);
                highest = std::max(highest, level);
            }
            CHECK((highest - lowest) / 2 < 0.5);
        }
}

TEST_CASE("noise sounds without notes, at the same level in every color") {
    const auto silence = constant(480000, 0, 0);
    for (const std::string color : {"white", "pink", "brown"}) {
        CAPTURE(color);
        const auto out = render(noiseEffect(R"("color":{"const":")" + color + "\"}"), silence);
        // Slow parts of brown noise need a long time to even out.
        const double tolerance = color == "brown" ? 1.0 : 0.3;
        for (const auto& channel : out) CHECK(std::fabs(20 * std::log10(rms(channel)) + 12) < tolerance);
    }
}

TEST_CASE("noise settings") {
    const auto silence = constant(24000, 0, 0);
    const auto usual = render(noiseEffect(""), silence);
    CHECK(largestDifference(usual, render(noiseEffect(""), silence)) == 0);
    CHECK(largestDifference(usual, render(noiseEffect(R"("seed":{"const":1})"), silence)) > 0.1f);

    double product = 0;
    for (size_t i = 0; i < 24000; ++i) product += static_cast<double>(usual[0][i]) * static_cast<double>(usual[1][i]);
    CHECK(std::fabs(product / 24000) < 0.05 * rms(usual[0]) * rms(usual[1]));

    const auto mono = render(noiseEffect(R"("stereo":{"const":false})"), silence);
    CHECK(mono[0] == mono[1]);
    CHECK(mono[0] == usual[0]);

    const auto off = render(noiseEffect(R"("level":{"const":-120})"), silence);
    CHECK(rms(off[0]) == 0);

    const auto d = noiseEffect(R"("color":{"param":"color"},"stereo":{"param":"wide"},"level":{"param":"level"})",
                               choiceParam("color", R"("white","pink","brown")", "white") + "," + boolParam("wide", true) + "," +
                                   floatParam("level", "dB", "-60", "0"));
    const std::vector<Event> events{{101, "color", 1}, {1003, "wide", 0}, {2001, "level", -20}, {3000, "color", 2}, {4001, "wide", 1}};
    const auto whole = render(d, silence, 512, events);
    for (const int size : {1, 37, 1000}) {
        CAPTURE(size);
        CHECK(largestDifference(render(d, silence, size, events), whole) < 1e-5f);
    }
}

TEST_CASE("each note has its own noise") {
    auto d = instrument("", R"("level":{"const":0})");
    d.subgraphs = subgraph("body", node("n", "noise"), edge("n:out", "sub_out:in"));
    const auto one = play(d, {press(100, 60)});
    CHECK(loudest(one, 0, 100) == 0);
    CHECK(loudest(one, 100, 14400) > 0.1f);
    const auto two = play(d, {press(100, 60), press(100, 64)});
    const double ratio = rms(two[0]) / rms(one[0]);
    CHECK(std::fabs(ratio - std::numbers::sqrt2) < 0.05);  // Twice the same noise would give 2.
}

TEST_CASE("nodes that need voices are refused elsewhere") {
    const auto good = instrument("", sineAtFull);
    CHECK(codes(good) == "");

    auto effect = good;
    effect.isInstrument = false;
    effect.hasKeys = true;
    CHECK(codes(effect) == "E_VOICES");

    Document outside;
    outside.isInstrument = true;
    outside.edges = edge("input_keys:midiOut", "o:midiIn") + "," + edge("o:out", "output_main:in");
    outside.resources = wavesResource;
    for (const std::string type : {"oscillator", "wavetable", "fm", "sampler"}) {
        CAPTURE(type);
        outside.nodes = node("o", type, type == "wavetable" ? R"("table":{"resource":"waves"})" : "");
        CHECK(codes(outside) == "E_VOICES");
    }

    CHECK(codes(instrument(R"("count":{"const":2},"unison":{"const":3})", sineAtFull)) == "E_RANGE");

    auto streaming = good;
    streaming.subgraphs = subgraph("body", node("o", "oscillator") + "," + node("m", "meter"),
                                   edge("sub_in:midiOut", "o:midiIn") + "," + edge("o:out", "m:in") + "," + edge("m:out", "sub_out:in"));
    CHECK(codes(streaming) == "");
    streaming.streams = R"({"id":"s","node":"m","kind":"meter"})";
    CHECK(codes(streaming) == "E_VOICES");
}
