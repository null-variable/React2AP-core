// Renders a graph offline, as described by a job file. The engine side of `react2ap test`.
#pragma once

#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

#include "bridge/message.h"
#include "engine/graph.h"

namespace react2ap {

enum class SignalKind { sine, noise, impulse, silence };

struct Signal {
    SignalKind kind = SignalKind::silence;
    double frequency = 1000;  // sine only.
    double seconds = 1;
    double level = -12;  // The peak in dBFS.
};

struct AutomationPoint {
    double seconds = 0;
    MessageValue value;
};

// Paths are absolute, or relative to the working directory.
struct RenderJob {
    std::filesystem::path graph;
    std::filesystem::path bundle;  // Where the default resources are.
    std::filesystem::path output;
    std::variant<Signal, std::filesystem::path> input;
    int sampleRate = 48000;
    int blockSize = 512;
    std::map<std::string, MessageValue> parameters;
    std::map<std::string, std::vector<AutomationPoint>> automation;
    std::vector<TimedMidi> midi;  // Timed from the start of the input.
    std::map<std::string, std::filesystem::path> resources;
    std::optional<std::filesystem::path> state;      // Loaded first. Parameters and resources above change it.
    std::optional<std::filesystem::path> saveState;  // Gets the state that the rendering starts with.
};

struct Rendering {
    std::vector<std::vector<float>> channels;  // The main output, as long as the input. Not moved by the latency.
    int sampleRate = 48000;
    int latency = 0;  // In samples.
    std::optional<int64_t> tail;  // In samples, with the settings at the end. Empty when it may never end.
    // -200 stands for silence.
    double peakDb = -200, rmsDb = -200, lufs = -200;
};

// These return nothing, with the reasons added to `errors`, when they fail. In a job file, paths are
// relative to the file.
std::optional<RenderJob> readJob(const std::filesystem::path& file, std::vector<GraphError>& errors);
std::optional<Rendering> render(const RenderJob& job, std::vector<GraphError>& errors);

// As 32-bit float.
bool writeWav(const std::filesystem::path& file, const Rendering& rendering);

}  // namespace react2ap
