// Building, activation and settings. Processing is in node_graph_process.cpp.
#include "engine/node_graph.h"

#include <cmath>
#include <string>
#include <unordered_map>
#include <utility>

#include "blocks/registry.h"

namespace react2ap {
namespace {

constexpr double slowestTempo = 20;

size_t parameterIndex(const Graph& graph, const std::string& id) {
    return static_cast<size_t>(graph.findParameter(id) - graph.parameters.data());
}

const std::string& constString(const Node& node, const std::string& setting) {
    return std::get<std::string>(std::get<ConstValue>(node.settings.at(setting)));
}

double settingNumber(const SettingSpec& spec, const ConstValue& value) {
    if (const auto* number = std::get_if<double>(&value)) return *number;
    if (const auto* flag = std::get_if<bool>(&value)) return *flag ? 1 : 0;
    if (spec.kind != SettingKind::choice) return 0;  // Text has no number.
    const auto found = std::find(spec.options.begin(), spec.options.end(), std::get<std::string>(value));
    return static_cast<double>(found - spec.options.begin());
}

void setConstant(Setting& setting, const SettingSpec& spec, const ConstValue& value) {
    if (const auto* table = std::get_if<std::vector<double>>(&value)) setting.table = *table;
    else setting.points[0] = settingNumber(spec, value);
}

// The boundary of a subgraph works like a pair of bus nodes.
Node boundary(const char* id, const char* type) {
    Node node;
    node.id = id;
    node.type = type;
    return node;
}

}  // namespace

double Binding::convert(double value) const {
    if (!options.empty()) return options[static_cast<size_t>(value)];
    if (spec->kind == SettingKind::bool_) return value;
    value = std::clamp(value * factor, spec->min, spec->max);
    return (spec->kind == SettingKind::int_ ? std::round(value) : value) - shortened;
}

double Binding::atTempo(double tempo) const {
    const double seconds = quarterNotes * 60 / std::max(tempo, slowestTempo);
    return std::clamp(spec->unit == "ms" ? seconds * 1000 : seconds, spec->min, spec->max);
}

RuntimeNode::RuntimeNode(const Node& n, const BlockSpec& s) : node(&n), spec(&s), settings(s) {}
RuntimeNode::RuntimeNode(RuntimeNode&&) noexcept = default;
RuntimeNode::~RuntimeNode() = default;

// ---- Building

NodeGraph::NodeGraph(const Graph& wholeGraph, const Timeline& sharedTimeline)
    : graph(wholeGraph), timeline(sharedTimeline), nested(false) {
    nodes.reserve(graph.nodes.size());
    for (const auto& node : graph.nodes) buildNode(node);
    connect(graph.edges);
    sortNodes();
}

NodeGraph::NodeGraph(const Graph& wholeGraph, const Subgraph& subgraph, const Timeline& sharedTimeline)
    : graph(wholeGraph), timeline(sharedTimeline), nested(true) {
    static const Node input = boundary("sub_in", "busIn");
    static const Node output = boundary("sub_out", "busOut");
    nodes.reserve(subgraph.nodes.size() + 2);
    nodes.emplace_back(input, *findBlock(input.type));
    for (const auto& node : subgraph.nodes) buildNode(node);
    auto& out = nodes.emplace_back(output, *findBlock(output.type));
    out.inputs.emplace_back();
    out.alwaysNeeded = true;
    connect(subgraph.edges);
    sortNodes();
}

void NodeGraph::buildNode(const Node& node) {
    const auto& spec = *findBlock(node.type);
    auto& n = nodes.emplace_back(node, spec);
    if (n.isInput() || n.isOutput()) return buildBus(n);

    for (const auto& setting : spec.settings) buildSetting(n, setting);
    const double count = spec.countSetting.empty() ? 0 : n.settings[spec.countSetting].value();
    size_t outputCount = 0;
    for (const auto& port : spec.ports) {
        if (port.kind != PortKind::audio || port.minCount > count) continue;
        if (port.isInput) n.inputs.emplace_back();
        else ++outputCount;
    }
    n.buffers.resize(outputCount);
    n.outputs.resize(outputCount);
    if (node.bypass) {
        if (const auto* ref = std::get_if<ParamRef>(&*node.bypass)) n.bypassParameter = parameterIndex(graph, ref->id);
        else n.constantBypass = std::get<bool>(std::get<ConstValue>(*node.bypass));
    }
    n.alwaysNeeded = std::any_of(graph.streams.begin(), graph.streams.end(),
                                 [&](const Stream& stream) { return stream.node == node.id; });
    if (spec.findSetting("subgraph")) {
        n.subgraph = std::make_unique<NodeGraph>(graph, *graph.findSubgraph(constString(node, "subgraph")), timeline);
        // A stream inside keeps the whole subgraph running.
        for (const auto& inner : n.subgraph->nodes) n.alwaysNeeded |= inner.alwaysNeeded && !inner.isOutput();
    }
    n.block = createBlock(node.type, n.settings);
}

void NodeGraph::buildBus(RuntimeNode& n) {
    const auto& id = constString(*n.node, "bus");
    const auto& own = *std::find_if(graph.buses.begin(), graph.buses.end(), [&](const Bus& bus) {
        return bus.isInput == n.isInput() && bus.id == id;
    });
    for (const auto* bus = graph.buses.data(); bus != &own; ++bus)
        if (bus->isInput == own.isInput && bus->kind == own.kind) ++n.bus;
    n.isMidiBus = own.kind == PortKind::midi;
    if (!n.isMidiBus) {
        n.outputChannels = own.channels;
        n.isMainBus = own.main;
    }
    if (n.isOutput()) n.inputs.emplace_back();
    n.alwaysNeeded = n.isOutput();
}

void NodeGraph::buildSetting(RuntimeNode& n, const SettingSpec& spec) {
    auto& setting = n.settings[spec.name];
    const auto found = n.node->settings.find(spec.name);
    if (found == n.node->settings.end()) {
        if (spec.defaultValue) setConstant(setting, spec, *spec.defaultValue);
        else if (spec.minCount > 0)  // The count comes first in the catalog, so it is already set.
            setting.points[0] =
                defaultFrequency(*n.spec, spec, static_cast<int>(n.settings[n.spec->countSetting].value()));
    } else if (const auto* constant = std::get_if<ConstValue>(&found->second)) {
        setConstant(setting, spec, *constant);
    } else if (const auto* beats = std::get_if<BeatsRef>(&found->second)) {
        Binding binding{.setting = &setting, .spec = &spec, .quarterNotes = beats->quarterNotes};
        setting.maximum = binding.atTempo(slowestTempo);
        n.bindings.push_back(std::move(binding));
        return;
    } else if (const auto* ref = std::get_if<ParamRef>(&found->second)) {
        Binding binding{.setting = &setting, .spec = &spec, .parameter = parameterIndex(graph, ref->id)};
        const auto& parameter = graph.parameters[binding.parameter];
        if (parameter.unit == "s" && spec.unit == "ms") binding.factor = 1000;
        if (parameter.unit == "ms" && spec.unit == "s") binding.factor = 0.001;
        if (spec.kind == SettingKind::choice)
            for (const auto& option : parameter.options)
                binding.options.push_back(settingNumber(spec, ConstValue{option}));
        else if (parameter.type == ParamType::choice)
            setting.maximum = binding.convert(static_cast<double>(parameter.options.size()) - 1);
        else
            setting.maximum = binding.convert(parameter.max);
        n.bindings.push_back(std::move(binding));
        return;
    } else if (const auto* resource = std::get_if<ResourceRef>(&found->second)) {
        setting.impulse = &timeline.impulses[static_cast<size_t>(graph.findResource(resource->id) - graph.resources.data())];
        return;
    }
    setting.maximum = setting.points[0];
}

void NodeGraph::connect(const std::vector<Edge>& edges) {
    std::unordered_map<std::string, size_t> byId;
    for (size_t i = 0; i < nodes.size(); ++i) byId.emplace(nodes[i].node->id, i);
    // The place of a port among the audio ports of its direction. None for MIDI ports.
    const auto findPort = [&](const PortRef& ref, bool isInput) -> std::optional<size_t> {
        size_t index = 0;
        for (const auto& port : nodes[byId.at(ref.node)].spec->ports) {
            if (port.isInput != isInput || port.kind != PortKind::audio) continue;
            if (port.name == ref.port) return index;
            ++index;
        }
        return {};
    };
    for (const auto& edge : edges) {
        const auto from = findPort(edge.from, false);
        const auto to = findPort(edge.to, true);
        auto& target = nodes[byId.at(edge.to.node)];
        if (from && to) target.inputs[*to].sources.push_back({byId.at(edge.from.node), *from, {}});
        else target.midiSources.push_back(byId.at(edge.from.node));
    }
    for (auto& n : nodes)
        if (n.isMidiBus) n.midi.reserve(maxMidiEvents * std::max<size_t>(n.midiSources.size(), 1));
}

// Puts every node after its sources, otherwise keeping the order of the file.
void NodeGraph::sortNodes() {
    std::vector<size_t> order;
    std::vector<size_t> newIndex(nodes.size(), nodes.size());
    while (order.size() < nodes.size()) {
        for (size_t i = 0; i < nodes.size(); ++i) {
            if (newIndex[i] != nodes.size()) continue;
            const auto& inputs = nodes[i].inputs;
            const auto isPlaced = [&](size_t node) { return newIndex[node] != nodes.size(); };
            const bool ready = std::all_of(inputs.begin(), inputs.end(), [&](const InputPort& port) {
                return std::all_of(port.sources.begin(), port.sources.end(),
                                   [&](const Source& s) { return isPlaced(s.node); });
            }) && std::all_of(nodes[i].midiSources.begin(), nodes[i].midiSources.end(), isPlaced);
            if (!ready) continue;
            newIndex[i] = order.size();
            order.push_back(i);
        }
    }
    std::vector<RuntimeNode> sorted;
    sorted.reserve(nodes.size());
    for (const size_t i : order) {
        auto& n = sorted.emplace_back(std::move(nodes[i]));
        for (auto& port : n.inputs)
            for (auto& source : port.sources) source.node = newIndex[source.node];
        for (auto& source : n.midiSources) source = newIndex[source];
    }
    nodes = std::move(sorted);
}

// ---- Activation

void NodeGraph::prepare(double rate, int frames, int channelCount, int delayOfLoop) {
    sampleRate = rate;
    maxFrames = frames;
    channels = channelCount;
    loopDelay = delayOfLoop;
    factor = static_cast<int>(std::lround(rate / timeline.sampleRate));
    chunkStart = phase = 0;
    fresh = true;
    zeros.assign(static_cast<size_t>(frames), 0.0f);
    if (nested) result.prepare(channels, frames);

    latency = -loopDelay;
    for (auto& n : nodes) prepareNode(n);
    for (auto& n : nodes) {
        if (n.isOutput()) n.inputLatency = latency;
        for (auto& port : n.inputs)
            for (auto& source : port.sources) {
                const auto& from = nodes[source.node];
                source.delay.prepare(n.inputLatency - from.outputLatency, from.outputChannels, frames);
            }
    }
}

void NodeGraph::prepareNode(RuntimeNode& n) {
    // Nodes without a source are silent, so they may count as early.
    n.inputLatency = n.isInput() ? 0 : -loopDelay;
    n.early = !n.isInput();
    for (auto& port : n.inputs) {
        port.channels = 1;
        port.used = false;
        for (const auto& source : port.sources) {
            const auto& from = nodes[source.node];
            port.channels = std::max(port.channels, from.outputChannels);
            n.inputLatency = std::max(n.inputLatency, from.outputLatency);
            n.early = n.early && from.early;
        }
        port.sum.prepare(port.channels, maxFrames);
    }
    n.views.assign(n.inputs.size(), silence(1));
    n.needed = n.running = false;
    n.quietInput = n.quietOutput = 0;
    n.outputLatency = n.inputLatency;
    if (!n.block) {
        if (nested) n.outputChannels = channels;
        else if (n.isInput()) n.buffers[0].prepare(n.outputChannels, maxFrames);
        silenceOutputs(n);
        if (n.isOutput()) latency = std::max(latency, n.inputLatency);
        return;
    }

    n.outputChannels = n.inputs[0].channels;
    if (n.node->type == "mix" || n.node->type == "select")
        for (const auto& port : n.inputs) n.outputChannels = std::max(n.outputChannels, port.channels);
    if (n.spec->channels == ChannelRule::stereo) n.outputChannels = 2;
    n.outputViews.clear();
    for (auto& buffer : n.buffers) {
        buffer.prepare(n.outputChannels, maxFrames);
        n.outputViews.push_back(buffer.output());
    }
    silenceOutputs(n);

    const bool shortened = !n.early && shortenDelay(n);
    for (auto& binding : n.bindings) {
        binding.setting->points.assign(static_cast<size_t>(maxFrames / controlInterval + 3), 0.0);
        updateBinding(binding, 0);
    }
    const bool hasSidechain = n.inputs.size() > 1 && !n.inputs[1].sources.empty();
    n.block->prepare({sampleRate, maxFrames, n.inputs[0].channels, n.outputChannels, n.subgraph.get(), hasSidechain});
    const int blockLatency = n.block->latencySamples();
    n.outputLatency += blockLatency;
    if (shortened) {
        n.early = true;
        // A reported delay is already shorter by itself.
        if (n.settings["report"].value() == 0) n.outputLatency -= loopDelay;
    }
    if (n.canBypass()) {
        n.bypass.prepare(sampleRate, blockLatency);
        n.bypass.snap(wantsBypass(n));
        n.bypassDelay.prepare(blockLatency, n.inputs[0].channels, maxFrames);
    }
}

// Takes the delay of the loop off a delay inside it, so that a round trip lasts as long as the
// setting says. Only whole-sample delays qualify: other blocks also pass sound on undelayed, as a
// bypassed one does.
bool NodeGraph::shortenDelay(RuntimeNode& n) {
    if (loopDelay == 0 || n.node->type != "delaySamples" || n.canBypass()) return false;
    auto& setting = n.settings["samples"];
    for (auto& binding : n.bindings) {
        if (binding.setting != &setting) continue;
        binding.shortened = 0;
        if (binding.convert(graph.parameters[binding.parameter].min) < loopDelay) return false;
        binding.shortened = loopDelay;
        return true;
    }
    buildSetting(n, *n.spec->findSetting("samples"));  // An earlier activation may have shortened it.
    if (setting.points[0] < loopDelay) return false;
    setting.points[0] -= loopDelay;
    return true;
}

void NodeGraph::release() {
    // Preparing with no frames would keep small buffers around, so drop the memory for real.
    zeros = {};
    result = {};
    for (auto& n : nodes) {
        for (auto& buffer : n.buffers) buffer = {};
        n.bypassDelay = {};
        for (auto& port : n.inputs) {
            port.sum = {};
            for (auto& source : port.sources) source.delay = {};
        }
        if (n.block) n.block = createBlock(n.node->type, n.settings);
        if (n.subgraph) n.subgraph->release();
    }
    maxFrames = 0;
}

RuntimeNode* NodeGraph::find(std::string_view id) {
    for (auto& n : nodes) {
        if (n.node->id == id) return &n;
        if (!n.subgraph) continue;
        if (auto* inner = n.subgraph->find(id)) return inner;
    }
    return nullptr;
}

// ---- Settings

void NodeGraph::updateSettings(int start, int frames) {
    chunkStart = start;
    phase = (timeline.store.phase() * factor + start) % controlInterval;
    for (auto& n : nodes)
        for (auto& binding : n.bindings) updateBinding(binding, frames);
}

void NodeGraph::updateBinding(Binding& binding, int frames) {
    auto& setting = *binding.setting;
    if (binding.quarterNotes > 0) {
        setting.points[0] = binding.atTempo(timeline.tempo);
        return;
    }
    const auto& store = timeline.store;
    setting.moving = store.isMoving(binding.parameter) && binding.spec->kind == SettingKind::float_;
    if (!setting.moving) {
        setting.points[0] = binding.convert(store.current(binding.parameter));
        return;
    }
    const auto points = store.points(binding.parameter);
    // The store's points are `step` samples of this scope apart. `from` counts from the first one.
    const int step = controlInterval * factor;
    const int from = store.phase() * factor + chunkStart;
    size_t count = 0;
    for (int at = from - from % controlInterval;; at += controlInterval) {
        const auto index = static_cast<size_t>(at / step);
        const int rest = at % step;
        double value = points[index];
        if (rest > 0) value += (points[index + 1] - value) * rest / step;
        setting.points[count++] = binding.convert(value);
        if (at >= from + frames) break;
    }
}

bool NodeGraph::wantsBypass(const RuntimeNode& n) const {
    return n.constantBypass || (n.bypassParameter && timeline.store.current(*n.bypassParameter) != 0);
}

}  // namespace react2ap
