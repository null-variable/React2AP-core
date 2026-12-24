// Building, activation and settings. Processing is in node_graph_process.cpp.
#include "engine/node_graph.h"

#include <cmath>
#include <string>
#include <unordered_map>
#include <utility>

#include "blocks/registry.h"
#include "engine/graph_check.h"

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

// Calls visit(id) for every source that the node or a node inside it refers to.
template <typename Visit>
void forEachSourceId(RuntimeNode& n, const Visit& visit) {
    for (const auto& binding : n.bindings)
        for (const auto& modulation : binding.modulations) visit(modulation.id);
    if (!n.subgraphs.empty())  // Every copy refers to the same ones.
        for (auto& inner : n.subgraphs[0]->all()) forEachSourceId(inner, visit);
}

}  // namespace

double SourceValues::at(int position, int scopeFactor) const {
    const int ratio = scopeFactor / factor;
    const int step = controlInterval * ratio;
    const int distance = position - start * ratio;
    const auto index = static_cast<size_t>(distance / step);
    const int rest = distance % step;
    if (rest == 0) return points[index];
    return points[index] + (points[index + 1] - points[index]) * rest / step;
}

double Binding::convert(double value) const {
    if (!options.empty()) return options[static_cast<size_t>(value)];
    if (spec->kind == SettingKind::bool_) return value;
    value = std::clamp(value * factor, spec->min, spec->max);
    return (spec->kind == SettingKind::int_ ? std::round(value) : value) - shortened;
}

double Binding::atTempo(double tempo) const {
    const double seconds = quarterNotes * 60 / std::max(tempo, slowestTempo);
    const double value = spec->unit == "Hz" ? 1 / seconds : spec->unit == "ms" ? seconds * 1000 : seconds;
    return std::clamp(value, spec->min, spec->max);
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
    linkSources({});
    findLateNodes();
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
        const auto& subgraph = *graph.findSubgraph(constString(node, "subgraph"));
        const auto copies = node.type == "voices" ? static_cast<size_t>(n.settings["count"].value()) : 1;
        for (size_t i = 0; i < copies; ++i) {
            n.subgraphs.push_back(std::make_unique<NodeGraph>(graph, subgraph, timeline));
            n.runners.push_back(n.subgraphs.back().get());
        }
        // A stream inside keeps the whole subgraph running.
        for (const auto& inner : n.subgraphs[0]->nodes) n.alwaysNeeded |= inner.alwaysNeeded && !inner.isOutput();
    }
    n.block = createBlock(node.type, n.settings);
    if (std::any_of(spec.ports.begin(), spec.ports.end(),
                    [](const PortSpec& port) { return !port.isInput && port.kind == PortKind::midi; }))
        n.midiOutput = std::make_unique<MidiOutput>();
    if (spec.modSource != ModSource::none) {
        n.source = std::make_unique<SourceValues>();
        n.source->used = std::any_of(graph.streams.begin(), graph.streams.end(), [&](const Stream& stream) {
            return stream.node == node.id && stream.kind == StreamKind::modValue;
        });
    }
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
        else if (spec.minCount > 0 && spec.kind == SettingKind::float_)  // The count comes first in the catalog, so it is already set.
            setting.points[0] =
                defaultFrequency(*n.spec, spec, static_cast<int>(n.settings[n.spec->countSetting].value()));
    } else if (const auto* constant = std::get_if<ConstValue>(&found->second)) {
        setConstant(setting, spec, *constant);
    } else if (const auto* beats = std::get_if<BeatsRef>(&found->second)) {
        Binding binding{.setting = &setting, .spec = &spec};
        setting.maximum = bindBeats(binding, *beats);
        setting.quarterNotes = beats->quarterNotes;
        n.bindings.push_back(std::move(binding));
        return;
    } else if (const auto* ref = std::get_if<ParamRef>(&found->second)) {
        Binding binding{.setting = &setting, .spec = &spec};
        setting.maximum = bindParameter(binding, *ref);
        n.bindings.push_back(std::move(binding));
        return;
    } else if (const auto* mod = std::get_if<ModRef>(&found->second)) {
        Binding binding{.setting = &setting, .spec = &spec};
        double largest = 0;
        if (const auto* base = std::get_if<ParamRef>(&mod->base)) largest = bindParameter(binding, *base);
        else if (const auto* length = std::get_if<BeatsRef>(&mod->base)) largest = bindBeats(binding, *length);
        else largest = binding.constant = settingNumber(spec, std::get<ConstValue>(mod->base));
        for (const auto& source : mod->sources) {
            Modulation modulation{.id = source.node};
            if (const auto* amount = std::get_if<double>(&source.amount)) modulation.amount = *amount;
            else modulation.amountParameter = parameterIndex(graph, std::get<ParamRef>(source.amount).id);
            binding.modulations.push_back(modulation);
        }
        setting.maximum = fromShare(spec, toShare(spec, largest) + largestAmount(graph, *mod));
        n.bindings.push_back(std::move(binding));
        return;
    } else if (const auto* resource = std::get_if<ResourceRef>(&found->second)) {
        setting.resource = &timeline.resources[static_cast<size_t>(graph.findResource(resource->id) - graph.resources.data())];
        return;
    }
    setting.maximum = setting.points[0];
}

// Both return the largest value the binding can give.
double NodeGraph::bindParameter(Binding& binding, const ParamRef& ref) const {
    const auto& spec = *binding.spec;
    binding.parameter = parameterIndex(graph, ref.id);
    const auto& parameter = graph.parameters[*binding.parameter];
    if (parameter.unit == "s" && spec.unit == "ms") binding.factor = 1000;
    if (parameter.unit == "ms" && spec.unit == "s") binding.factor = 0.001;
    if (spec.kind == SettingKind::choice) {
        for (const auto& option : parameter.options)
            binding.options.push_back(settingNumber(spec, ConstValue{option}));
        return 0;  // Options have no order.
    }
    return binding.convert(parameter.type == ParamType::choice ? static_cast<double>(parameter.options.size()) - 1
                                                              : parameter.max);
}

double NodeGraph::bindBeats(Binding& binding, const BeatsRef& beats) const {
    binding.quarterNotes = beats.quarterNotes;
    return binding.spec->unit == "Hz" ? binding.spec->max : binding.atTempo(slowestTempo);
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
    for (auto& n : nodes) {
        if (!n.isMidiBus && !n.midiOutput && !n.isGenerator()) continue;
        const size_t capacity = n.midiOutput ? MidiOutput::capacity : maxMidiEvents;
        size_t incoming = 0;
        for (const size_t source : n.midiSources)
            incoming += nodes[source].midiOutput ? MidiOutput::capacity : maxMidiEvents;
        n.midi.reserve(std::max(capacity, incoming));
    }
}

// Puts every node after its sources, those of modulation included, otherwise keeping the order of the file.
void NodeGraph::sortNodes() {
    std::unordered_map<std::string_view, size_t> byId;
    for (size_t i = 0; i < nodes.size(); ++i)
        if (nodes[i].source) byId.emplace(nodes[i].node->id, i);
    std::vector<std::vector<size_t>> modSources(nodes.size());
    for (size_t i = 0; i < nodes.size(); ++i)
        forEachSourceId(nodes[i], [&](std::string_view id) {
            if (const auto found = byId.find(id); found != byId.end()) modSources[i].push_back(found->second);
        });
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
            }) && std::all_of(nodes[i].midiSources.begin(), nodes[i].midiSources.end(), isPlaced) &&
                               std::all_of(modSources[i].begin(), modSources[i].end(), isPlaced);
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

// `reach` holds the sources of the scopes around this one. Node ids are unique across scopes.
void NodeGraph::linkSources(Reach reach) {
    for (auto& n : nodes)
        if (n.source) reach[n.node->id] = n.source.get();
    for (auto& n : nodes) {
        for (auto& binding : n.bindings)
            for (auto& modulation : binding.modulations) {
                auto* source = reach.at(modulation.id);
                source->used = true;
                modulation.source = source;
            }
        for (auto& subgraph : n.subgraphs) subgraph->linkSources(reach);
    }
}

// Runs once it is known which sources are used. A subgraph runs after the sources around it, so only
// sources of the same scope can make a node late.
void NodeGraph::findLateNodes() {
    std::vector<const SourceValues*> lateSources;
    for (auto& n : nodes) {
        n.late = n.isListening() || std::any_of(n.bindings.begin(), n.bindings.end(), [&](const Binding& binding) {
            return std::any_of(binding.modulations.begin(), binding.modulations.end(), [&](const Modulation& m) {
                return std::find(lateSources.begin(), lateSources.end(), m.source) != lateSources.end();
            });
        });
        if (n.late && n.source) lateSources.push_back(n.source.get());
        if (n.isListening()) n.alwaysNeeded = true;
        for (auto& subgraph : n.subgraphs) subgraph->findLateNodes();
    }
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
    if (voice) {
        pitch.points.assign(static_cast<size_t>(frames / controlInterval + 3), 0.0);
        updatePitch(0);
    }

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
    n.needed = n.running = n.started = false;
    n.quietInput = n.quietOutput = 0;
    n.outputLatency = n.inputLatency;
    if (n.midiOutput) n.midiOutput->reset();
    if (n.source && n.inputs.empty()) {
        for (auto& binding : n.bindings) {
            binding.setting->points.assign(static_cast<size_t>(maxFrames / controlInterval + 3), 0.0);
            updateBinding(binding, 0);
        }
        n.block->prepare({.sampleRate = sampleRate, .maxFrames = maxFrames, .voice = voice});
        prepareSource(n);
        return;
    }
    if (!n.block) {
        if (nested) n.outputChannels = channels;
        else if (n.isInput()) n.buffers[0].prepare(n.outputChannels, maxFrames);
        silenceOutputs(n);
        if (n.isOutput()) latency = std::max(latency, n.inputLatency);
        return;
    }

    const int inputChannels = n.inputs.empty() ? 1 : n.inputs[0].channels;
    n.outputChannels = inputChannels;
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
    n.block->prepare({.sampleRate = sampleRate,
                      .maxFrames = maxFrames,
                      .inputChannels = inputChannels,
                      .outputChannels = n.outputChannels,
                      .subgraph = n.runners.empty() ? nullptr : n.runners[0],
                      .hasSidechain = hasSidechain,
                      .voices = n.runners,
                      .voice = voice});
    if (n.source) prepareSource(n);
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
        n.bypassDelay.prepare(blockLatency, inputChannels, maxFrames);
    }
}

void NodeGraph::prepareSource(RuntimeNode& n) {
    auto& source = *n.source;
    source.points.assign(static_cast<size_t>(maxFrames / controlInterval + 3), 0.0);
    source.count = 0;
    source.next = 0;
    source.heard = 0;
    source.listening = false;
    updateSource(n, 0);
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
        if (binding.convert(graph.parameters[*binding.parameter].min) < loopDelay) return false;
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
        for (auto& subgraph : n.subgraphs) subgraph->release();
    }
    voice = nullptr;
    maxFrames = 0;
}

RuntimeNode* NodeGraph::find(std::string_view id) {
    for (auto& n : nodes) {
        if (n.node->id == id) return &n;
        if (n.subgraphs.empty()) continue;
        if (auto* inner = n.subgraphs[0]->find(id)) return inner;
    }
    return nullptr;
}

// ---- Settings

void NodeGraph::updateSettings(int start, int frames) {
    chunkStart = start;
    phase = (timeline.store.phase() * factor + start) % controlInterval;
    if (voice) updatePitch(frames);
    // What late nodes need up to the next grid point is known. The rest follows when they run.
    for (auto& n : nodes) updateNode(n, n.late ? std::min(frames, 1) : frames);
}

void NodeGraph::updatePitch(int frames) {
    const int from = timeline.store.phase() * factor + chunkStart;
    size_t count = 0;
    pitch.moving = false;
    for (int position = from - from % controlInterval;; position += controlInterval) {
        pitch.points[count] = voice->pitchAt(position, factor);
        pitch.moving = pitch.moving || pitch.points[count] != pitch.points[0];
        ++count;
        if (position >= from + frames) break;
    }
}

void NodeGraph::updateNode(RuntimeNode& n, int frames) {
    for (auto& binding : n.bindings) updateBinding(binding, frames);
    if (n.source) updateSource(n, frames);
}

void NodeGraph::updateBinding(Binding& binding, int frames) {
    auto& setting = *binding.setting;
    const auto& store = timeline.store;
    const auto isMoving = [&](const std::optional<size_t>& parameter) { return parameter && store.isMoving(*parameter); };
    setting.moving = binding.spec->kind == SettingKind::float_ &&
                     (isMoving(binding.parameter) ||
                      std::any_of(binding.modulations.begin(), binding.modulations.end(), [&](const Modulation& m) {
                          return m.source->moving || isMoving(m.amountParameter);
                      }));
    const auto valueAt = [&](int position) {
        double value = binding.constant;
        if (binding.quarterNotes > 0) value = binding.atTempo(timeline.tempo);
        // Whole numbers and switches take the value they are heading for.
        if (binding.parameter)
            value = binding.convert(setting.moving ? parameterAt(*binding.parameter, position)
                                                   : store.current(*binding.parameter));
        if (binding.modulations.empty()) return value;
        double share = toShare(*binding.spec, value);
        for (const auto& m : binding.modulations) {
            const double amount =
                m.amountParameter ? std::clamp(parameterAt(*m.amountParameter, position), -1.0, 1.0) : m.amount;
            share += amount * m.source->at(position, factor);
        }
        return fromShare(*binding.spec, share);
    };
    const int from = store.phase() * factor + chunkStart;
    size_t count = 0;
    for (int position = from - from % controlInterval;; position += controlInterval) {
        setting.points[count++] = valueAt(position);
        if (!setting.moving || position >= from + frames) break;
    }
}

// `position` counts samples of this scope from the store's first point.
double NodeGraph::parameterAt(size_t parameter, int position) const {
    const auto& store = timeline.store;
    if (!store.isMoving(parameter)) return store.current(parameter);
    const auto points = store.points(parameter);
    const int step = controlInterval * factor;
    const auto index = static_cast<size_t>(position / step);
    const int rest = position % step;
    if (rest == 0) return points[index];
    return points[index] + (points[index + 1] - points[index]) * rest / step;
}

// Computes each grid point once, whatever the chunks are, so that the buffer size has no influence.
void NodeGraph::updateSource(RuntimeNode& n, int frames) {
    auto& source = *n.source;
    if (!source.used) return;
    if (n.isListening()) frames = std::min(frames, 1);  // listen() gives the points further on.
    const int from = timeline.store.phase() * factor + chunkStart;
    const int offset = from % controlInterval;
    const int64_t first = (timeline.position * factor + chunkStart) / controlInterval;
    const auto wanted = static_cast<size_t>((offset + frames + controlInterval - 1) / controlInterval + 1);

    // The last points of the chunk before are the first ones of this one.
    const auto end = source.first + static_cast<int64_t>(source.count);
    if (first >= source.first && first < end) {
        const auto passed = static_cast<size_t>(first - source.first);
        source.count -= passed;
        if (passed > 0) std::copy_n(source.points.begin() + static_cast<std::ptrdiff_t>(passed), source.count, source.points.begin());
    } else {
        source.count = 0;
    }
    source.first = first;
    source.start = from - offset;
    source.factor = factor;

    const bool bypassed = wantsBypass(n);
    for (; source.count < wanted; ++source.count) {
        const auto index = static_cast<int>(source.count);
        const int64_t number = first + index;
        ModPoint point{.index = index,
                       .steps = source.next == 0 ? 0 : number + 1 - source.next,
                       .interval = controlInterval / sampleRate};
        if (timeline.beat)
            point.beat = *timeline.beat + timeline.beatsPerSample / factor * (chunkStart - offset + index * controlInterval);
        if (voice) point.pitch = voice->pitchAt(source.start + index * controlInterval, factor);
        // In the smallest buffers this point is computed right at the one before it, so later events
        // have to wait in all of them. A voice starts with its note, whatever the buffers are.
        const bool startsVoice = voice && source.next == 0;
        sendMidi(n, startsVoice ? timeline.position + chunkStart + 1 : (number - 1) * controlInterval + 1);
        const double value = n.block->modValue(point);
        source.points[source.count] = bypassed ? 0 : value;
        source.next = number + 1;
    }
    sendMidi(n, timeline.position + chunkStart + frames);
    source.moving = !n.block->holdsStill();
    for (size_t i = 1; i < wanted; ++i) source.moving = source.moving || source.points[i] != source.points[0];
    source.latest.store(static_cast<float>(source.points[wanted - 1]), std::memory_order_relaxed);
}

// Hands over the events before `end`, a position in samples of the host. Only the top-level graph and
// the outermost scope of a voice have MIDI, and both run at the host's rate.
void NodeGraph::sendMidi(RuntimeNode& n, int64_t end) const {
    auto& heard = n.source->heard;
    if (n.midiSources.empty() || end <= heard) return;
    const std::span<const MidiEvent> events = voice ? voice->midi : timeline.midi;
    const int64_t origin = voice ? timeline.position : timeline.bufferStart;
    const auto isBefore = [&](const MidiEvent& event, int64_t position) { return origin + event.time < position; };
    auto event = std::lower_bound(events.begin(), events.end(), heard, isBefore);
    for (; event != events.end() && isBefore(*event, end); ++event) {
        const bool isMeant = voice || std::any_of(n.midiSources.begin(), n.midiSources.end(), [&](size_t source) {
            return nodes[source].isMidiBus && nodes[source].bus == event->bus;
        });
        if (isMeant) n.block->receive(*event);
    }
    heard = end;
}

bool NodeGraph::wantsBypass(const RuntimeNode& n) const {
    return n.constantBypass || (n.bypassParameter && timeline.store.current(*n.bypassParameter) != 0);
}

}  // namespace react2ap
