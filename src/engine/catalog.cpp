#include "engine/catalog.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <utility>

namespace react2ap {
namespace {

using Options = std::vector<std::string>;

constexpr uint8_t C = acceptsConst;
constexpr uint8_t CP = acceptsConst | acceptsParam;
constexpr uint8_t CPM = CP | acceptsMod;
constexpr uint8_t CPB = CP | acceptsBeats;
constexpr uint8_t CPBM = CPB | acceptsMod;

SettingSpec number(std::string name, std::string unit, double min, double max,
                   std::optional<double> defaultValue, uint8_t accepts) {
    SettingSpec s;
    s.name = std::move(name);
    s.unit = std::move(unit);
    s.min = min;
    s.max = max;
    if (defaultValue) s.defaultValue = ConstValue{*defaultValue};
    s.accepts = accepts;
    return s;
}

SettingSpec logNumber(std::string name, std::string unit, double min, double max,
                      std::optional<double> defaultValue, uint8_t accepts) {
    auto s = number(std::move(name), std::move(unit), min, max, defaultValue, accepts);
    s.scale.kind = ScaleKind::log;
    return s;
}

SettingSpec integer(std::string name, std::string unit, double min, double max, double defaultValue,
                    uint8_t accepts) {
    auto s = number(std::move(name), std::move(unit), min, max, defaultValue, accepts);
    s.kind = SettingKind::int_;
    return s;
}

SettingSpec toggle(std::string name, bool defaultValue, uint8_t accepts = CP) {
    SettingSpec s;
    s.name = std::move(name);
    s.kind = SettingKind::bool_;
    s.defaultValue = ConstValue{defaultValue};
    s.accepts = accepts;
    return s;
}

SettingSpec choice(std::string name, Options options, std::string defaultValue, uint8_t accepts = CP) {
    SettingSpec s;
    s.name = std::move(name);
    s.kind = SettingKind::choice;
    s.options = std::move(options);
    s.defaultValue = ConstValue{std::move(defaultValue)};
    s.accepts = accepts;
    return s;
}

SettingSpec reference(std::string name, SettingKind kind) {
    SettingSpec s;
    s.name = std::move(name);
    s.kind = kind;
    s.accepts = kind == SettingKind::resource ? acceptsResource : acceptsConst;
    return s;
}

SettingSpec resource(std::string name, ResourceKind kind) {
    auto s = reference(std::move(name), SettingKind::resource);
    s.resourceKind = kind;
    return s;
}

SettingSpec changesLatency(SettingSpec s) {
    s.changesLatency = true;
    return s;
}

SettingSpec existsFrom(int count, SettingSpec s) {
    s.minCount = count;
    return s;
}

PortSpec input(std::string name, PortKind kind = PortKind::audio) { return {std::move(name), kind, true, 0}; }
PortSpec output(std::string name, PortKind kind = PortKind::audio) { return {std::move(name), kind, false, 0}; }

BlockSpec block(std::string name, std::vector<SettingSpec> settings, TailKind tail = TailKind::none,
                ChannelRule channels = ChannelRule::same) {
    BlockSpec b;
    b.name = std::move(name);
    b.versions = {1};
    b.ports = {input("in"), output("out")};
    b.settings = std::move(settings);
    b.tail = tail;
    b.channels = channels;
    for (const auto& s : b.settings)
        if (s.changesLatency) b.latency = LatencyKind::settings;
    return b;
}

BlockSpec withSidechain(BlockSpec b) {
    b.ports.insert(b.ports.begin() + 1, input("sidechain"));
    return b;
}

SettingSpec detector(std::string defaultValue) {
    return choice("detector", {"peak", "rms"}, std::move(defaultValue));
}
SettingSpec stereoLink() { return number("stereoLink", "%", 0, 100, 100, CP); }
SettingSpec detectorLowCut() { return logNumber("detectorLowCut", "Hz", 20, 2000, 20, CPM); }
SettingSpec detectorHighCut() { return logNumber("detectorHighCut", "Hz", 1000, 20000, 20000, CPM); }
SettingSpec lookahead() { return changesLatency(choice("lookahead", {"0", "1", "2", "5", "10"}, "0")); }

SettingSpec rootNote() {
    return choice("root", {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"}, "C");
}

// In the order of dsp/scales.h.
Options scaleNames() {
    return {"major", "minor", "harmonicMinor", "melodicMinor", "dorian", "phrygian", "lydian", "mixolydian",
            "locrian", "majorPentatonic", "minorPentatonic", "blues", "wholeTone"};
}

Options scaleNamesWithChromatic() {
    auto names = scaleNames();
    names.insert(names.begin(), "chromatic");
    return names;
}

// A modulation source without ports.
BlockSpec source(std::string name, ModSource range, std::vector<SettingSpec> settings) {
    auto b = block(std::move(name), std::move(settings), TailKind::none, ChannelRule::none);
    b.ports.clear();
    b.modSource = range;
    return b;
}

// A modulation source that listens to audio and passes it on.
BlockSpec listener(BlockSpec b, ModSource range) {
    b.modSource = range;
    return b;
}

BlockSpec withMidiInput(BlockSpec b) {
    b.ports.push_back(input("midiIn", PortKind::midi));
    return b;
}

BlockSpec voices() {
    auto b = block("voices", {integer("count", "", 1, 64, 16, C), choice("mode", {"poly", "mono", "legato"}, "poly"),
                              number("glideMs", "ms", 0, 5000, 0, CP), choice("steal", {"oldest", "quietest"}, "oldest"),
                              integer("unison", "", 1, 8, 1, C), number("unisonDetune", "cents", 0, 100, 20, CP),
                              number("unisonSpread", "%", 0, 100, 50, CP), number("bendRange", "semitones", 0, 48, 2, CP),
                              toggle("mpe", false, C), reference("subgraph", SettingKind::string)},
                   TailKind::infinite, ChannelRule::stereo);
    b.ports = {input("midiIn", PortKind::midi), output("out")};
    return b;
}

// A block that plays the note of its voice. The settings that all of them share come first.
BlockSpec soundSource(std::string name, std::vector<SettingSpec> own) {
    std::vector<SettingSpec> settings{number("transpose", "semitones", -48, 48, 0, CPM),
                                      number("fine", "cents", -100, 100, 0, CPM), toggle("keyTrack", true),
                                      number("level", "dB", -120, 12, -12, CPM)};
    settings.insert(settings.end(), own.begin(), own.end());
    auto b = block(std::move(name), std::move(settings), TailKind::infinite, ChannelRule::stereo);
    b.ports = {input("midiIn", PortKind::midi), output("out")};
    return b;
}

// A sound source that reads a table, in several copies at once.
BlockSpec tableSource(std::string name, std::vector<SettingSpec> own) {
    own.push_back(number("phase", "", 0, 360, 0, CP));
    own.push_back(toggle("randomPhase", false));
    own.push_back(integer("unison", "", 1, 8, 1, C));
    own.push_back(number("detune", "cents", 0, 100, 20, CPM));
    own.push_back(number("spread", "%", 0, 100, 50, CPM));
    return soundSource(std::move(name), std::move(own));
}

BlockSpec fm() {
    std::vector<SettingSpec> own{choice("algorithm", {"1", "2", "3", "4", "5", "6", "7", "8"}, "1")};
    for (int n = 1; n <= 4; ++n) own.push_back(number("ratio" + std::to_string(n), "ratio", 0.125, 32, 1, CPM));
    for (int n = 1; n <= 4; ++n) own.push_back(number("level" + std::to_string(n), "%", 0, 100, n == 1 ? 100 : 0, CPM));
    own.push_back(number("feedback", "%", 0, 100, 0, CPM));
    return soundSource("fm", std::move(own));
}

BlockSpec sampler() {
    constexpr int maxZones = 64;
    std::vector<SettingSpec> own{integer("zones", "", 1, maxZones, 1, C)};
    for (int n = 1; n <= maxZones; ++n) {
        const auto zone = "zone" + std::to_string(n);
        auto sample = resource(zone + "Sample", ResourceKind::sample);
        sample.canBeEmpty = true;
        for (auto& s : std::array{
                 sample,
                 integer(zone + "Root", "", 0, 127, 60, C),
                 integer(zone + "KeyLow", "", 0, 127, 0, C),
                 integer(zone + "KeyHigh", "", 0, 127, 127, C),
                 integer(zone + "VelocityLow", "", 1, 127, 1, C),
                 integer(zone + "VelocityHigh", "", 1, 127, 127, C),
                 number(zone + "Gain", "dB", -60, 24, 0, CP),
             })
            own.push_back(existsFrom(n, s));
    }
    own.push_back(choice("playback", {"normal", "loop", "oneShot"}, "normal"));
    own.push_back(number("start", "%", 0, 100, 0, CP));
    own.push_back(number("loopStart", "%", 0, 100, 0, CP));
    own.push_back(number("loopEnd", "%", 0, 100, 100, CP));
    own.push_back(number("loopCrossfade", "ms", 0, 500, 10, CP));
    own.push_back(toggle("reverse", false));
    auto b = soundSource("sampler", std::move(own));
    b.countSetting = "zones";
    return b;
}

// The only sound source that needs no note.
BlockSpec noise() {
    auto b = block("noise", {choice("color", {"white", "pink", "brown"}, "white"), number("level", "dB", -120, 12, -12, CPM),
                             toggle("stereo", true), integer("seed", "", 0, 65535, 0, C)},
                   TailKind::infinite, ChannelRule::stereo);
    b.ports = {output("out")};
    return b;
}

BlockSpec midiBlock(std::string name, std::vector<SettingSpec> settings) {
    auto b = block(std::move(name), std::move(settings), TailKind::none, ChannelRule::none);
    b.ports = {input("midiIn", PortKind::midi), output("midiOut", PortKind::midi)};
    return b;
}

BlockSpec chord() {
    constexpr int maxNotes = 8;
    std::vector<SettingSpec> settings{integer("notes", "", 1, maxNotes, 3, C)};
    for (int n = 1; n <= maxNotes; ++n)
        settings.push_back(existsFrom(
            n, integer("note" + std::to_string(n), "semitones", -48, 48, n == 2 ? 4 : n == 3 ? 7 : 0, CP)));
    settings.push_back(number("strum", "ms", 0, 500, 0, CP));
    auto b = midiBlock("chord", std::move(settings));
    b.countSetting = "notes";
    return b;
}

BlockSpec stepSequencer() {
    constexpr int maxSteps = 32;
    std::vector<SettingSpec> settings{integer("steps", "", 1, maxSteps, 16, C)};
    for (int n = 1; n <= maxSteps; ++n)
        settings.push_back(existsFrom(n, number("step" + std::to_string(n), "%", -100, 100, 0, CP)));
    settings.push_back(logNumber("rate", "Hz", 0.05, 50, 8, CPBM));
    settings.push_back(number("glide", "%", 0, 100, 0, CPM));
    settings.push_back(number("swing", "%", 0, 75, 0, CPM));
    settings.push_back(toggle("sync", true));
    auto b = source("stepSequencer", ModSource::bipolar, std::move(settings));
    b.countSetting = "steps";
    return b;
}

BlockSpec busIn() {
    auto b = block("busIn", {reference("bus", SettingKind::string)});
    b.ports = {output("out"), output("midiOut", PortKind::midi)};
    return b;
}

BlockSpec busOut() {
    auto b = block("busOut", {reference("bus", SettingKind::string)}, TailKind::none, ChannelRule::none);
    b.ports = {input("in"), input("midiIn", PortKind::midi)};
    return b;
}

BlockSpec mix() {
    auto b = block("mix", {number("amount", "%", 0, 100, 100, CPM),
                           choice("law", {"linear", "equalPower"}, "linear")});
    b.ports = {input("dry"), input("wet"), output("out")};
    return b;
}

BlockSpec crossover() {
    constexpr int maxBands = 6;
    std::vector<SettingSpec> settings{integer("bands", "", 2, maxBands, 3, C)};
    for (int n = 1; n < maxBands; ++n)
        settings.push_back(existsFrom(
            n + 1, logNumber("split" + std::to_string(n), "Hz", 20, 20000, std::nullopt, CPM)));
    settings.push_back(choice("slope", {"12", "24", "48"}, "24"));
    settings.push_back(changesLatency(choice("phase", {"minimum", "linear"}, "minimum")));

    auto b = block("crossover", std::move(settings), TailKind::settings);
    b.countSetting = "bands";
    b.ports = {input("in")};
    for (int n = 0; n < maxBands; ++n) {
        b.ports.push_back(output("band" + std::to_string(n)));
        b.ports.back().minCount = n + 1;
    }
    return b;
}

BlockSpec select() {
    constexpr int maxInputs = 16;
    auto index = integer("index", "", 0, maxInputs - 1, 0, CP);
    index.acceptsChoiceIndex = true;
    auto b = block("select", {integer("inputs", "", 2, maxInputs, 2, C), std::move(index),
                              number("fadeMs", "ms", 0, 200, 10, C)});
    b.countSetting = "inputs";
    b.ports.clear();
    for (int n = 0; n < maxInputs; ++n) {
        b.ports.push_back(input("in" + std::to_string(n)));
        b.ports.back().minCount = n + 1;
    }
    b.ports.push_back(output("out"));
    return b;
}

BlockSpec eq() {
    constexpr int maxBands = 24;
    std::vector<SettingSpec> settings{
        integer("bands", "", 1, maxBands, 8, C),
        changesLatency(choice("phase", {"minimum", "linear"}, "minimum")),
        changesLatency(choice("firSize", {"4096", "8192", "16384", "32768"}, "8192")),
    };
    for (int n = 1; n <= maxBands; ++n) {
        const auto band = "band" + std::to_string(n);
        for (auto& s : std::array{
                 toggle(band + "Enabled", n <= 4),
                 choice(band + "Type",
                        {"peak", "lowshelf", "highshelf", "lowpass", "highpass", "notch", "bandpass", "tilt"},
                        "peak"),
                 logNumber(band + "Frequency", "Hz", 20, 20000, std::nullopt, CPM),
                 number(band + "Gain", "dB", -30, 30, 0, CPM),
                 logNumber(band + "Q", "", 0.1, 18, 0.707, CPM),
                 choice(band + "Slope", {"6", "12", "24", "36", "48", "72", "96"}, "12"),
                 choice(band + "Channel", {"stereo", "left", "right", "mid", "side"}, "stereo"),
             })
            settings.push_back(existsFrom(n, s));
    }
    auto b = block("eq", std::move(settings), TailKind::settings);
    b.countSetting = "bands";
    return b;
}

BlockSpec dynamicEq() {
    constexpr int maxBands = 8;
    std::vector<SettingSpec> settings{integer("bands", "", 1, maxBands, 4, C)};
    for (int n = 1; n <= maxBands; ++n) {
        const auto band = "band" + std::to_string(n);
        for (auto& s : std::array{
                 toggle(band + "Enabled", n == 1),
                 choice(band + "Type", {"peak", "lowshelf", "highshelf"}, "peak"),
                 logNumber(band + "Frequency", "Hz", 20, 20000, std::nullopt, CPM),
                 logNumber(band + "Q", "", 0.1, 18, 1, CPM),
                 number(band + "Gain", "dB", -30, 30, 0, CPM),
                 number(band + "Threshold", "dB", -60, 0, -24, CPM),
                 number(band + "Range", "dB", -24, 24, -6, CPM),
                 logNumber(band + "Ratio", "ratio", 1, 20, 4, CPM),
                 logNumber(band + "Attack", "ms", 0.1, 500, 5, CPM),
                 logNumber(band + "Release", "ms", 1, 5000, 100, CPM),
             })
            settings.push_back(existsFrom(n, s));
    }
    settings.push_back(detector("rms"));
    settings.push_back(stereoLink());
    settings.push_back(lookahead());
    auto b = withSidechain(block("dynamicEq", std::move(settings), TailKind::settings));
    b.countSetting = "bands";
    return b;
}

SettingSpec waveshaperTable() {
    SettingSpec s;
    s.name = "table";
    s.kind = SettingKind::table;
    s.min = -4;
    s.max = 4;
    s.defaultValue = ConstValue{std::vector<double>{-1, 1}};
    return s;
}

std::vector<BlockSpec> makeCatalog() {
    const Options vowels{"a", "e", "i", "o", "u"};
    return {
        // Structure
        busIn(),
        busOut(),
        mix(),
        crossover(),
        select(),
        block("oversample", {changesLatency(choice("factor", {"1", "2", "4", "8", "16"}, "2")),
                             changesLatency(choice("filter", {"minimum", "linear"}, "minimum")),
                             reference("subgraph", SettingKind::string)},
              TailKind::settings),
        block("feedback", {number("amount", "%", -100, 100, 50, CPM), toggle("limit", true),
                           reference("subgraph", SettingKind::string)},
              TailKind::infinite),
        voices(),

        // A. Basics
        block("gain", {number("db", "dB", -120, 24, 0, CPM)}),
        block("pan", {number("pan", "%", -100, 100, 0, CPM),
                      choice("law", {"0dB", "-3dB", "-4.5dB", "-6dB"}, "-3dB")},
              TailKind::none, ChannelRule::stereo),
        block("stereo", {number("width", "%", 0, 200, 100, CPM), toggle("swap", false),
                         toggle("mono", false), toggle("bassMono", false),
                         logNumber("bassMonoFrequency", "Hz", 20, 500, 120, CPM),
                         choice("convert", {"none", "lrToMs", "msToLr"}, "none", C)},
              TailKind::settings, ChannelRule::stereo),
        block("polarity", {toggle("left", true), toggle("right", true)}),
        block("dcBlock", {logNumber("frequency", "Hz", 2, 40, 10, CP)}, TailKind::settings),
        block("delaySamples", {integer("samples", "samples", 0, 192000, 0, CP),
                               changesLatency(toggle("report", false, C))},
              TailKind::settings),

        // B. Filters
        block("filter", {choice("type", {"lowpass", "highpass", "bandpass", "notch", "peak", "lowshelf",
                                         "highshelf", "tilt"}, "lowpass"),
                         logNumber("frequency", "Hz", 20, 20000, 1000, CPM),
                         logNumber("q", "", 0.1, 18, 0.707, CPM), number("gain", "dB", -30, 30, 0, CPM),
                         choice("slope", {"6", "12", "24", "36", "48"}, "12"),
                         choice("model", {"svf", "ladder"}, "svf"), number("drive", "dB", 0, 36, 0, CPM)},
              TailKind::settings),
        eq(),
        block("allpass", {logNumber("frequency", "Hz", 20, 20000, 1000, CPM),
                          logNumber("q", "", 0.1, 18, 0.707, CPM), choice("order", {"1", "2"}, "2"),
                          integer("stages", "", 1, 12, 1, C)},
              TailKind::settings),
        block("comb", {logNumber("delay", "ms", 0.05, 100, 5, CPBM), number("feedback", "%", -99, 99, 50, CPM),
                       choice("mode", {"feedback", "feedforward"}, "feedback"),
                       logNumber("damping", "Hz", 200, 20000, 20000, CPM)},
              TailKind::settings),
        block("formantFilter", {choice("vowelA", vowels, "a"), choice("vowelB", vowels, "o"),
                                number("morph", "%", 0, 100, 0, CPM),
                                number("shift", "semitones", -12, 12, 0, CPM),
                                logNumber("q", "", 1, 30, 8, CPM)},
              TailKind::settings),

        // C. Dynamics
        withSidechain(block("compressor", {number("threshold", "dB", -60, 0, -18, CPM),
                                           logNumber("ratio", "ratio", 1, 100, 4, CPM),
                                           number("knee", "dB", 0, 24, 6, CPM),
                                           logNumber("attack", "ms", 0.01, 500, 10, CPM),
                                           logNumber("release", "ms", 1, 5000, 150, CPM),
                                           toggle("autoRelease", false), number("makeup", "dB", -24, 24, 0, CPM),
                                           toggle("autoMakeup", false),
                                           choice("topology", {"feedforward", "feedback"}, "feedforward"),
                                           detector("peak"), stereoLink(), detectorLowCut(),
                                           detectorHighCut(), lookahead()},
                            TailKind::settings)),
        withSidechain(block("limiter", {number("ceiling", "dB", -30, 0, -0.3, CP),
                                        logNumber("release", "ms", 1, 1000, 50, CPM),
                                        changesLatency(toggle("truePeak", false)), stereoLink(),
                                        changesLatency(choice("lookahead", {"1", "2", "5", "10"}, "2"))},
                            TailKind::settings)),
        withSidechain(block("gate", {number("threshold", "dB", -80, 0, -40, CPM),
                                     number("hysteresis", "dB", 0, 12, 3, CP),
                                     number("range", "dB", -80, 0, -80, CPM),
                                     logNumber("attack", "ms", 0.01, 100, 0.5, CPM),
                                     number("hold", "ms", 0, 2000, 20, CPM),
                                     logNumber("release", "ms", 1, 5000, 100, CPM),
                                     choice("mode", {"gate", "duck"}, "gate"), detector("peak"), stereoLink(),
                                     detectorLowCut(), detectorHighCut(), lookahead()},
                            TailKind::settings)),
        withSidechain(block("transient", {number("attack", "%", -100, 100, 0, CPM),
                                          number("sustain", "%", -100, 100, 0, CPM),
                                          logNumber("speed", "ms", 1, 50, 10, CPM), stereoLink()})),
        dynamicEq(),

        // D. Distortion
        block("saturator", {number("drive", "dB", 0, 48, 6, CPM),
                            choice("curve", {"tanh", "tape", "tube", "hardClip", "fold"}, "tanh"),
                            number("bias", "%", -100, 100, 0, CPM), number("output", "dB", -48, 12, 0, CPM),
                            toggle("compensate", true)}),
        block("waveshaper", {waveshaperTable(), number("drive", "dB", 0, 48, 0, CPM),
                             number("output", "dB", -48, 12, 0, CPM)}),
        block("bitcrusher", {number("bits", "", 1, 24, 24, CPM),
                             logNumber("rate", "Hz", 100, 192000, 192000, CPM), toggle("dither", false),
                             number("mix", "%", 0, 100, 100, CPM)},
              TailKind::settings),

        // E. Time
        block("delay", {logNumber("time", "ms", 1, 10000, 375, CPBM),
                        logNumber("timeRight", "ms", 1, 10000, 375, CPBM), toggle("link", true),
                        number("feedback", "%", 0, 110, 35, CPM),
                        choice("mode", {"stereo", "pingPong", "mono"}, "stereo"),
                        logNumber("lowCut", "Hz", 20, 2000, 20, CPM),
                        logNumber("highCut", "Hz", 1000, 20000, 20000, CPM),
                        number("saturation", "%", 0, 100, 0, CPM), toggle("limit", true),
                        number("wow", "%", 0, 100, 0, CPM), number("flutter", "%", 0, 100, 0, CPM),
                        choice("smoothing", {"interpolate", "crossfade", "pitch"}, "crossfade"),
                        number("mix", "%", 0, 100, 35, CPM)},
              TailKind::settings, ChannelRule::stereo),
        block("chorus", {logNumber("rate", "Hz", 0.01, 10, 0.8, CPBM), number("depth", "ms", 0, 10, 2, CPM),
                         number("delay", "ms", 1, 40, 12, CPM), integer("voices", "", 1, 4, 2, C),
                         number("spread", "", 0, 180, 90, CPM), number("mix", "%", 0, 100, 50, CPM)},
              TailKind::settings, ChannelRule::stereo),
        block("flanger", {logNumber("rate", "Hz", 0.01, 10, 0.25, CPBM), logNumber("delay", "ms", 0.1, 10, 1, CPM),
                          number("depth", "ms", 0, 10, 3, CPM), number("feedback", "%", -95, 95, 40, CPM),
                          number("spread", "", 0, 180, 90, CPM), number("mix", "%", 0, 100, 50, CPM)},
              TailKind::settings, ChannelRule::stereo),
        block("phaser", {logNumber("rate", "Hz", 0.01, 10, 0.4, CPBM), logNumber("frequency", "Hz", 50, 10000, 800, CPM),
                         number("depth", "", 0, 4, 1.5, CPM), choice("stages", {"2", "4", "6", "8", "12"}, "4"),
                         number("feedback", "%", -95, 95, 30, CPM), number("spread", "", 0, 180, 90, CPM),
                         number("mix", "%", 0, 100, 50, CPM)},
              TailKind::settings, ChannelRule::stereo),
        block("tremolo", {logNumber("rate", "Hz", 0.01, 40, 5, CPBM), number("depth", "%", 0, 100, 50, CPM),
                          choice("shape", {"sine", "triangle", "square"}, "sine"),
                          number("spread", "", 0, 180, 0, CPM)}),
        block("vibrato", {logNumber("rate", "Hz", 0.1, 14, 5, CPBM), number("depth", "cents", 0, 200, 20, CPM)},
              TailKind::settings),
        block("ringMod", {logNumber("frequency", "Hz", 0.1, 10000, 440, CPM), number("mix", "%", 0, 100, 100, CPM)}),
        block("freqShift", {number("shift", "Hz", -5000, 5000, 0, CPM), number("feedback", "%", 0, 95, 0, CPM),
                            number("mix", "%", 0, 100, 100, CPM)},
              TailKind::settings),
        block("rotary", {choice("speed", {"stop", "slow", "fast"}, "slow"), number("acceleration", "%", 25, 400, 100, CP),
                         number("balance", "%", -100, 100, 0, CPM), number("distance", "%", 0, 100, 50, CPM),
                         number("mix", "%", 0, 100, 100, CPM)},
              TailKind::settings, ChannelRule::stereo),

        // F. Space
        block("reverb", {choice("algorithm", {"room", "hall", "plate", "spring"}, "hall"),
                         number("size", "%", 0, 100, 50, CPM), logNumber("decay", "s", 0.1, 30, 2.5, CPM),
                         number("predelay", "ms", 0, 500, 10, CPBM),
                         logNumber("damping", "Hz", 1000, 20000, 8000, CPM),
                         number("lowDecay", "%", 25, 200, 100, CPM), number("diffusion", "%", 0, 100, 70, CPM),
                         number("modulation", "%", 0, 100, 20, CPM), number("width", "%", 0, 200, 100, CPM),
                         logNumber("lowCut", "Hz", 20, 1000, 20, CPM),
                         logNumber("highCut", "Hz", 1000, 20000, 20000, CPM), toggle("freeze", false),
                         number("mix", "%", 0, 100, 30, CPM)},
              TailKind::settings, ChannelRule::stereo),
        block("convolution", {resource("ir", ResourceKind::impulse),
                              changesLatency(choice("latency", {"zero", "low", "efficient"}, "zero")),
                              number("predelay", "ms", 0, 500, 0, CPB), number("start", "%", 0, 90, 0, CP),
                              number("length", "%", 1, 100, 100, CP), number("stretch", "%", 50, 200, 100, CP),
                              logNumber("lowCut", "Hz", 20, 1000, 20, CPM),
                              logNumber("highCut", "Hz", 1000, 20000, 20000, CPM), toggle("normalize", true),
                              number("mix", "%", 0, 100, 100, CPM)},
              TailKind::settings, ChannelRule::stereo),

        // G. Modulation sources
        source("lfo", ModSource::bipolar,
               {choice("shape", {"sine", "triangle", "sawUp", "sawDown", "square"}, "sine"),
                logNumber("rate", "Hz", 0.01, 40, 1, CPBM), number("phase", "", 0, 360, 0, CPM),
                number("pulseWidth", "%", 1, 99, 50, CPM), toggle("sync", true)}),
        withMidiInput(source("envelope", ModSource::unipolar,
                             {number("delay", "ms", 0, 5000, 0, CPBM), logNumber("attack", "ms", 0.1, 10000, 5, CPBM),
                              number("hold", "ms", 0, 5000, 0, CPBM), logNumber("decay", "ms", 1, 20000, 200, CPBM),
                              number("sustain", "%", 0, 100, 70, CPM), logNumber("release", "ms", 1, 20000, 300, CPBM),
                              number("curve", "%", -100, 100, 50, CP), toggle("retrigger", true)})),
        listener(withSidechain(block("envelopeFollower",
                                     {detector("peak"), logNumber("attack", "ms", 0.1, 500, 10, CPM),
                                      logNumber("release", "ms", 1, 5000, 150, CPM),
                                      number("floor", "dB", -96, -6, -48, CP), number("ceiling", "dB", -48, 24, 0, CP)})),
                 ModSource::unipolar),
        stepSequencer(),
        source("random", ModSource::bipolar,
               {choice("mode", {"hold", "smooth"}, "hold"), logNumber("rate", "Hz", 0.01, 50, 2, CPBM),
                integer("seed", "", 0, 65535, 0, C)}),
        source("macro", ModSource::unipolar, {number("value", "%", 0, 100, 0, CPM)}),
        withMidiInput(source("midiSource", ModSource::unipolar,
                             {choice("source", {"velocity", "note", "gate", "cc", "aftertouch", "pitchBend"}, "velocity", C),
                              integer("controller", "", 0, 127, 1, CP), integer("channel", "", 0, 16, 0, CP),
                              number("smoothing", "ms", 0, 500, 5, CP)})),

        source("voice", ModSource::bipolar,
               {choice("source", {"pitch", "velocity", "releaseVelocity", "gate", "pressure", "timbre", "random"},
                       "velocity", C)}),

        // H. Pitch and spectrum
        withSidechain(block("vocoder", {choice("bands", {"8", "16", "24", "32", "40"}, "16", C),
                                        logNumber("lowFrequency", "Hz", 40, 1000, 100, C),
                                        logNumber("highFrequency", "Hz", 2000, 16000, 8000, C),
                                        number("width", "%", 25, 200, 100, CPM),
                                        number("formant", "semitones", -24, 24, 0, CPM),
                                        logNumber("attack", "ms", 0.1, 500, 5, CPM),
                                        logNumber("release", "ms", 1, 5000, 50, CPM),
                                        number("sibilance", "%", 0, 100, 20, CPM)},
                            TailKind::settings)),
        listener(block("pitchDetect",
                       {choice("source", {"pitch", "confidence"}, "pitch", C), choice("range", {"low", "mid", "high"}, "mid", C),
                        number("threshold", "%", 0, 100, 80, CP), number("glide", "ms", 0, 500, 10, CP)}),
                 ModSource::bipolar),
        block("pitchShift",
              {number("semitones", "semitones", -24, 24, 0, CPM), number("fine", "cents", -100, 100, 0, CPM),
               changesLatency(choice("mode", {"poly", "mono", "instant"}, "poly")),
               changesLatency(choice("range", {"low", "mid", "high"}, "mid")), toggle("preserveFormants", false)},
              TailKind::settings),
        block("formantShift",
              {number("semitones", "semitones", -12, 12, 0, CPM), changesLatency(choice("mode", {"poly", "mono"}, "mono")),
               changesLatency(choice("range", {"low", "mid", "high"}, "mid"))},
              TailKind::settings),
        block("pitchCorrect",
              {rootNote(), choice("scale", scaleNamesWithChromatic(), "chromatic"), number("speed", "ms", 0, 500, 20, CPM),
               number("amount", "%", 0, 100, 100, CPM), number("tolerance", "cents", 0, 50, 0, CP),
               number("reference", "Hz", 400, 480, 440, CP), changesLatency(choice("range", {"low", "mid", "high"}, "mid"))},
              TailKind::settings),
        block("granular",
              {logNumber("size", "ms", 5, 500, 80, CPBM), logNumber("density", "Hz", 0.5, 200, 25, CPBM),
               number("position", "ms", 0, 2000, 0, CPBM), number("positionJitter", "ms", 0, 500, 20, CPM),
               number("pitch", "semitones", -24, 24, 0, CPM), number("pitchJitter", "semitones", 0, 12, 0, CPM),
               number("timingJitter", "%", 0, 100, 0, CPM), number("spread", "%", 0, 100, 50, CPM),
               number("reverse", "%", 0, 100, 0, CPM), choice("shape", {"hann", "triangle", "flat"}, "hann"),
               toggle("freeze", false), integer("seed", "", 0, 65535, 0, C)},
              TailKind::settings, ChannelRule::stereo),
        block("spectral",
              {changesLatency(choice("fftSize", {"1024", "2048", "4096", "8192"}, "2048")),
               number("threshold", "dB", -120, 0, -120, CPM), number("reduction", "dB", 0, 120, 60, CPM),
               number("blur", "ms", 0, 5000, 0, CPM), toggle("freeze", false)},
              TailKind::settings),

        // I. Sound sources
        tableSource("oscillator", {choice("shape", {"sine", "triangle", "saw", "square"}, "saw"),
                                   number("pulseWidth", "%", 1, 99, 50, CPM)}),
        tableSource("wavetable", {resource("table", ResourceKind::wavetable), number("position", "%", 0, 100, 0, CPM)}),
        fm(),
        noise(),
        sampler(),

        // J. MIDI
        midiBlock("arpeggiator", {choice("pattern", {"up", "down", "upDown", "played", "random", "chord"}, "up"),
                                  logNumber("rate", "Hz", 0.1, 50, 8, CPB), integer("octaves", "", 1, 4, 1, CP),
                                  number("gate", "%", 1, 200, 50, CP), number("swing", "%", 0, 75, 0, CP),
                                  toggle("hold", false), toggle("sync", true), integer("seed", "", 0, 65535, 0, C)}),
        chord(),
        midiBlock("transpose", {integer("semitones", "semitones", -48, 48, 0, CP)}),
        midiBlock("scaleQuantize",
                  {rootNote(), choice("scale", scaleNames(), "major"),
                   choice("mode", {"nearest", "up", "down", "drop"}, "nearest")}),
        midiBlock("velocityCurve", {number("curve", "%", -100, 100, 0, CP), integer("min", "", 1, 127, 1, CP),
                                    integer("max", "", 1, 127, 127, CP)}),
        midiBlock("noteFilter", {integer("keyLow", "", 0, 127, 0, CP), integer("keyHigh", "", 0, 127, 127, CP),
                                 integer("velocityLow", "", 1, 127, 1, CP), integer("velocityHigh", "", 1, 127, 127, CP),
                                 integer("channel", "", 0, 16, 0, CP)}),

        // K. Analysis
        block("analyzer", {choice("fftSize", {"512", "1024", "2048", "4096", "8192", "16384"}, "2048", C),
                           choice("window", {"hann", "blackmanHarris", "flatTop"}, "hann", C),
                           choice("overlap", {"0", "50", "75"}, "50", C),
                           choice("channel", {"mid", "side", "left", "right"}, "mid", C),
                           number("average", "ms", 0, 2000, 100, C), number("slope", "dB", 0, 6, 0, C)}),
        listener(block("meter", {toggle("truePeak", false, C), number("rmsWindow", "ms", 50, 3000, 300, C)}),
                 ModSource::unipolar),
        block("loudness", {toggle("reset", false)}),
        block("scope", {number("length", "ms", 5, 4000, 50, C), integer("points", "", 64, 4096, 512, C),
                        choice("trigger", {"none", "rising", "beat"}, "rising", C)}),
        listener(block("correlation", {number("window", "ms", 50, 1000, 300, C), integer("points", "", 0, 4096, 1024, C)}),
                 ModSource::bipolar),
    };
}

}  // namespace

const SettingSpec* BlockSpec::findSetting(std::string_view settingName) const {
    for (const auto& s : settings)
        if (s.name == settingName) return &s;
    return nullptr;
}

const PortSpec* BlockSpec::findPort(std::string_view portName, bool isInput) const {
    for (const auto& p : ports)
        if (p.isInput == isInput && p.name == portName) return &p;
    return nullptr;
}

double toShare(const SettingSpec& s, double value) {
    value = std::clamp(value, s.min, s.max);
    if (s.scale.kind == ScaleKind::log) return std::log(value / s.min) / std::log(s.max / s.min);
    return (value - s.min) / (s.max - s.min);
}

double fromShare(const SettingSpec& s, double share) {
    if (share <= 0) return s.min;
    if (share >= 1) return s.max;
    if (s.scale.kind == ScaleKind::log) return s.min * std::pow(s.max / s.min, share);
    return s.min + (s.max - s.min) * share;
}

std::span<const BlockSpec> blockCatalog() {
    static const auto catalog = makeCatalog();
    return catalog;
}

const BlockSpec* findBlock(std::string_view name) {
    for (const auto& b : blockCatalog())
        if (b.name == name) return &b;
    return nullptr;
}

double defaultFrequency(const BlockSpec& block, const SettingSpec& setting, int count) {
    int n = setting.minCount;
    if (block.name == "crossover") {  // Has one split less than bands.
        --n;
        --count;
        if (count == 2) return n == 1 ? 200 : 2000;
        if (count == 3) return n == 1 ? 120 : n == 2 ? 1000 : 5000;
    }
    return count == 1 ? 1000 : 100 * std::pow(100.0, static_cast<double>(n - 1) / (count - 1));
}

}  // namespace react2ap
