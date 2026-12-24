#include "engine/graph_check.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <unordered_map>
#include <unordered_set>

#include "engine/catalog.h"

namespace react2ap {
namespace {

constexpr int maxSubgraphDepth = 4;

// The feedback loop runs in 32-sample steps. The lowest supported sample rate makes 32 samples last
// longest, so a delay that is long enough there is long enough everywhere.
constexpr double feedbackStepSamples = 32;
constexpr double lowestSampleRate = 44100;

std::string indexPath(const std::string& path, size_t index) { return path + "[" + std::to_string(index) + "]"; }

const ConstValue* findConst(const Node& node, std::string_view name) {
    const auto found = node.settings.find(name);
    return found == node.settings.end() ? nullptr : std::get_if<ConstValue>(&found->second);
}

std::string constString(const Node& node, std::string_view name) {
    const auto* value = findConst(node, name);
    return value ? std::get<std::string>(*value) : std::string();
}

bool usesSubgraph(const Node& node) {
    return node.type == "oversample" || node.type == "feedback" || node.type == "voices";
}

// Whether the block needs the note of a voice.
bool needsVoice(const Node& node) {
    return node.type == "voice" || node.type == "oscillator" || node.type == "wavetable" || node.type == "fm" ||
           node.type == "sampler";
}

// Whether the block changes the MIDI of the whole plugin.
bool isMidiBlock(const Node& node) {
    return node.type != "busIn" && findBlock(node.type)->findPort("midiOut", false);
}

class Checker {
public:
    Checker(const Graph& g, std::vector<GraphError>& e) : graph(g), errors(e) {}

    void run() {
        checkScope(graph.nodes, graph.edges, "graph", false);
        for (size_t i = 0; i < graph.subgraphs.size(); ++i)
            checkScope(graph.subgraphs[i].nodes, graph.subgraphs[i].edges, indexPath("subgraphs", i), true);
        checkNesting();
        checkVoices();
        checkModulation();
        checkFeedback(graph.nodes, "graph");
        for (size_t i = 0; i < graph.subgraphs.size(); ++i)
            checkFeedback(graph.subgraphs[i].nodes, indexPath("subgraphs", i));
        checkStreams();
    }

private:
    const Graph& graph;
    std::vector<GraphError>& errors;

    void fail(const char* code, std::string path, std::string message) {
        errors.push_back({code, std::move(path), std::move(message)});
    }

    // ---- Ports and cycles

    using NodeMap = std::unordered_map<std::string, const Node*>;

    std::optional<PortKind> findPortKind(const NodeMap& nodes, const PortRef& ref, bool isInput, bool inSubgraph) const {
        if (inSubgraph && ref.node == "sub_in" && !isInput) {
            if (ref.port == "out") return PortKind::audio;
            if (ref.port == "midiOut") return PortKind::midi;
            return {};
        }
        if (inSubgraph && ref.node == "sub_out" && isInput) {
            if (ref.port == "in") return PortKind::audio;
            return {};
        }

        const auto found = nodes.find(ref.node);
        if (found == nodes.end()) return {};
        const auto& node = *found->second;
        const auto& block = *findBlock(node.type);
        const auto* port = block.findPort(ref.port, isInput);
        if (!port) return {};

        if (port->minCount > 0) {
            const auto* count = findConst(node, block.countSetting);
            if (!count) count = &*block.findSetting(block.countSetting)->defaultValue;
            if (port->minCount > std::get<double>(*count)) return {};
        }
        // A bus node only has the port that matches its bus.
        if (node.type == "busIn" || node.type == "busOut") {
            const auto* bus = graph.findBus(constString(node, "bus"), node.type == "busIn");
            if (!bus || bus->kind != port->kind) return {};
        }
        return port->kind;
    }

    void checkScope(const std::vector<Node>& nodes, const std::vector<Edge>& edges, const std::string& path,
                    bool inSubgraph) {
        NodeMap byId;
        for (const auto& node : nodes) byId.emplace(node.id, &node);

        for (size_t i = 0; i < edges.size(); ++i) {
            const auto at = indexPath(path + ".edges", i);
            const auto from = findPortKind(byId, edges[i].from, false, inSubgraph);
            const auto to = findPortKind(byId, edges[i].to, true, inSubgraph);
            if (!from) fail("E_PORT", at + ".from", "No such output: " + edges[i].from.node + ":" + edges[i].from.port);
            if (!to) fail("E_PORT", at + ".to", "No such input: " + edges[i].to.node + ":" + edges[i].to.port);
            if (from && to && *from != *to) fail("E_PORT", at, "Audio and MIDI ports cannot be connected");
            // Sources run before the MIDI blocks, so they would never hear them.
            const auto sender = byId.find(edges[i].from.node);
            const auto target = byId.find(edges[i].to.node);
            if (from == PortKind::midi && to == PortKind::midi && sender != byId.end() && target != byId.end() &&
                isMidiBlock(*sender->second) && findBlock(target->second->type)->modSource != ModSource::none)
                fail("E_PORT", at, "Modulation sources only take MIDI from an input");
        }
        if (hasCycle(nodes, edges)) fail("E_CYCLE", path + ".edges", "Loops are only possible with a feedback node");
    }

    // Removes nodes without unprocessed inputs until none are left. A loop never runs out of inputs.
    static bool hasCycle(const std::vector<Node>& nodes, const std::vector<Edge>& edges) {
        std::unordered_map<std::string, int> inputs;
        std::unordered_map<std::string, std::vector<std::string>> targets;
        for (const auto& node : nodes) inputs[node.id] = 0;
        for (const auto& edge : edges) {
            if (!inputs.contains(edge.from.node) || !inputs.contains(edge.to.node)) continue;
            ++inputs[edge.to.node];
            targets[edge.from.node].push_back(edge.to.node);
        }
        std::vector<std::string> ready;
        for (const auto& [id, count] : inputs)
            if (count == 0) ready.push_back(id);
        size_t done = 0;
        while (!ready.empty()) {
            const auto id = std::move(ready.back());
            ready.pop_back();
            ++done;
            for (const auto& target : targets[id])
                if (--inputs[target] == 0) ready.push_back(target);
        }
        return done != nodes.size();
    }

    // ---- Subgraphs

    struct Size {
        int depth = 0;
        size_t nodes = 0;  // With every nested subgraph copied into place.
    };

    void checkNesting() {
        std::unordered_map<std::string, Size> known;
        std::unordered_set<std::string> open;
        bool recursive = false;

        const std::function<Size(const std::vector<Node>&, const std::string&)> measure =
            [&](const std::vector<Node>& nodes, const std::string& path) {
                Size total{0, nodes.size()};
                for (size_t i = 0; i < nodes.size(); ++i) {
                    if (!usesSubgraph(nodes[i])) continue;
                    const auto id = constString(nodes[i], "subgraph");
                    const auto* subgraph = graph.findSubgraph(id);
                    if (!subgraph) {
                        fail("E_PARAM_REF", indexPath(path + ".nodes", i) + ".settings.subgraph",
                             "No such subgraph: " + id);
                        continue;
                    }
                    if (open.contains(id)) {
                        recursive = true;
                        continue;
                    }
                    if (!known.contains(id)) {
                        open.insert(id);
                        const auto index = static_cast<size_t>(subgraph - graph.subgraphs.data());
                        auto size = measure(subgraph->nodes, indexPath("subgraphs", index));
                        ++size.depth;
                        open.erase(id);
                        known.emplace(id, size);
                    }
                    const auto& size = known.at(id);
                    total.depth = std::max(total.depth, size.depth);
                    // Capped so that repeated nesting cannot overflow.
                    total.nodes = std::min(total.nodes + size.nodes, maxGraphNodes + 1);
                }
                return total;
            };

        const auto top = measure(graph.nodes, "graph");
        // Subgraphs that nothing reaches still have to be valid.
        int deepest = top.depth;
        for (size_t i = 0; i < graph.subgraphs.size(); ++i)
            if (!known.contains(graph.subgraphs[i].id)) {
                open.insert(graph.subgraphs[i].id);
                const auto size = measure(graph.subgraphs[i].nodes, indexPath("subgraphs", i));
                open.erase(graph.subgraphs[i].id);
                known.emplace(graph.subgraphs[i].id, Size{size.depth + 1, size.nodes});
                deepest = std::max(deepest, size.depth + 1);
            }

        if (recursive) fail("E_NESTING", "subgraphs", "A subgraph contains itself");
        else if (deepest > maxSubgraphDepth) fail("E_NESTING", "subgraphs", "Subgraphs are nested more than 4 deep");
        if (top.nodes > maxGraphNodes)
            fail("E_SCHEMA", "graph", "More than 4096 nodes once every subgraph is copied into place");
    }

    // ---- Voices

    using Names = std::unordered_set<std::string>;

    // Adds the subgraphs that the nodes run, at any depth. Those of voices nodes only count when asked for.
    void collectSubgraphs(const std::vector<Node>& nodes, bool ofVoices, Names& found) const {
        for (const auto& node : nodes) {
            if (!usesSubgraph(node) || (node.type == "voices") != ofVoices) continue;
            const auto* subgraph = graph.findSubgraph(constString(node, "subgraph"));
            if (subgraph && found.insert(subgraph->id).second) collectSubgraphs(subgraph->nodes, false, found);
        }
    }

    void checkVoices() {
        Names inside, outside;
        collectSubgraphs(graph.nodes, true, inside);
        collectSubgraphs(graph.nodes, false, outside);

        const auto check = [&](const std::vector<Node>& nodes, const std::string& path, bool isTop, bool isOutside,
                               bool isInside) {
            for (size_t i = 0; i < nodes.size(); ++i) {
                const auto at = indexPath(path + ".nodes", i);
                if (isOutside && needsVoice(nodes[i]))
                    fail("E_VOICES", at, nodes[i].type + " only works inside voices");
                if (isInside && isMidiBlock(nodes[i]))
                    fail("E_VOICES", at, nodes[i].type + " cannot be inside voices");
                if (nodes[i].type != "voices") continue;
                if (!isTop) fail("E_VOICES", at, "voices cannot be inside a subgraph");
                else if (graph.plugin.kind != PluginKind::instrument)
                    fail("E_VOICES", at, "Only an instrument can have voices");
                const auto number = [&](const char* name) {
                    const auto* value = findConst(nodes[i], name);
                    return std::get<double>(value ? *value : *findBlock("voices")->findSetting(name)->defaultValue);
                };
                if (number("unison") > number("count"))
                    fail("E_RANGE", at + ".settings.unison", "Must not be larger than count");
            }
        };
        check(graph.nodes, "graph", true, true, false);
        for (size_t i = 0; i < graph.subgraphs.size(); ++i)
            check(graph.subgraphs[i].nodes, indexPath("subgraphs", i), false, outside.contains(graph.subgraphs[i].id),
                  inside.contains(graph.subgraphs[i].id));

        // The screen could not tell the voices apart.
        for (size_t i = 0; i < graph.streams.size(); ++i)
            for (const auto& subgraph : graph.subgraphs)
                if (inside.contains(subgraph.id) &&
                    std::any_of(subgraph.nodes.begin(), subgraph.nodes.end(),
                                [&](const Node& node) { return node.id == graph.streams[i].node; }))
                    fail("E_VOICES", indexPath("streams", i) + ".node", "Nodes inside voices cannot have a stream");
    }

    // ---- Modulation

    // Calls visit(source id, setting name, index of the source) for every reference of a node.
    template <typename Visit>
    static void forEachSource(const Node& node, Visit visit) {
        for (const auto& [name, value] : node.settings)
            if (const auto* ref = std::get_if<ModRef>(&value))
                for (size_t i = 0; i < ref->sources.size(); ++i) visit(ref->sources[i].node, name, i);
    }

    // The sources that a subgraph takes from the graphs around it.
    const Names& outerSources(const std::string& id, std::unordered_map<std::string, Names>& known) const {
        const auto [entry, isNew] = known.try_emplace(id);
        auto& names = entry->second;  // Stays valid while more are added.
        const auto* subgraph = graph.findSubgraph(id);
        if (!isNew || !subgraph) return names;  // A subgraph inside itself is reported elsewhere.
        Names found;
        for (const auto& node : subgraph->nodes) {
            forEachSource(node, [&](const std::string& source, const std::string&, size_t) { found.insert(source); });
            if (usesSubgraph(node)) found.merge(Names(outerSources(constString(node, "subgraph"), known)));
        }
        for (const auto& node : subgraph->nodes) found.erase(node.id);
        names = std::move(found);
        return names;
    }

    void checkModulation() {
        // Every scope, and the scopes that hold a copy of it. The top-level graph comes last.
        const size_t top = graph.subgraphs.size();
        const auto nodesOf = [&](size_t scope) -> const std::vector<Node>& {
            return scope == top ? graph.nodes : graph.subgraphs[scope].nodes;
        };
        std::vector<std::unordered_set<size_t>> users(top + 1);
        std::vector<std::unordered_map<std::string, bool>> isSource(top + 1);
        for (size_t scope = 0; scope <= top; ++scope)
            for (const auto& node : nodesOf(scope)) {
                isSource[scope].emplace(node.id, findBlock(node.type)->modSource != ModSource::none);
                if (!usesSubgraph(node)) continue;
                if (const auto* subgraph = graph.findSubgraph(constString(node, "subgraph")))
                    users[static_cast<size_t>(subgraph - graph.subgraphs.data())].insert(scope);
            }
        // Whether every copy of the scope finds the source in itself or around it.
        const auto isInReach = [&](size_t from, const std::string& id) {
            std::unordered_set<size_t> seen{from};
            std::vector<size_t> open{from};
            while (!open.empty()) {
                const size_t scope = open.back();
                open.pop_back();
                const auto found = isSource[scope].find(id);
                if (found != isSource[scope].end()) {
                    if (!found->second) return false;
                    continue;
                }
                if (users[scope].empty()) return false;
                for (const size_t user : users[scope])
                    if (seen.insert(user).second) open.push_back(user);
            }
            return true;
        };

        std::unordered_map<std::string, Names> known;
        for (size_t scope = 0; scope <= top; ++scope) {
            const auto path = scope == top ? std::string("graph") : indexPath("subgraphs", scope);
            const auto& nodes = nodesOf(scope);
            const auto& edges = scope == top ? graph.edges : graph.subgraphs[scope].edges;
            auto links = edges;
            for (size_t i = 0; i < nodes.size(); ++i) {
                forEachSource(nodes[i], [&](const std::string& id, const std::string& setting, size_t index) {
                    links.push_back({{id, ""}, {nodes[i].id, ""}});
                    if (isInReach(scope, id)) return;
                    const auto& ref = std::get<ModRef>(nodes[i].settings.at(setting));
                    const auto at = indexPath(path + ".nodes", i) + ".settings." + setting + ".mod";
                    fail("E_PARAM_REF", ref.sources.size() > 1 ? indexPath(at, index) + ".source" : at,
                         "No such modulation source in this graph or around it: " + id);
                });
                if (usesSubgraph(nodes[i]))
                    for (const auto& id : outerSources(constString(nodes[i], "subgraph"), known))
                        links.push_back({{id, ""}, {nodes[i].id, ""}});
            }
            if (links.size() > edges.size() && !hasCycle(nodes, edges) && hasCycle(nodes, links))
                fail("E_MOD_CYCLE", path, "A modulation source depends on what it modulates");
        }
    }

    // ---- Feedback

    // The shortest delay the setting can take, in samples at the lowest sample rate.
    double shortestDelay(const Node& node, std::string_view settingName) const {
        const auto& spec = *findBlock(node.type)->findSetting(settingName);
        // Parameters are clamped to the setting's range, as the engine does.
        const auto smallest = [&](const ParamRef& ref) {
            const auto& parameter = *graph.findParameter(ref.id);
            return std::max(parameter.unit == "s" ? parameter.min * 1000 : parameter.min, spec.min);
        };
        double value = std::get<double>(*spec.defaultValue);
        const auto found = node.settings.find(settingName);
        if (found != node.settings.end()) {
            // Even 1/64t lasts longer than one step at any tempo a host offers.
            if (std::holds_alternative<BeatsRef>(found->second)) return feedbackStepSamples;
            if (const auto* constant = std::get_if<ConstValue>(&found->second)) value = std::get<double>(*constant);
            if (const auto* ref = std::get_if<ParamRef>(&found->second)) value = smallest(*ref);
            if (const auto* ref = std::get_if<ModRef>(&found->second)) {
                double base = spec.min;  // For beats, whose length has no lower limit.
                if (const auto* constant = std::get_if<ConstValue>(&ref->base)) base = std::get<double>(*constant);
                if (const auto* parameter = std::get_if<ParamRef>(&ref->base)) base = smallest(*parameter);
                value = fromShare(spec, toShare(spec, base) - largestAmount(graph, *ref));
            }
        }
        return spec.unit == "samples" ? value : value * lowestSampleRate / 1000;
    }

    bool delaysOneStep(const Node& node) const {
        if (node.type == "delay")
            return std::min(shortestDelay(node, "time"), shortestDelay(node, "timeRight")) >= feedbackStepSamples;
        if (node.type == "comb") return shortestDelay(node, "delay") >= feedbackStepSamples;
        if (node.type == "delaySamples") return shortestDelay(node, "samples") >= feedbackStepSamples;
        return false;
    }

    // True when the subgraph has a long enough delay and no path from sub_in to sub_out avoids one.
    bool guaranteesDelay(const Subgraph& subgraph) const {
        std::unordered_set<std::string> delays;
        for (const auto& node : subgraph.nodes)
            if (delaysOneStep(node)) delays.insert(node.id);
        if (delays.empty()) return false;

        std::unordered_map<std::string, std::vector<std::string>> targets;
        for (const auto& edge : subgraph.edges) targets[edge.from.node].push_back(edge.to.node);
        std::unordered_set<std::string> seen{"sub_in"};
        std::vector<std::string> open{"sub_in"};
        while (!open.empty()) {
            const auto id = std::move(open.back());
            open.pop_back();
            if (id == "sub_out") return false;
            for (const auto& target : targets[id])
                if (!delays.contains(target) && seen.insert(target).second) open.push_back(target);
        }
        return true;
    }

    void checkFeedback(const std::vector<Node>& nodes, const std::string& path) {
        for (size_t i = 0; i < nodes.size(); ++i) {
            if (nodes[i].type != "feedback") continue;
            const auto* subgraph = graph.findSubgraph(constString(nodes[i], "subgraph"));
            if (subgraph && !guaranteesDelay(*subgraph))
                fail("E_FEEDBACK_DELAY", indexPath(path + ".nodes", i),
                     "Every path through a feedback subgraph needs a delay of at least 32 samples");
        }
    }

    // ---- Streams

    static bool canProduce(const std::string& type, StreamKind kind) {
        switch (kind) {
            case StreamKind::spectrum: return type == "analyzer";
            case StreamKind::meter:
                return type == "meter" || type == "loudness" || type == "compressor" || type == "limiter" ||
                       type == "gate" || type == "transient" || type == "dynamicEq";
            case StreamKind::waveform: return type == "scope";
            case StreamKind::correlation: return type == "correlation";
            case StreamKind::modValue: return findBlock(type)->modSource != ModSource::none;
        }
        return false;
    }

    const Node* findNode(const std::string& id) const {
        const auto search = [&](const std::vector<Node>& nodes) -> const Node* {
            const auto found = std::find_if(nodes.begin(), nodes.end(), [&](const Node& n) { return n.id == id; });
            return found == nodes.end() ? nullptr : &*found;
        };
        if (const auto* node = search(graph.nodes)) return node;
        for (const auto& subgraph : graph.subgraphs)
            if (const auto* node = search(subgraph.nodes)) return node;
        return nullptr;
    }

    void checkStreams() {
        for (size_t i = 0; i < graph.streams.size(); ++i) {
            const auto& stream = graph.streams[i];
            const auto at = indexPath("streams", i);
            const auto* node = findNode(stream.node);
            if (!node) {
                fail("E_PARAM_REF", at + ".node", "No such node: " + stream.node);
                continue;
            }
            if (!canProduce(node->type, stream.kind)) {
                fail("E_SCHEMA", at + ".kind", node->type + " does not produce this kind of stream");
                continue;
            }
            if (stream.kind != StreamKind::spectrum) continue;
            auto fftSize = constString(*node, "fftSize");
            if (fftSize.empty()) fftSize = std::get<std::string>(*findBlock("analyzer")->findSetting("fftSize")->defaultValue);
            if (std::to_string(stream.size) != fftSize)
                fail("E_SCHEMA", at + ".size", "Must equal the analyzer's fftSize, " + fftSize);
        }
    }
};

}  // namespace

double largestAmount(const Graph& graph, const ModRef& ref) {
    double sum = 0;
    for (const auto& source : ref.sources) {
        if (const auto* amount = std::get_if<double>(&source.amount)) {
            sum += std::abs(*amount);
            continue;
        }
        const auto& parameter = *graph.findParameter(std::get<ParamRef>(source.amount).id);
        sum += std::min(std::max(std::abs(parameter.min), std::abs(parameter.max)), 1.0);
    }
    return sum;
}

void checkConnections(const Graph& graph, std::vector<GraphError>& errors) { Checker(graph, errors).run(); }

}  // namespace react2ap
