// Runs a checked graph: activate, process any number of buffers, deactivate.
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

#include "engine/block.h"
#include "engine/graph.h"
#include "engine/parameters.h"
#include "engine/stream.h"
#include "platform/realtime.h"

namespace react2ap {

struct Impulse;
class Sample;
class Wavetable;

// Channel pointers of one bus, as many as the bus declares. Null means the host left it unconnected.
struct HostInput {
    std::array<const float*, 2> channels{};
};
struct HostOutput {
    std::array<float*, 2> channels{};
};

struct ProcessData {
    std::span<const HostInput> inputs;    // The audio input buses in declaration order.
    std::span<const HostOutput> outputs;  // The audio output buses. May share memory with inputs.
    std::span<const ParameterEvent> events;
    int frames = 0;
    double tempo = 120;
    bool offline = false;  // The host is rendering, not playing in real time.
    std::optional<double> beat = std::nullopt;  // The song position in quarter notes. Empty while stopped.
    std::span<const MidiEvent> midi = {};  // In time order, at most maxMidiEvents.
    // Gets what the MIDI output buses send, in time order. Has to have room for
    // Engine::midiOutputCapacity() events, because it does not grow.
    std::vector<MidiEvent>* midiOutput = nullptr;
};

class Engine {
public:
    // Null, with the reasons added to `errors`, when the graph needs something this engine cannot run.
    static std::unique_ptr<Engine> create(Graph graph, std::vector<GraphError>& errors);
    ~Engine();

    const Graph& graph() const;
    ParameterStore& parameters();

    // Any thread but the audio thread, also while playing. Null empties the resource, which silences
    // the blocks that use it. Both return false when the graph has no such resource of that kind.
    bool setImpulse(std::string_view resource, std::shared_ptr<const Impulse> impulse);
    bool setSample(std::string_view resource, std::shared_ptr<const Sample> sample);
    bool setWavetable(std::string_view resource, std::shared_ptr<const Wavetable> wavetable);

    // Message thread. activate allocates everything process needs.
    void activate(double sampleRate, int maxFrames);
    void deactivate();

    // Message thread, also while playing. Streams without a subscription cost next to nothing.
    // Subscriptions outlast activations. Returns false when the graph has no such stream.
    bool setSubscribed(std::string_view stream, bool subscribed);
    // Once for each screen frame, `seconds` after the last one. Hands over the subscribed streams that
    // have something new.
    void readStreams(double seconds, const std::function<void(const Stream&, const StreamData&)>& receive);

    // Audio thread, while active. Forgets all sound, as after activate.
    void reset() REACT2AP_REALTIME;
    // Audio thread. Returns true when the host may stop calling until there is input again.
    bool process(const ProcessData& data) REACT2AP_REALTIME;

    // The most events one process call can send.
    size_t midiOutputCapacity() const;

    // Fixed between activations.
    int latencySamples() const;
    // How long the output lasts after the input, latency not included. Follows the settings.
    // infiniteTail when it may never end.
    int64_t tailSamples() const;

private:
    struct Impl;
    explicit Engine(std::unique_ptr<Impl> state);
    std::unique_ptr<Impl> impl;
};

}  // namespace react2ap
