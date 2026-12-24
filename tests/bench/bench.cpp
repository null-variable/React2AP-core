// Measures what blocks cost against the budgets in the block spec, section 11: 48 kHz, stereo,
// buffers of 128 samples. Returns 1 when a block is over its budget. Only meaningful in a release build.
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "engine/engine.h"
#include "graph_json.h"
#include "resources/impulse.h"
#include "resources/sample.h"
#include "resources/wavetable.h"

using namespace react2ap;
using namespace react2ap::test;

namespace {

constexpr int sampleRate = 48000;
constexpr int bufferSize = 128;
constexpr int buffers = 5 * sampleRate / bufferSize;
constexpr int rounds = 5;

struct Entry {
    std::string label, type, settings;
    double budget;  // In percent of real time.
    std::string subgraphs = "";
    std::string stream = "";  // The kind to subscribe to.
    std::string sources = "";  // Modulation source nodes.
    bool listens = false;      // The source l hears the input.
    int notes = 0;             // How many keys an instrument holds. An effect has none.
    bool isMidi = false;       // A MIDI plugin, whose keys go down and up all the time.
    bool hasPitch = false;     // The input is a saw instead of noise.
};

std::string eqBands() {
    std::string out = R"("bands":{"const":8})";
    for (int n = 1; n <= 8; ++n) {
        const auto band = ",\"band" + std::to_string(n);
        out += band + R"(Enabled":{"const":true})" + band + R"(Gain":{"const":3})";
    }
    return out;
}

std::string dynamicBands() {
    std::string out = R"("bands":{"const":4})";
    for (int n = 1; n <= 4; ++n) {
        const auto band = ",\"band" + std::to_string(n);
        out += band + R"(Enabled":{"const":true})" + band + R"(Threshold":{"const":-40})";
    }
    return out;
}

std::vector<float> noise(size_t length) {
    std::vector<float> out(length);
    uint32_t state = 1;
    for (auto& sample : out) {
        state = state * 1664525u + 1013904223u;
        sample = static_cast<float>(static_cast<int32_t>(state)) / 2147483648.0f;
    }
    return out;
}

std::vector<float> saw(size_t length, double frequency) {
    std::vector<float> out(length);
    double at = 0;
    for (auto& sample : out) {
        sample = static_cast<float>(at - 0.5);
        at += frequency / sampleRate;
        if (at >= 1) at -= 1;
    }
    return out;
}

// The fastest of several rounds, which other programs disturb the least. Below 0 on failure.
double measure(const Entry& entry, const std::array<std::vector<float>, 2>& input) {
    Document d;
    d.nodes = node("n", entry.type, entry.settings) + (entry.sources.empty() ? "" : ",") + entry.sources;
    d.edges = (entry.type == "noise" ? "" : edge("input_main:out", "n:in") + ",") + edge("n:out", "output_main:in");
    if (entry.listens) d.edges += "," + edge("input_main:out", "l:in");
    if (entry.isMidi) {
        d.isMidi = true;
        d.edges = edge("input_keys:midiOut", "n:midiIn") + "," + edge("n:midiOut", "output_keys:midiIn");
    } else if (entry.notes > 0) {
        d.isInstrument = true;
        d.edges = edge("input_keys:midiOut", "n:midiIn") + "," + edge("n:out", "output_main:in");
    }
    d.subgraphs = entry.subgraphs;
    d.resources = R"({"id":"room","kind":"impulse","default":null,"userSelectable":true},)"
                  R"({"id":"sound","kind":"sample","default":null,"userSelectable":true},)"
                  R"({"id":"waves","kind":"wavetable","default":null,"userSelectable":true})";
    if (!entry.stream.empty())
        d.streams = R"({"id":"s","node":"n","kind":")" + entry.stream + (entry.stream == "spectrum" ? R"(","size":2048})" : "\"}");
    auto parsed = parseGraph(d.json());
    if (!parsed.graph) return -1;
    std::vector<GraphError> errors;
    const auto engine = Engine::create(std::move(*parsed.graph), errors);
    if (!engine) return -1;
    auto impulse = std::make_shared<Impulse>();
    impulse->channels.assign(2, noise(3 * sampleRate));
    impulse->sampleRate = sampleRate;
    engine->setImpulse("room", impulse);
    engine->setSample("sound", std::make_shared<Sample>(impulse->channels, sampleRate));
    engine->setWavetable("waves", std::make_shared<Wavetable>(noise(size_t{2048} * maxWavetableFrames), 2048));
    engine->setSubscribed("s", !entry.stream.empty());
    engine->activate(sampleRate, bufferSize);

    std::vector<MidiEvent> keys, sent;
    sent.reserve(engine->midiOutputCapacity());
    const auto addKeys = [&](uint8_t status) {
        for (int n = 0; n < entry.notes; ++n) keys.push_back({0, {status, static_cast<uint8_t>(40 + 2 * n), 100}});
    };
    if (!entry.isMidi) addKeys(0x90);

    std::array<std::array<float, bufferSize>, 2> out{};
    double best = 1e9;
    for (int round = 0; round < rounds; ++round) {
        const auto start = std::chrono::steady_clock::now();
        for (int b = 0; b < buffers; ++b) {
            const HostInput in{{input[0].data() + b * bufferSize, input[1].data() + b * bufferSize}};
            const HostOutput output{{out[0].data(), out[1].data()}};
            const std::span<const HostInput> inputs(&in, entry.notes > 0 ? 0 : 1);
            const std::span<const HostOutput> outputs(&output, entry.isMidi ? 0 : 1);
            // Down for 43 ms and up for as long.
            if (entry.isMidi && b % 16 == 0) addKeys(b % 32 == 0 ? 0x90 : 0x80);
            sent.clear();
            engine->process({inputs, outputs, {}, bufferSize, 120, false, std::nullopt, keys, &sent});
            keys.clear();  // Those of an instrument stay down.
        }
        const std::chrono::duration<double> spent = std::chrono::steady_clock::now() - start;
        best = std::min(best, spent.count() * sampleRate / (static_cast<double>(buffers) * bufferSize) * 100);
    }
    return best;
}

}  // namespace

// Fails when a block costs more than its budget times the first argument, 1 by default.
int main(int argc, char** argv) {
    const double slack = argc > 1 ? std::atof(argv[1]) : 1;
    if (!(slack >= 1)) {
        std::fprintf(stderr, "The slack has to be a number from 1 on.\n");
        return 2;
    }
    const std::vector<Entry> entries{
        {"gain", "gain", R"("db":{"const":-6})", 0.05},
        {"pan", "pan", "", 0.05},
        {"polarity", "polarity", "", 0.05},
        {"stereo", "stereo", "", 0.05},
        {"delaySamples", "delaySamples", R"("samples":{"const":100})", 0.05},
        {"filter", "filter", "", 0.1},
        {"filter, ladder", "filter", R"("model":{"const":"ladder"},"slope":{"const":"24"},"q":{"const":10},"drive":{"const":12})", 0.2},
        {"allpass", "allpass", "", 0.1},
        {"dcBlock", "dcBlock", "", 0.1},
        {"eq, 8 bands, minimum", "eq", eqBands(), 0.5},
        {"eq, 8 bands, linear 8192", "eq", eqBands() + R"(,"phase":{"const":"linear"})", 2},
        {"compressor", "compressor", "", 0.3},
        {"gate", "gate", "", 0.3},
        {"transient", "transient", R"("attack":{"const":50},"sustain":{"const":50})", 0.3},
        {"limiter, true peak", "limiter", R"("ceiling":{"const":-6},"truePeak":{"const":true})", 0.8},
        {"dynamicEq, 4 bands", "dynamicEq", dynamicBands(), 1},
        {"delay", "delay", "", 0.3},
        {"chorus, 4 voices", "chorus", R"("voices":{"const":4})", 0.5},
        {"flanger", "flanger", "", 0.3},
        {"phaser, 12 stages", "phaser", R"("stages":{"const":"12"})", 0.3},
        {"tremolo", "tremolo", "", 0.1},
        {"vibrato", "vibrato", "", 0.3},
        {"ringMod", "ringMod", "", 0.1},
        {"freqShift", "freqShift", R"("shift":{"const":100},"feedback":{"const":50})", 0.3},
        {"rotary", "rotary", "", 0.5},
        {"reverb, hall", "reverb", "", 2},
        {"reverb, spring", "reverb", R"("algorithm":{"const":"spring"})", 2},
        // Runs faster than real time, so this includes waiting for the pool threads.
        {"convolution, 3 s, zero", "convolution", R"("ir":{"resource":"room"})", 3},
        {"saturator, oversampled 4x", "oversample", R"("factor":{"const":"4"},"subgraph":{"const":"body"})", 1,
         subgraph("body", node("s", "saturator"), edge("sub_in:out", "s:in") + "," + edge("s:out", "sub_out:in"))},
        {"gain, moved by an lfo", "gain", R"("db":{"mod":"l","amount":0.1,"base":{"const":-6}})", 0.05, "", "", node("l", "lfo")},
        {"gain, by a stepSequencer", "gain", R"("db":{"mod":"l","amount":0.1,"base":{"const":-6}})", 0.05, "", "",
         node("l", "stepSequencer", R"("step1":{"const":100},"glide":{"const":50})")},
        {"gain, moved by random", "gain", R"("db":{"mod":"l","amount":0.1,"base":{"const":-6}})", 0.05, "", "",
         node("l", "random", R"("mode":{"const":"smooth"})")},
        {"gain, by an envelope", "gain", R"("db":{"mod":"l","amount":0.1,"base":{"const":-6}})", 0.05, "", "", node("l", "envelope")},
        {"gain, by a midiSource", "gain", R"("db":{"mod":"l","amount":0.1,"base":{"const":-6}})", 0.05, "", "", node("l", "midiSource")},
        {"gain, by an envelopeFollower", "gain", R"("db":{"mod":"l","amount":0.1,"base":{"const":-6}})", 0.05, "", "", node("l", "envelopeFollower"), true},
        {"gain, by a meter", "gain", R"("db":{"mod":"l","amount":0.1,"base":{"const":-6}})", 0.05, "", "", node("l", "meter"), true},
        {"gain, by a correlation", "gain", R"("db":{"mod":"l","amount":0.1,"base":{"const":-6}})", 0.05, "", "", node("l", "correlation"), true},
        {"gain, by a pitchDetect", "gain", R"("db":{"mod":"l","amount":0.1,"base":{"const":-6}})", 0.3, "", "", node("l", "pitchDetect"), true},
        {"vocoder, 16 bands", "vocoder", "", 0.5},
        {"pitchShift, poly", "pitchShift", R"("semitones":{"const":7},"preserveFormants":{"const":true})", 1.5},
        {"pitchShift, mono", "pitchShift", R"("semitones":{"const":24},"mode":{"const":"mono"},"preserveFormants":{"const":true})", 0.5,
         "", "", "", false, 0, false, true},
        {"pitchShift, instant", "pitchShift", R"("semitones":{"const":12},"mode":{"const":"instant"})", 0.2},
        {"formantShift, poly", "formantShift", R"("semitones":{"const":5},"mode":{"const":"poly"})", 1.5},
        {"formantShift, mono", "formantShift", R"("semitones":{"const":5})", 0.5, "", "", "", false, 0, false, true},
        // The saw is an A, which the other reference puts 39 cents off.
        {"pitchCorrect", "pitchCorrect", R"("reference":{"const":450})", 0.6, "", "", "", false, 0, false, true},
        {"spectral, 2048", "spectral", R"("threshold":{"const":-60},"blur":{"const":200})", 0.5},
        {"granular, 16 grains", "granular", R"("density":{"const":200},"pitch":{"const":7})", 0.5},
        {"oscillator, 16 voices", "voices", R"("subgraph":{"const":"body"})", 1.6,
         subgraph("body", node("o", "oscillator"), edge("sub_in:midiOut", "o:midiIn") + "," + edge("o:out", "sub_out:in")),
         "", "", false, 16},
        // Between two frames, so that both are read.
        {"wavetable, 16 voices", "voices", R"("subgraph":{"const":"body"})", 1.6,
         subgraph("body", node("o", "wavetable", R"("table":{"resource":"waves"},"position":{"const":50})"),
                  edge("sub_in:midiOut", "o:midiIn") + "," + edge("o:out", "sub_out:in")),
         "", "", false, 16},
        {"fm, 16 voices", "voices", R"("subgraph":{"const":"body"})", 3.2,
         subgraph("body",
                  node("o", "fm", R"("level2":{"const":30},"level3":{"const":30},"level4":{"const":30},"feedback":{"const":50})"),
                  edge("sub_in:midiOut", "o:midiIn") + "," + edge("o:out", "sub_out:in")),
         "", "", false, 16},
        // Stereo and higher than the root, so that two copies are read.
        {"sampler, 16 voices", "voices", R"("subgraph":{"const":"body"})", 1.6,
         subgraph("body",
                  node("o", "sampler", R"("zone1Sample":{"resource":"sound"},"zone1Root":{"const":35},"playback":{"const":"loop"})"),
                  edge("sub_in:midiOut", "o:midiIn") + "," + edge("o:out", "sub_out:in")),
         "", "", false, 16},
        // The input goes nowhere.
        {"noise, white", "noise", "", 0.05},
        {"noise, pink", "noise", R"("color":{"const":"pink"})", 0.05},
        {"noise, brown", "noise", R"("color":{"const":"brown"})", 0.05},
        {"synth, 16 voices", "voices", R"("subgraph":{"const":"body"})", 5,
         subgraph("body",
                  node("o", "oscillator") + "," +
                      node("f", "filter", R"("frequency":{"mod":"a","amount":0.3,"base":{"const":500}})") + "," +
                      node("g", "gain", R"("db":{"mod":"b","amount":0.1,"base":{"const":-24}})") + "," +
                      node("a", "envelope") + "," + node("b", "envelope"),
                  edge("sub_in:midiOut", "o:midiIn") + "," + edge("sub_in:midiOut", "a:midiIn") + "," +
                      edge("sub_in:midiOut", "b:midiIn") + "," + edge("o:out", "f:in") + "," + edge("f:out", "g:in") + "," +
                      edge("g:out", "sub_out:in")),
         "", "", false, 16},
        {"arpeggiator", "arpeggiator", R"("rate":{"const":50},"hold":{"const":true})", 0.01, "", "", "", false, 4, true},
        {"chord", "chord", R"("strum":{"const":5})", 0.01, "", "", "", false, 4, true},
        {"transpose", "transpose", R"("semitones":{"const":5})", 0.01, "", "", "", false, 4, true},
        {"scaleQuantize", "scaleQuantize", "", 0.01, "", "", "", false, 4, true},
        {"velocityCurve", "velocityCurve", R"("curve":{"const":50})", 0.01, "", "", "", false, 4, true},
        {"noteFilter", "noteFilter", "", 0.01, "", "", "", false, 4, true},
        {"analyzer, idle", "analyzer", "", 0.01},
        {"analyzer, subscribed", "analyzer", "", 0.2, "", "spectrum"},
        {"meter, idle", "meter", "", 0.01},
        {"meter, subscribed", "meter", "", 0.2, "", "meter"},
        {"loudness, idle", "loudness", "", 0.01},
        {"loudness, subscribed", "loudness", "", 0.2, "", "meter"},
        {"scope, idle", "scope", "", 0.01},
        {"scope, subscribed", "scope", "", 0.2, "", "waveform"},
        {"correlation, idle", "correlation", "", 0.01},
        {"correlation, subscribed", "correlation", "", 0.2, "", "correlation"},
        {"meter, true peak", "meter", R"("truePeak":{"const":true})", 0.2, "", "meter"},
    };
    const std::array<std::vector<float>, 2> input{noise(static_cast<size_t>(buffers) * bufferSize),
                                                  noise(static_cast<size_t>(buffers) * bufferSize)};
    const auto wave = saw(input[0].size(), 220);
    const std::array<std::vector<float>, 2> pitched{wave, wave};
    bool passed = true;
    std::printf("%-26s %8s %8s\n", "% of real time", "cost", "budget");
    for (const auto& entry : entries) {
        const double cost = measure(entry, entry.hasPitch ? pitched : input);
        const bool good = cost >= 0 && cost <= entry.budget;
        passed = passed && cost >= 0 && cost <= entry.budget * slack;
        std::printf("%-26s %8.3f %8.2f%s\n", entry.label.c_str(), cost, entry.budget,
                    cost < 0 ? "  FAILED TO RUN" : good ? "" : "  OVER BUDGET");
    }
    return passed ? 0 : 1;
}
