// Runs the nodes of one scope: the top-level graph, or one copy of a subgraph.
#pragma once

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "engine/block.h"
#include "engine/catalog.h"
#include "engine/graph.h"
#include "engine/midi_output.h"
#include "engine/parameters.h"
#include "engine/signal_path.h"
#include "resources/resource_slot.h"

namespace react2ap {

// What every scope of an engine shares. Changes only between chunks.
struct Timeline {
    ParameterStore& store;
    std::span<const ResourceSlot> resources;  // One for each resource of the graph, in the same order.
    double sampleRate = 48000;  // The host's. Oversampled scopes run faster.
    double tempo = 120;
    bool offline = false;
    std::optional<double> beat = std::nullopt;  // The song position at the start of the chunk.
    double beatsPerSample = 0;    // At the host's sample rate.
    int64_t position = 0;         // Samples of the host from the start of the grid to the chunk.
    std::span<const MidiEvent> midi = {};  // Of the host's whole buffer, in time order.
    int64_t bufferStart = 0;      // The position at which that buffer starts.
};

// The values of a modulation source at the grid points around the chunk.
struct SourceValues {
    std::vector<double> points;
    size_t count = 0;
    int64_t first = 0;    // The number of the first point, counted from the start of the grid.
    int64_t next = 0;     // The number of the point after the last one computed. 0 before any.
    int64_t heard = 0;    // The position up to which the source got its MIDI.
    int start = 0;        // Where the first point lies, in samples of the source's scope from the store's first point.
    int factor = 1;       // Of the source's scope.
    bool moving = false;  // Within the chunk.
    bool used = false;    // By a setting or a stream.
    bool listening = false;  // Heard something since the block's last reset.
    std::atomic<float> latest{0};  // For the screen.

    // `position` counts samples of a scope with `scopeFactor` from the store's first point.
    double at(int position, int scopeFactor) const;
};

struct Modulation {
    std::string_view id;
    const SourceValues* source = nullptr;
    double amount = 0;
    std::optional<size_t> amountParameter;
};

// Connects a setting to what moves it: a parameter, the tempo or modulation sources.
struct Binding {
    Setting* setting = nullptr;
    const SettingSpec* spec = nullptr;
    std::optional<size_t> parameter;
    double factor = 1;            // From the parameter's unit to the setting's.
    std::vector<double> options;  // For choices: the setting's option index for each parameter option.
    double quarterNotes = 0;      // Above 0 for tempo-synced times and rates, which have no parameter.
    double constant = 0;          // The base of a modulated setting with neither.
    std::vector<Modulation> modulations;
    double shortened = 0;         // Taken off the value to make up for the delay of a feedback loop.

    double convert(double value) const;
    double atTempo(double tempo) const;
};

struct Source {
    size_t node = 0;
    size_t port = 0;  // Among the audio outputs of the node.
    AlignmentDelay delay;
};

struct InputPort {
    std::vector<Source> sources;
    int channels = 1;
    bool used = false;
    StereoBuffer sum;
};

class NodeGraph;

struct RuntimeNode {
    RuntimeNode(const Node& n, const BlockSpec& s);
    RuntimeNode(RuntimeNode&&) noexcept;
    ~RuntimeNode();

    const Node* node;
    const BlockSpec* spec;
    Settings settings;
    std::vector<Binding> bindings;
    // Only for the structure nodes that run a subgraph: one copy, or one for each voice.
    std::vector<std::unique_ptr<NodeGraph>> subgraphs;
    std::vector<SubgraphRunner*> runners;  // The same copies, as the block sees them.
    std::unique_ptr<Block> block;         // Null for the inputs and outputs of the scope.
    std::unique_ptr<SourceValues> source;  // Only for modulation sources. Those without audio never count as needed.
    size_t bus = 0;  // For bus nodes: the index among the buses of its direction and kind.
    bool isMainBus = false;  // Of the audio.
    bool isMidiBus = false;
    std::vector<size_t> midiSources;  // Nodes whose MIDI comes in here.
    std::vector<MidiEvent> midi;      // What the node passes on in this chunk, in time order.
    std::unique_ptr<MidiOutput> midiOutput;  // Only for MIDI blocks. They always run, and never count as needed.
    bool midiBypassed = false;  // Only for MIDI blocks. Changes on grid points.
    std::vector<InputPort> inputs;
    std::vector<AudioView> views;  // One for each input.
    int outputChannels = 1;
    // One for each audio output. An output of the scope keeps what it passes on in the first view.
    std::vector<StereoBuffer> buffers{1};
    std::vector<OutputView> outputViews;
    std::vector<AudioView> outputs{1};

    int inputLatency = 0;  // All inputs are delayed to this. Below 0 when they are early.
    int outputLatency = 0;
    bool early = false;    // Every path to here has a delay that was shortened by the loop's delay.
    int64_t tail = 0;      // Of everything up to and including this node.

    // The values at some grid points of a chunk depend on audio of the same chunk, so the settings
    // are only complete when the node's turn comes.
    bool late = false;

    bool alwaysNeeded = false;
    bool needed = false;
    bool running = false;
    bool started = false;  // Only for generators: the block was reset and has heard all MIDI since then.
    int64_t quietInput = 0;  // Silent samples since the last sound.
    int64_t quietOutput = 0;
    int64_t lastTail = 0;  // The block's tail at the last silent call, 0 after a sound.

    std::optional<size_t> bypassParameter;
    bool constantBypass = false;
    BypassSwitch bypass;
    AlignmentDelay bypassDelay;

    bool isInput() const { return node->type == "busIn"; }
    bool isOutput() const { return node->type == "busOut"; }
    bool canBypass() const { return constantBypass || bypassParameter; }
    // Whether the block makes sound without an audio input.
    bool isGenerator() const { return block && !source && !midiOutput && inputs.empty(); }
    // Whether something uses the value that the node takes from its audio.
    bool isListening() const { return source && source->used && !inputs.empty(); }
    bool isSilent() const {
        return std::all_of(outputs.begin(), outputs.end(), [](const AudioView& view) { return view.silent; });
    }
};

class NodeGraph final : public SubgraphRunner {
public:
    // The top-level graph.
    NodeGraph(const Graph& graph, const Timeline& timeline);
    // A copy of a subgraph.
    NodeGraph(const Graph& graph, const Subgraph& subgraph, const Timeline& timeline);

    void prepare(double sampleRate, int maxFrames, int channels, int loopDelay) override;
    int latencySamples() const override { return latency; }
    int64_t tailSamples() override;
    // Whether nothing sounds any more, inside delays included.
    bool isIdle() const;

    // Only for subgraphs.
    void reset() override { fresh = true; }
    void restart() override;
    void setVoice(const Voice* newVoice) override;
    bool hasEnvelope() const override;
    bool playsOn() const override;
    AudioView process(const AudioView& input, int start, int frames) override;

    // ---- For the engine, which runs the top-level graph chunk by chunk

    // Forgets all sound, without allocating.
    void clear();
    // Starts the modulation sources anew, in subgraphs too.
    void restartSources();
    // Before the first chunk of each buffer of the host.
    void beginBuffer();
    // Frees everything prepare allocated.
    void release();
    // Brings the settings to `start`, counted from the beginning of the engine's chunk in samples of
    // this scope, and gives moving floats their values for the `frames` samples from there.
    void updateSettings(int start, int frames);
    // Runs only on grid points, so that the result does not depend on the buffer size.
    void findNeededNodes(bool anyNeeded);
    // While true, the next run may not go past the next grid point.
    bool isSwitching() const;
    // Whether a whole-number setting follows a moving parameter. It cannot move within a chunk.
    bool hasMovingWholeNumbers() const;
    // Runs everything but the inputs of the scope.
    void run(int frames);

    // Looks inside subgraphs too. Null when there is no such node.
    RuntimeNode* find(std::string_view id);
    std::vector<RuntimeNode>& all() { return nodes; }
    const std::vector<RuntimeNode>& all() const { return nodes; }
    AudioView silence(int channelCount) const { return {{zeros.data(), zeros.data()}, channelCount, true}; }

private:
    void buildNode(const Node& node);
    void buildBus(RuntimeNode& n);
    void buildSetting(RuntimeNode& n, const SettingSpec& spec);
    void connect(const std::vector<Edge>& edges);
    double bindParameter(Binding& binding, const ParamRef& ref) const;
    double bindBeats(Binding& binding, const BeatsRef& beats) const;
    void sortNodes();
    using Reach = std::unordered_map<std::string_view, SourceValues*>;
    void linkSources(Reach reach);
    void findLateNodes();

    void prepareNode(RuntimeNode& n);
    void prepareSource(RuntimeNode& n);
    bool shortenDelay(RuntimeNode& n);
    void updateNode(RuntimeNode& n, int frames);
    void updateBinding(Binding& binding, int frames);
    void updateSource(RuntimeNode& n, int frames);
    void updatePitch(int frames);
    void gatherMidi(RuntimeNode& n) const;
    void sendMidi(RuntimeNode& n, int64_t end) const;
    double parameterAt(size_t parameter, int position) const;
    bool wantsBypass(const RuntimeNode& n) const;
    void silenceOutputs(RuntimeNode& n) const;
    AudioView gather(InputPort& port, int frames);
    void processNode(RuntimeNode& n, int frames);
    void runMidiBlock(RuntimeNode& n, int frames);
    void runBlock(RuntimeNode& n, bool silent, int frames);
    void listen(RuntimeNode& n, int frames);
    ProcessArgs argsFor(const RuntimeNode& n, int frames) const;
    bool hasFaded(RuntimeNode& n) const;

    const Graph& graph;
    const Timeline& timeline;
    const bool nested;  // Runs a subgraph.
    std::vector<RuntimeNode> nodes;  // In processing order.
    AlignedBuffer zeros;
    StereoBuffer result;  // Of a subgraph.
    const Voice* voice = nullptr;  // Only inside voices.
    Setting pitch;                 // Of the voice, at the grid points of this scope.
    double sampleRate = 48000;
    int maxFrames = 0;
    int channels = 1;     // Of a subgraph's input and output.
    int loopDelay = 0;
    int factor = 1;       // Samples of this scope for each sample of the host.
    int latency = 0;
    int chunkStart = 0;
    int phase = 0;        // Samples since the last grid point of this scope.
    bool fresh = true;    // The next process call starts from a cleared state.
};

}  // namespace react2ap
