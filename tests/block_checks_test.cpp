// The checks every block of the catalog has to pass. The graphs are built from the catalog, so a new
// block is covered as soon as it is registered.
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <random>
#include <sstream>

#include "engine/catalog.h"
#include "rendering.h"
#include "resources/impulse.h"

using namespace react2ap;
using namespace react2ap::test;

namespace {

using Values = std::map<std::string, std::string>;  // Setting name to its JSON value.

std::string text(double value) {
    std::ostringstream out;
    out.precision(17);
    out << value;
    return out.str();
}

std::string constantValue(const std::string& json) { return R"({"const":)" + json + "}"; }
std::string quoted(const std::string& value) { return '"' + value + '"'; }

bool isNumber(const SettingSpec& s) { return s.kind == SettingKind::float_ || s.kind == SettingKind::int_; }

// The value at a share of the setting's range, 0 to 1.
double valueAt(const SettingSpec& s, double share) {
    const double value = s.scale.kind == ScaleKind::log ? s.min * std::pow(s.max / s.min, share)
                                                        : s.min + (s.max - s.min) * share;
    return std::clamp(s.kind == SettingKind::int_ ? std::round(value) : value, s.min, s.max);
}

int countOf(const BlockSpec& block) {
    return block.countSetting.empty() ? 0
                                      : static_cast<int>(std::get<double>(*block.findSetting(block.countSetting)->defaultValue));
}

std::vector<const SettingSpec*> settingsOf(const BlockSpec& block) {
    std::vector<const SettingSpec*> found;
    for (const auto& s : block.settings)
        if (s.minCount <= countOf(block)) found.push_back(&s);
    return found;
}

std::vector<const BlockSpec*> testedBlocks() {
    std::vector<const BlockSpec*> blocks;
    for (const auto& block : blockCatalog())
        // These checks send audio through the block. modulation_test.cpp checks the modulation sources
        // without audio, voices_test.cpp what plays notes, and midi_blocks_test.cpp the MIDI blocks.
        if (block.name != "busIn" && block.name != "busOut" &&
            std::any_of(block.ports.begin(), block.ports.end(),
                        [](const PortSpec& p) { return p.isInput && p.kind == PortKind::audio; }))
            blocks.push_back(&block);
    return blocks;
}

bool onlyMeasures(const BlockSpec& block) {
    for (const char* name : {"analyzer", "meter", "loudness", "scope", "correlation", "envelopeFollower", "pitchDetect"})
        if (block.name == name) return true;
    return false;
}

// The block between the input and the output, with all its outputs added up. Further inputs get a late
// copy of the input when `allInputs` is set and stay unconnected otherwise.
Document graphOf(const BlockSpec& block, Values values, bool allInputs, int version = 1, const std::string& parameters = "") {
    Document d;
    d.parameters = parameters;
    if (block.findSetting("ir")) {
        values["ir"] = R"({"resource":"room"})";
        d.resources = R"({"id":"room","kind":"impulse","default":null,"userSelectable":true})";
    }
    if (block.findSetting("subgraph")) {
        values["subgraph"] = constantValue(quoted("body"));
        const bool loops = block.name == "feedback";
        d.subgraphs = subgraph("body", node("inner", "delaySamples", R"("samples":{"const":)" + std::string(loops ? "480" : "0") + "}"),
                               edge("sub_in:out", "inner:in") + "," + edge("inner:out", "sub_out:in"));
    }
    std::string settings;
    for (const auto& [name, value] : values) settings += (settings.empty() ? "" : ",") + quoted(name) + ":" + value;
    d.nodes = replaceAll(node("n", block.name, settings), R"("version":1)", R"("version":)" + std::to_string(version));

    bool first = true, needsLate = false;
    for (const auto& port : block.ports) {
        if (port.minCount > countOf(block)) continue;
        std::string connection;
        if (!port.isInput) connection = edge("n:" + port.name, "output_main:in");
        else if (first) connection = edge("input_main:out", "n:" + port.name);
        else if (allInputs) connection = edge("late:out", "n:" + port.name), needsLate = true;
        if (port.isInput) first = false;
        if (!connection.empty()) d.edges += (d.edges.empty() ? "" : ",") + connection;
    }
    if (needsLate) {
        d.nodes += "," + node("late", "delaySamples", R"("samples":{"const":7})");
        d.edges += "," + edge("input_main:out", "late:in");
    }
    return d;
}

std::unique_ptr<Engine> engineOf(const Document& document, double sampleRate, int bufferSize, bool unitImpulse = false) {
    auto engine = makeEngine(document);
    if (!document.resources.empty()) {
        auto impulse = std::make_shared<Impulse>();
        impulse->sampleRate = 48000;
        impulse->channels = {{1.0f}};
        if (!unitImpulse) {
            const auto room = noise(6000);
            impulse->channels.assign(room.begin(), room.end());
            for (auto& channel : impulse->channels)
                for (size_t i = 0; i < channel.size(); ++i) channel[i] *= std::exp(-static_cast<float>(i) / 1000);
        }
        REQUIRE(engine->setImpulse("room", std::move(impulse)));
    }
    engine->activate(sampleRate, bufferSize);
    return engine;
}

float peakOf(const Stereo& audio, size_t from = 0) {
    return largestDifference(audio, constant(static_cast<int>(audio[0].size()), 0, 0), from);
}

// Settings for one of several sounds of a block: 0 is the default, the others go through the options.
Values variant(const BlockSpec& block, size_t index) {
    Values values;
    if (index == 0) return values;
    size_t position = index;
    for (const auto* s : settingsOf(block)) {
        if (s->name == block.countSetting || !(s->accepts & acceptsConst)) continue;
        if (s->kind == SettingKind::bool_) values[s->name] = constantValue(position % 2 ? "true" : "false");
        else if (s->kind == SettingKind::choice) values[s->name] = constantValue(quoted(s->options[position % s->options.size()]));
        else if (isNumber(*s) && !s->acceptsChoiceIndex) values[s->name] = constantValue(text(valueAt(*s, 0.2 + 0.15 * static_cast<double>(position % 5))));
        // The bands of an equalizer all have the same settings, so each has to start elsewhere.
        if (s->minCount > 0) ++position;
    }
    return values;
}

size_t variantCount(const BlockSpec& block) {
    size_t most = 3;
    for (const auto* s : settingsOf(block)) most = std::max(most, s->options.size());
    return most + 1;
}

// Every combination of the settings that change the latency.
std::vector<Values> latencyChoices(const BlockSpec& block) {
    std::vector<Values> all{{}};
    for (const auto* s : settingsOf(block)) {
        if (!s->changesLatency) continue;
        std::vector<std::string> options;
        if (s->kind == SettingKind::bool_) options = {"false", "true"};
        for (const auto& option : s->options) options.push_back(quoted(option));
        std::vector<Values> next;
        for (const auto& values : all)
            for (const auto& option : options) {
                next.push_back(values);
                next.back()[s->name] = constantValue(option);
            }
        all = std::move(next);
    }
    if (block.name == "delaySamples")
        for (auto& values : all) values["samples"] = constantValue("100");
    return all;
}

std::string describe(const Values& values) {
    std::string all;
    for (const auto& [name, value] : values) all += name + "=" + value + " ";
    return all;
}

// Loud, quiet and silent parts, so that dynamics and tails show.
Stereo programme() {
    auto audio = noise(14400);
    for (auto& channel : audio)
        for (size_t i = 0; i < channel.size(); ++i) channel[i] *= i < 4800 ? 1.0f : i < 9600 ? 0.1f : 0.0f;
    return audio;
}

// Every setting that can move, and new values for all of them about every 128 samples.
struct Shaken {
    Values values;
    std::string parameters;
    std::vector<Event> events;
};

// Settings that ask for more level. Several bands of them add up to far more than +24 dB.
bool boosts(const BlockSpec& block, const SettingSpec& s) {
    if (block.name != "filter" && block.name != "eq" && block.name != "dynamicEq" && block.name != "compressor") return false;
    if (s.name == "autoMakeup") return true;
    for (const char* end : {"gain", "Gain", "makeup", "Range", "q", "Q"})
        if (s.name.ends_with(end)) return true;
    return false;
}

bool boostsAny(const BlockSpec& block) {
    return std::any_of(block.settings.begin(), block.settings.end(), [&](const auto& s) { return boosts(block, s); });
}

Shaken shake(const BlockSpec& block, int length, unsigned seed, bool smooth, bool boosted) {
    std::mt19937 random(seed);
    const auto below = [&](size_t end) { return static_cast<size_t>(random() % end); };
    const auto share = [&] { return static_cast<double>(random()) / 4294967295.0; };
    Shaken shaken;
    std::vector<std::pair<std::string, std::function<double()>>> moving;
    for (const auto* s : settingsOf(block)) {
        if (s->changesLatency || !(s->accepts & acceptsParam)) continue;
        if (s->name == "limit") continue;  // On by default. Without it a loop may grow without end.
        double highest = s->max;
        if (!boosted && boosts(block, *s)) {
            if (!isNumber(*s)) continue;  // Off by default.
            highest = s->unit == "dB" ? 0 : 0.707;
        }
        const auto id = "p" + std::to_string(moving.size());
        std::string parameter;
        if (isNumber(*s)) {
            parameter = floatParam(id, s->unit, text(s->min), text(highest));
            if (s->unit.empty()) parameter = replaceAll(parameter, R"("unit":"")", R"("unit":null)");
            if (!smooth) parameter = replaceAll(parameter, R"("smoothingMs":20)", R"("smoothingMs":0)");
            if (s->kind == SettingKind::int_) parameter = replaceAll(parameter, R"("type":"float")", R"("type":"int")");
            if (s->kind == SettingKind::int_)
                parameter = replaceAll(parameter, std::string(R"("scale":{"kind":"linear"},"step":null,"smoothingMs":)") + (smooth ? "20," : "0,"), "");
            moving.emplace_back(id, [&share, s, highest] { return std::min(highest, valueAt(*s, share())); });
        } else if (s->kind == SettingKind::bool_) {
            parameter = boolParam(id, true);
            moving.emplace_back(id, [&below] { return static_cast<double>(below(2)); });
        } else {
            std::string options;
            for (const auto& option : s->options) options += (options.empty() ? "" : ",") + quoted(option);
            parameter = choiceParam(id, options, s->options[0]);
            moving.emplace_back(id, [&below, s] { return static_cast<double>(below(s->options.size())); });
        }
        shaken.values[s->name] = R"({"param":")" + id + "\"}";
        shaken.parameters += (shaken.parameters.empty() ? "" : ",") + parameter;
    }
    for (int time = 0; time < length; time += 1 + static_cast<int>(below(255)))
        for (const auto& [id, next] : moving) shaken.events.push_back({time, id, next()});
    return shaken;
}

}  // namespace

// The files hold every 13th frame of each variant as little-endian floats, left before right. When a
// block is meant to sound different, raise its version and run the update-golden target.
TEST_CASE("golden files") {
    constexpr size_t step = 13;
    const bool update = std::getenv("REACT2AP_UPDATE_GOLDEN") != nullptr;
    for (const auto* block : testedBlocks()) {
        if (onlyMeasures(*block)) continue;  // Passes its input through, which has its own test.
        for (const int version : block->versions) {
            const auto path = std::filesystem::path(REACT2AP_GOLDEN_DIR) / (block->name + ".v" + std::to_string(version) + ".f32");
            CAPTURE(path.string());
            std::vector<float> wanted, actual;
            for (size_t v = 0; v < variantCount(*block); ++v) {
                const auto engine = engineOf(graphOf(*block, variant(*block, v), v > 0, version), 48000, 512);
                const auto out = run(*engine, programme(), 512);
                for (size_t i = 0; i < out[0].size(); i += step) actual.insert(actual.end(), {out[0][i], out[1][i]});
            }
            const auto bytes = static_cast<std::streamsize>(actual.size() * sizeof(float));
            if (update) {
                std::ofstream(path, std::ios::binary).write(reinterpret_cast<const char*>(actual.data()), bytes);
                continue;
            }
            std::error_code error;
            REQUIRE(std::filesystem::file_size(path, error) == static_cast<std::uintmax_t>(bytes));
            wanted.resize(actual.size());
            std::ifstream(path, std::ios::binary).read(reinterpret_cast<char*>(wanted.data()), bytes);
            const size_t perVariant = actual.size() / variantCount(*block);
            for (size_t v = 0; v < variantCount(*block); ++v) {
                float largest = 0, peak = 1;
                for (size_t i = v * perVariant; i < (v + 1) * perVariant; ++i) {
                    peak = std::max(peak, std::fabs(wanted[i]));
                    if (const float difference = std::fabs(actual[i] - wanted[i]); !(difference <= largest)) largest = difference;
                }
                CAPTURE(v);
                // -100 dB, relative to the peak of sounds above full scale: rounding differs between
                // processors with and without fused multiply-add, and grows with the level.
                // Signalsmith Stretch amplifies rounding: changing its input by one rounding step moved the
                // output by up to -59 dB, and by -70 dB with the settings of variant 3. The variants of
                // pitchShift that use it have to agree to -60 dB.
                const bool usesStretch = block->name == "pitchShift" && v % 3 == 0;
                CHECK(largest <= (usesStretch ? 1e-3f : 1e-5f) * peak);
            }
        }
    }
}

// With boosts the level may be far higher, but must not grow without end. Blocks reset themselves when
// they reach infinity, so growth on the way there is what shows.
TEST_CASE("shaken settings give finite and limited output at every sample rate") {
    const int length = 24000;
    const auto input = noise(length);
    for (const auto* block : testedBlocks()) {
        CAPTURE(block->name);
        for (const double sampleRate : {44100.0, 48000.0, 88200.0, 96000.0, 192000.0})
            for (const auto& [smooth, boosted] : {std::pair{false, false}, {true, false}, {false, true}, {true, true}}) {
                CAPTURE(sampleRate);
                CAPTURE(smooth);
                CAPTURE(boosted);
                const auto shaken = shake(*block, length, static_cast<unsigned>(sampleRate) + smooth, smooth, boosted);
                const auto engine = engineOf(graphOf(*block, shaken.values, true, 1, shaken.parameters), sampleRate, 512);
                CHECK(peakOf(run(*engine, input, 512, shaken.events)) <= (boosted && boostsAny(*block) ? 1e9f : 15.85f));  // +24 dBFS. Also fails for NaN.
            }
    }
}

TEST_CASE("no block depends on the buffer size") {
    const int length = 12000;
    const auto input = noise(length);
    for (const auto* block : testedBlocks()) {
        CAPTURE(block->name);
        const auto shaken = shake(*block, length, 7, true, true);
        const auto d = graphOf(*block, shaken.values, true, 1, shaken.parameters);
        const auto expected = run(*engineOf(d, 48000, 512), input, 512, shaken.events);
        for (const int size : {1, 37, 4096}) {
            CAPTURE(size);
            CHECK(largestDifference(run(*engineOf(d, 48000, size), input, size, shaken.events), expected) <= 1e-5f);
        }
    }
}

TEST_CASE("every bypassed block returns its input, delayed by its latency") {
    const int length = 60000;
    const auto input = noise(length);
    for (const auto* block : testedBlocks()) {
        CAPTURE(block->name);
        for (const auto& values : latencyChoices(*block)) {
            CAPTURE(describe(values));
            auto d = graphOf(*block, values, false, 1, boolParam("off", true));
            d.nodes = replaceAll(d.nodes, R"("bypass":null)", R"("bypass":{"param":"off"})");
            const auto engine = engineOf(d, 48000, 512);
            const int latency = engine->latencySamples();
            const auto out = run(*engine, input, 512, {{100, "off", 1}});
            CHECK(largestDifference(out, delayed(input, latency), static_cast<size_t>(latency) + 4800) == 0);
        }
    }
}

TEST_CASE("the reported latency of every block is the measured one") {
    for (const auto* block : testedBlocks()) {
        CAPTURE(block->name);
        for (auto values : latencyChoices(*block)) {
            // Without repeats and other sounds that hide the first one.
            if (block->findSetting("mix") && block->name != "bitcrusher") values["mix"] = constantValue(block->name == "convolution" ? "100" : "0");
            if (block->name == "mix") values["amount"] = constantValue("0");  // Only the first input is connected.
            if (block->name == "granular") {  // Grains that start without a delay and fade in fast.
                values["positionJitter"] = constantValue("0");
                values["shape"] = constantValue(quoted("flat"));
            }
            CAPTURE(describe(values));
            const auto engine = engineOf(graphOf(*block, values, false), 48000, 512, true);
            const int latency = engine->latencySamples();
            if (block->latency == LatencyKind::none) CHECK(latency == 0);
            const auto out = run(*engine, impulse(latency + 4800), 512);
            if (latency == 0) {
                // These delay the sound on purpose, without reporting it.
                const int wanted = block->name == "feedback" ? 480 : block->name == "delaySamples" ? 100 : block->name == "vibrato" ? 21 : block->name == "pitchShift" ? 961 : 0;
                const auto start = std::find_if(out[0].begin(), out[0].end(), [](float x) { return std::fabs(x) > 1e-6f; });
                CHECK(start - out[0].begin() == wanted);
                continue;
            }
            // The delay of low frequencies, which is not a whole number for minimum phase filters.
            double sum = 0, weighted = 0;
            for (size_t i = 0; i < out[0].size(); ++i) {
                sum += static_cast<double>(out[0][i]);
                weighted += static_cast<double>(out[0][i]) * static_cast<double>(i);
            }
            CHECK(std::fabs(weighted / sum - latency) <= 0.5);
        }
    }
}

TEST_CASE("every block is silent after its reported tail") {
    const int sound = 4800, longest = 48000 * 20;
    for (const auto* block : testedBlocks()) {
        CAPTURE(block->name);
        int checked = 0;
        for (size_t v = 0; v < variantCount(*block); ++v) {
            CAPTURE(v);
            const auto engine = engineOf(graphOf(*block, variant(*block, v), v > 0), 48000, 512);
            auto audio = noise(sound);
            run(*engine, audio, 512);
            const auto tail = engine->tailSamples();
            if (tail == infiniteTail || tail > longest) continue;
            // The late copy of the input ends 7 samples after it.
            const auto from = static_cast<size_t>(engine->latencySamples() + tail + 7);
            CHECK(peakOf(run(*engine, constant(static_cast<int>(from) + 4800, 0, 0), 512), from) <= 1e-6f);  // -120 dB.
            ++checked;
        }
        if (block->tail != TailKind::infinite) CHECK(checked > 0);
    }
}
