// Plays notes through the voices block and the sound sources inside it.
#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

#include "rendering.h"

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

// The events are in time order.
Stereo play(const Document& d, const std::vector<MidiEvent>& events, int length = 14400, int bufferSize = 512) {
    const auto engine = makeEngine(d);
    engine->activate(48000, bufferSize);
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
        engine->process({{}, {&output, 1}, {}, frames, 120, true, std::nullopt, now});
        countAllocations = false;
    }
    CHECK(allocations == 0);
    return audio;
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

TEST_CASE("nodes that need voices are refused elsewhere") {
    const auto good = instrument("", sineAtFull);
    CHECK(codes(good) == "");

    auto effect = good;
    effect.isInstrument = false;
    effect.hasKeys = true;
    CHECK(codes(effect) == "E_VOICES");

    Document outside;
    outside.isInstrument = true;
    outside.nodes = node("o", "oscillator");
    outside.edges = edge("input_keys:midiOut", "o:midiIn") + "," + edge("o:out", "output_main:in");
    CHECK(codes(outside) == "E_VOICES");

    CHECK(codes(instrument(R"("count":{"const":2},"unison":{"const":3})", sineAtFull)) == "E_RANGE");

    auto streaming = good;
    streaming.subgraphs = subgraph("body", node("o", "oscillator") + "," + node("m", "meter"),
                                   edge("sub_in:midiOut", "o:midiIn") + "," + edge("o:out", "m:in") + "," + edge("m:out", "sub_out:in"));
    CHECK(codes(streaming) == "");
    streaming.streams = R"({"id":"s","node":"m","kind":"meter"})";
    CHECK(codes(streaming) == "E_VOICES");
}
