// In-memory form of graph.json (IR 1.0). Plain data: no audio code, no JSON types.
#pragma once

#include <array>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace react2ap {

struct BlockSpec;
class BlockLibrary;

struct GraphError {
    std::string code;     // "E_SCHEMA", "E_CYCLE", ...
    std::string path;     // Where in the file, e.g. "graph.nodes[2].settings.db"
    std::string message;
};

using ConstValue = std::variant<bool, double, std::string, std::vector<double>>;

struct ParamRef { std::string id; };
struct BeatsRef { double quarterNotes = 0; };
struct ResourceRef { std::string id; };

// Adds the sources, each times its amount, to the base on the setting's 0 to 1 scale.
struct ModRef {
    struct Source {
        std::string node;
        std::variant<double, ParamRef> amount;  // -1 to 1.
    };
    std::vector<Source> sources;
    std::variant<ConstValue, ParamRef, BeatsRef> base;
};

using SettingValue = std::variant<ConstValue, ParamRef, BeatsRef, ResourceRef, ModRef>;

enum class PluginKind { effect, instrument, midi };

struct UiInfo {
    int width = 0;
    int height = 0;
    bool resizable = false;
    std::optional<std::array<double, 2>> aspectRatio;
};

struct PluginInfo {
    std::string id, name, vendor, version, sdkVersion;
    PluginKind kind = PluginKind::effect;
    std::string vst3ClassId;
    std::string auType, auSubtype, auManufacturer;
    std::optional<UiInfo> ui;
};

enum class PortKind { audio, midi };

struct Bus {
    std::string id;
    bool isInput = false;
    PortKind kind = PortKind::audio;
    int channels = 0;  // 0 for MIDI buses.
    bool main = false;
};

enum class ScaleKind { linear, log, skew };

struct Scale {
    ScaleKind kind = ScaleKind::linear;
    double center = 0;  // skew only: the value at normalized 0.5.
};

enum class ParamType { float_, int_, bool_, choice };

// Values are held as real-unit doubles: bool is 0/1 and choice is the option index.
struct Parameter {
    std::string id, name, group, unit;  // Empty group or unit means null.
    uint32_t hostId = 0;
    ParamType type = ParamType::float_;
    double min = 0, max = 1, defaultValue = 0;
    Scale scale;
    double step = 0;  // 0 means continuous.
    double smoothingMs = 0;
    std::vector<std::string> options;
    bool automatable = true;
    bool isBypass = false;
    bool changesLatency = false;
};

struct Node {
    std::string id, type;
    int version = 1;
    const BlockSpec* block = nullptr;  // Of the engine, or of the graph's library.
    std::optional<SettingValue> bypass;
    std::map<std::string, SettingValue, std::less<>> settings;
};

struct PortRef {
    std::string node, port;
};

struct Edge {
    PortRef from, to;
};

enum class ResourceKind { impulse, sample, wavetable };
inline constexpr const char* resourceKindNames[] = {"impulse", "sample", "wavetable"};

struct Resource {
    std::string id;
    ResourceKind kind = ResourceKind::impulse;
    std::optional<std::string> defaultPath;  // Relative to the plugin bundle.
    bool userSelectable = false;
};

// Edges may also name the implicit boundary nodes sub_in (out, midiOut) and sub_out (in), which
// are not listed in nodes.
struct Subgraph {
    std::string id;
    std::vector<Node> nodes;
    std::vector<Edge> edges;
};

enum class StreamKind { spectrum, meter, waveform, correlation, modValue };

struct Stream {
    std::string id, node;
    StreamKind kind = StreamKind::spectrum;
    int size = 0;  // spectrum only: the FFT size.
};

// State migration rules, applied in order to state older than `before`.
struct RenameRule { std::map<std::string, std::string> ids; };  // Old id to new id.
struct MapRule {
    struct Ranges { std::array<double, 2> from, to; };
    std::map<std::string, Ranges> ids;
};
struct RemoveRule { std::vector<std::string> ids; };
struct SetRule { std::map<std::string, ConstValue> values; };

struct Migration {
    std::string before;
    std::variant<RenameRule, MapRule, RemoveRule, SetRule> rule;
};

struct Graph {
    PluginInfo plugin;
    std::vector<Bus> buses;
    std::vector<Parameter> parameters;
    std::vector<Node> nodes;
    std::vector<Edge> edges;
    std::vector<Resource> resources;
    std::vector<Subgraph> subgraphs;
    std::vector<Stream> streams;
    std::vector<Migration> migrations;
    std::shared_ptr<const BlockLibrary> library;  // The plugin's own blocks, if it has any.

    const Parameter* findParameter(std::string_view id) const;
    const Bus* findBus(std::string_view id, bool isInput) const;
    const Resource* findResource(std::string_view id) const;
    const Subgraph* findSubgraph(std::string_view id) const;
};

// The newest graph format this engine reads. It reads all earlier ones with the same major version too.
inline constexpr int graphMajor = 1;
inline constexpr int graphMinor = 0;

struct ParseResult {
    std::optional<Graph> graph;  // Set only when errors is empty.
    std::vector<GraphError> errors;
};

// Reads and fully checks a graph.json document. Never throws on bad input.
ParseResult parseGraph(std::string_view json, std::shared_ptr<const BlockLibrary> library = nullptr);

// {"errors":[{"code":...,"path":...,"message":...}]}, as the programs for the build tool print it.
std::string errorsToJson(const std::vector<GraphError>& errors);

// Whether the text can be the id of a parameter, a node and so on.
bool isIdentifier(const std::string& text);
bool isUnit(const std::string& text);

// FNV-1a 32-bit with the top bit cleared: the initial hostId for a parameter id.
uint32_t hashHostId(std::string_view id);

}  // namespace react2ap
