#include "engine/engine.h"

#include <algorithm>
#include <atomic>
#include <optional>
#include <string>
#include <utility>

#include "blocks/registry.h"
#include "engine/catalog.h"
#include "engine/node_graph.h"
#include "engine/signal_path.h"
#include "platform/denormals.h"

namespace react2ap {

struct Engine::Impl {
    explicit Impl(Graph g)
        : graph(std::move(g)), store(graph.parameters), resources(graph.resources.size()), nodes(graph, timeline) {
        for (size_t i = 0; i < graph.parameters.size(); ++i)
            if (graph.parameters[i].isBypass) hostBypassParameter = i;
        for (size_t i = 0; i < nodes.all().size(); ++i)
            if (nodes.all()[i].isInput() && nodes.all()[i].isMainBus) mainInput = i;
        for (const auto& stream : graph.streams) {
            auto* node = nodes.find(stream.node);
            if (stream.kind == StreamKind::modValue) {
                modOutlets.push_back({&stream, node->source.get(), false, std::nullopt});
                continue;
            }
            const auto found =
                std::find_if(feeds.begin(), feeds.end(), [&](const Feed& feed) { return feed.node == node; });
            auto& feed = found == feeds.end() ? feeds.emplace_back(Feed{node, {}}) : *found;
            feed.outlets.push_back({&stream, false});
        }
    }

    // The data of a node can only be taken once, so all its streams share it.
    struct Outlet {
        const Stream* stream;
        bool subscribed;
    };
    struct Feed {
        RuntimeNode* node;
        std::vector<Outlet> outlets;

        bool isSubscribed() const {
            return std::any_of(outlets.begin(), outlets.end(), [](const Outlet& outlet) { return outlet.subscribed; });
        }
    };

    struct ModOutlet {
        const Stream* stream;
        const SourceValues* source;
        bool subscribed;
        std::optional<float> sent;  // Only changes are passed on.
    };

    const Graph graph;
    ParameterStore store;
    std::vector<ResourceSlot> resources;  // One for each resource of the graph, in the same order.
    Timeline timeline{store, resources};
    NodeGraph nodes;
    std::optional<size_t> hostBypassParameter;
    std::optional<size_t> mainInput;  // Index in nodes.
    BypassSwitch hostBypass;
    AlignmentDelay hostBypassDelay;
    int maxFrames = 0;
    std::atomic<int64_t> tail{0};
    std::vector<Feed> feeds;  // Message thread.
    std::vector<ModOutlet> modOutlets;  // Message thread.

    bool canBypass() const { return hostBypassParameter && mainInput; }

    // Null when the graph has no such resource of that kind.
    ResourceSlot* findSlot(std::string_view id, ResourceKind kind) {
        const auto* found = graph.findResource(id);
        if (!found || found->kind != kind) return nullptr;
        return &resources[static_cast<size_t>(found - graph.resources.data())];
    }

    void activate(double rate, int frames) {
        maxFrames = frames;
        timeline.sampleRate = rate;
        timeline.tempo = 120;
        timeline.beat.reset();
        timeline.position = 0;
        store.prepare(rate, frames);
        nodes.prepare(rate, frames, 1, 0);
        nodes.restartSources();  // Preparing computed their first values without a song position.

        hostBypass.prepare(rate, nodes.latencySamples());
        if (canBypass()) {
            hostBypass.snap(store.current(*hostBypassParameter) != 0);
            hostBypassDelay.prepare(nodes.latencySamples(), nodes.all()[*mainInput].outputChannels, frames);
        }
        updateTail();
        for (auto& feed : feeds) feed.node->block->stream()->setActive(feed.isSubscribed());
        for (auto& outlet : modOutlets) outlet.sent.reset();
    }

    bool isActive() const { return maxFrames > 0; }

    bool setSubscribed(std::string_view id, bool subscribed) {
        for (auto& feed : feeds)
            for (auto& outlet : feed.outlets) {
                if (outlet.stream->id != id) continue;
                const bool before = feed.isSubscribed();
                outlet.subscribed = subscribed;
                if (isActive() && feed.isSubscribed() != before) feed.node->block->stream()->setActive(!before);
                return true;
            }
        for (auto& outlet : modOutlets) {
            if (outlet.stream->id != id) continue;
            outlet.subscribed = subscribed;
            outlet.sent.reset();
            return true;
        }
        return false;
    }

    void readStreams(double seconds, const std::function<void(const Stream&, const StreamData&)>& receive) {
        if (!isActive()) return;
        StreamData data;
        for (auto& feed : feeds) {
            if (!feed.isSubscribed() || !feed.node->block->stream()->update(seconds, data)) continue;
            for (const auto& outlet : feed.outlets)
                if (outlet.subscribed) receive(*outlet.stream, data);
        }
        for (auto& outlet : modOutlets) {
            if (!outlet.subscribed) continue;
            const float value = outlet.source->latest.load(std::memory_order_relaxed);
            if (outlet.sent == value) continue;
            outlet.sent = value;
            receive(*outlet.stream, ModData{value});
        }
    }

    void deactivate() {
        hostBypassDelay = {};
        nodes.release();
        maxFrames = 0;
    }

    void reset() {
        store.reset();
        timeline.position = 0;
        nodes.clear();
        nodes.restartSources();
        if (!canBypass()) return;
        hostBypass.snap(store.current(*hostBypassParameter) != 0);
        hostBypassDelay.reset();
    }

    void updateTail() { tail.store(nodes.tailSamples(), std::memory_order_relaxed); }

    bool process(const ProcessData& data) {
        const FlushDenormals flush;
        store.beginBuffer(data.events);
        nodes.beginBuffer();
        timeline.offline = data.offline;
        timeline.midi = data.midi;
        timeline.bufferStart = timeline.position;
        bool idle = true;
        for (int offset = 0; offset < data.frames;) {
            const int frames = beginChunk(offset, data);
            readInputs(data, offset, frames);
            nodes.run(frames);
            writeOutputs(data, offset, frames);
            idle = isIdle();
            offset += frames;
            timeline.position += frames;
        }
        timeline.midi = {};  // Only lasts as long as the call.
        store.endBuffer();
        updateTail();
        return idle;
    }

    // Settles the settings and decides which nodes run. Returns the chunk's length.
    int beginChunk(int offset, const ProcessData& data) {
        store.begin(offset);
        const bool onGrid = store.phase() == 0;
        if (onGrid) timeline.tempo = data.tempo;
        timeline.beatsPerSample = data.tempo / 60 / timeline.sampleRate;
        timeline.beat = data.beat;
        if (timeline.beat) *timeline.beat += timeline.beatsPerSample * offset;
        nodes.updateSettings(0, 1);
        if (onGrid) {
            if (canBypass()) hostBypass.update(store.current(*hostBypassParameter) != 0);
            nodes.findNeededNodes(hostBypass.needsProcessing());
        }

        // A new tempo waits for the next grid point, and whole numbers cannot move within a chunk.
        const bool stopAtGrid = timeline.tempo != data.tempo || nodes.hasMovingWholeNumbers() ||
                                hostBypass.isSwitching() || nodes.isSwitching();
        int limit = std::min(data.frames, offset + maxFrames);
        if (stopAtGrid) limit = std::min(limit, offset + controlInterval - store.phase());
        const int frames = store.extend(offset, limit);
        nodes.updateSettings(0, frames);
        return frames;
    }

    // Copies, because the host's output may be the same memory.
    void readInputs(const ProcessData& data, int offset, int frames) {
        for (auto& n : nodes.all()) {
            if (!n.isInput()) continue;
            if (n.isMidiBus) {
                n.midi.clear();
                for (const auto& event : data.midi)
                    if (event.bus == n.bus && event.time >= offset && event.time < offset + frames)
                        insertInOrder(n.midi, {event.time - offset, event.bytes});
                continue;
            }
            n.outputs[0] = nodes.silence(n.outputChannels);
            if (n.bus >= data.inputs.size() || !data.inputs[n.bus].channels[0]) continue;
            const auto out = n.buffers[0].output();
            for (size_t c = 0; c < static_cast<size_t>(n.outputChannels); ++c)
                std::copy_n(data.inputs[n.bus].channels[c] + offset, frames, out.channels[c]);
            const auto level = measure(n.buffers[0].view(), frames);
            if (level.finite && !level.silent) n.outputs[0] = n.buffers[0].view();
        }
    }

    void writeOutputs(const ProcessData& data, int offset, int frames) {
        const auto dry = canBypass() ? hostBypassDelay.run(nodes.all()[*mainInput].outputs[0], frames) : nodes.silence(1);
        for (const auto& n : nodes.all()) {
            if (!n.isOutput()) continue;
            if (n.isMidiBus) {
                if (!data.midiOutput) continue;
                for (const auto& event : n.midi) insertInOrder(*data.midiOutput, {event.time + offset, event.bytes, n.bus});
                continue;
            }
            if (n.bus >= data.outputs.size()) continue;
            const auto& host = data.outputs[n.bus].channels;
            if (!host[0]) continue;
            const auto passed = n.isMainBus ? dry : nodes.silence(1);
            for (int i = 0; i < frames; ++i) {
                const float wet = hostBypass.wet(i);
                std::array<float, 2> out;
                for (size_t c = 0; c < 2; ++c) {
                    const float a = passed.channels[c][i];
                    const float b = n.outputs[0].channels[c][i];
                    // Exact at both ends.
                    out[c] = wet >= 1 ? b : wet <= 0 ? a : a + (b - a) * wet;
                }
                if (n.outputChannels == 1) {
                    host[0][offset + i] = (out[0] + out[1]) * 0.5f;
                } else {
                    host[0][offset + i] = out[0];
                    host[1][offset + i] = out[1];
                }
            }
        }
        hostBypass.advance(frames);
    }

    bool isIdle() const {
        return !hostBypass.isSwitching() && !(canBypass() && hostBypassDelay.pending()) && nodes.isIdle();
    }
};

std::unique_ptr<Engine> Engine::create(Graph graph, std::vector<GraphError>& errors) {
    const auto errorsBefore = errors.size();
    const auto check = [&](const std::vector<Node>& nodes, const std::string& scope) {
        for (size_t i = 0; i < nodes.size(); ++i) {
            const auto& node = nodes[i];
            const auto& spec = *findBlock(node.type);
            if (node.type != "busIn" && node.type != "busOut" && !createBlock(node.type, Settings(spec)))
                errors.push_back({"E_UNKNOWN_BLOCK", scope + ".nodes[" + std::to_string(i) + "].type",
                                  "This engine cannot run " + node.type + " yet"});
            // Parameters behind latency settings must hold still until the next activation.
            for (const auto& [name, value] : node.settings)
                if (const auto* ref = std::get_if<ParamRef>(&value); ref && spec.findSetting(name)->changesLatency)
                    graph.parameters[static_cast<size_t>(graph.findParameter(ref->id) - graph.parameters.data())]
                        .changesLatency = true;
        }
    };
    check(graph.nodes, "graph");
    for (size_t i = 0; i < graph.subgraphs.size(); ++i)
        check(graph.subgraphs[i].nodes, "subgraphs[" + std::to_string(i) + "]");
    if (errors.size() != errorsBefore) return nullptr;
    return std::unique_ptr<Engine>(new Engine(std::make_unique<Impl>(std::move(graph))));
}

Engine::Engine(std::unique_ptr<Impl> state) : impl(std::move(state)) {}
Engine::~Engine() = default;

const Graph& Engine::graph() const { return impl->graph; }
ParameterStore& Engine::parameters() { return impl->store; }

bool Engine::setImpulse(std::string_view resource, std::shared_ptr<const Impulse> impulse) {
    auto* slot = impl->findSlot(resource, ResourceKind::impulse);
    if (slot) slot->impulse.set(std::move(impulse));
    return slot != nullptr;
}

bool Engine::setSample(std::string_view resource, std::shared_ptr<const Sample> sample) {
    auto* slot = impl->findSlot(resource, ResourceKind::sample);
    if (slot) slot->sample.set(std::move(sample));
    return slot != nullptr;
}

bool Engine::setWavetable(std::string_view resource, std::shared_ptr<const Wavetable> wavetable) {
    auto* slot = impl->findSlot(resource, ResourceKind::wavetable);
    if (slot) slot->wavetable.set(std::move(wavetable));
    return slot != nullptr;
}

void Engine::activate(double sampleRate, int maxFrames) { impl->activate(sampleRate, maxFrames); }
void Engine::deactivate() { impl->deactivate(); }
void Engine::reset() REACT2AP_REALTIME { impl->reset(); }
bool Engine::setSubscribed(std::string_view stream, bool subscribed) { return impl->setSubscribed(stream, subscribed); }
void Engine::readStreams(double seconds, const std::function<void(const Stream&, const StreamData&)>& receive) {
    impl->readStreams(seconds, receive);
}
bool Engine::process(const ProcessData& data) REACT2AP_REALTIME { return impl->process(data); }
size_t Engine::midiOutputCapacity() const {
    size_t capacity = 0;
    for (const auto& n : impl->nodes.all())
        if (n.isOutput() && n.isMidiBus) capacity += n.midi.capacity();
    return capacity;
}
int Engine::latencySamples() const { return impl->nodes.latencySamples(); }
int64_t Engine::tailSamples() const { return impl->tail.load(std::memory_order_relaxed); }

}  // namespace react2ap
