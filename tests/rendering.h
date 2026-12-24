// Runs graphs and compares sounds in tests.
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstdint>
#include <memory>
#include <numbers>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "doctest/doctest.h"
#include "engine/engine.h"
#include "graph_json.h"

namespace react2ap::test {

// Counted by the operator new in engine_test.cpp.
inline thread_local bool countAllocations = false;
inline thread_local int allocations = 0;

using Channel = std::vector<float>;
using Stereo = std::array<Channel, 2>;

struct Event {
    int time;
    std::string parameter;
    double value;
};

inline std::unique_ptr<Engine> makeEngine(const Document& document) {
    auto parsed = parseGraph(document.json());
    for (const auto& e : parsed.errors) MESSAGE(e.code << " " << e.path << " " << e.message);
    REQUIRE(parsed.graph);
    std::vector<GraphError> errors;
    auto engine = Engine::create(std::move(*parsed.graph), errors);
    REQUIRE(engine);
    return engine;
}

// The different error codes of the document, in alphabetical order.
inline std::string codes(const Document& d) {
    const auto result = parseGraph(d.json());
    std::set<std::string> unique;
    for (const auto& e : result.errors) unique.insert(e.code);
    std::string out;
    for (const auto& code : unique) out += (out.empty() ? "" : " ") + code;
    return out;
}

inline MidiEvent midiAt(int time, int status, int first, int second = 0) {
    return {time, {static_cast<uint8_t>(status), static_cast<uint8_t>(first), static_cast<uint8_t>(second)}};
}

inline size_t parameterIndex(const Engine& engine, const std::string& id) {
    const auto* parameter = engine.graph().findParameter(id);
    REQUIRE(parameter);
    return static_cast<size_t>(parameter - engine.graph().parameters.data());
}

// Processes in place, as many hosts do. The events must be in time order.
inline Stereo run(Engine& engine, Stereo audio, int bufferSize, const std::vector<Event>& events = {}) {
    const int length = static_cast<int>(audio[0].size());
    size_t next = 0;
    allocations = 0;
    for (int start = 0; start < length; start += bufferSize) {
        const int frames = std::min(bufferSize, length - start);
        std::vector<ParameterEvent> now;
        for (; next < events.size() && events[next].time < start + frames; ++next)
            now.push_back({events[next].time - start, parameterIndex(engine, events[next].parameter), events[next].value});
        const HostInput input{{audio[0].data() + start, audio[1].data() + start}};
        const HostOutput output{{audio[0].data() + start, audio[1].data() + start}};
        countAllocations = true;
        engine.process({{&input, 1}, {&output, 1}, now, frames, 120, true});  // Offline: faster than real time.
        countAllocations = false;
    }
    CHECK(allocations == 0);
    return audio;
}

inline Stereo render(const Document& document, const Stereo& input, int bufferSize = 512,
              const std::vector<Event>& events = {}, double sampleRate = 48000) {
    const auto engine = makeEngine(document);
    engine->activate(sampleRate, bufferSize);
    return run(*engine, input, bufferSize, events);
}

inline Stereo noise(int length) {
    Stereo out{Channel(static_cast<size_t>(length)), Channel(static_cast<size_t>(length))};
    uint32_t state = 1;
    for (auto& channel : out)
        for (auto& sample : channel) {
            state = state * 1664525u + 1013904223u;
            sample = static_cast<float>(static_cast<int32_t>(state)) / 4294967296.0f;
        }
    return out;
}

inline Stereo constant(int length, float left, float right) {
    return {Channel(static_cast<size_t>(length), left), Channel(static_cast<size_t>(length), right)};
}

inline Stereo impulse(int length) {
    auto out = constant(length, 0, 0);
    out[0][0] = out[1][0] = 1;
    return out;
}

// `turns` is the frequency relative to the sample rate and `phase` is in turns.
inline Stereo sine(int length, double turns, double amplitude, double phase = 0) {
    auto out = constant(length, 0, 0);
    for (auto& channel : out)
        for (size_t i = 0; i < channel.size(); ++i)
            channel[i] = static_cast<float>(amplitude * std::sin(2 * std::numbers::pi * (turns * static_cast<double>(i) + phase)));
    return out;
}

// The amplitude of a sine at `turns` over the last 4800 samples.
inline double amplitudeAt(const Channel& channel, double turns) {
    std::complex<double> sum = 0;
    for (size_t i = channel.size() - 4800; i < channel.size(); ++i)
        sum += static_cast<double>(channel[i]) * std::polar(1.0, -2 * std::numbers::pi * turns * static_cast<double>(i));
    return 2 * std::abs(sum) / 4800;
}

inline Stereo delayed(const Stereo& input, int samples) {
    auto out = input;
    for (auto& channel : out) {
        std::rotate(channel.begin(), channel.end() - samples, channel.end());
        std::fill_n(channel.begin(), samples, 0.0f);
    }
    return out;
}

inline float largestDifference(const Stereo& a, const Stereo& b, size_t from = 0) {
    float largest = 0;
    for (size_t c = 0; c < 2; ++c) {
        REQUIRE(a[c].size() == b[c].size());
        for (size_t i = from; i < a[c].size(); ++i) {
            const float difference = std::fabs(a[c][i] - b[c][i]);
            if (!(difference <= largest)) largest = difference;  // Keeps NaN.
        }
    }
    return largest;
}

inline float largestStep(const Channel& channel) {
    float largest = 0;
    for (size_t i = 1; i < channel.size(); ++i) largest = std::max(largest, std::fabs(channel[i] - channel[i - 1]));
    return largest;
}

// Plays 9600 samples at 120 BPM, where a quarter note lasts 24000. Without a beat the host is stopped.
inline Stereo playFrom(const Document& d, std::optional<double> beat) {
    const auto engine = makeEngine(d);
    engine->activate(48000, 480);
    auto audio = constant(9600, 1, 1);
    for (int start = 0; start < 9600; start += 480) {
        const HostInput input{{audio[0].data() + start, audio[1].data() + start}};
        const HostOutput output{{audio[0].data() + start, audio[1].data() + start}};
        engine->process({{&input, 1}, {&output, 1}, {}, 480, 120, true, beat});
        if (beat) *beat += 480 / 24000.0;
    }
    return audio;
}

inline Document chain(const std::string& type, const std::string& settings, const std::string& parameters = "") {
    Document d;
    d.parameters = parameters;
    d.nodes = node("n", type, settings);
    d.edges = edge("input_main:out", "n:in") + "," + edge("n:out", "output_main:in");
    return d;
}

}  // namespace react2ap::test
