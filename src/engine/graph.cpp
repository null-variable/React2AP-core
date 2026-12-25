#include "engine/graph.h"

#include <algorithm>
#include <cmath>
#include <initializer_list>
#include <regex>
#include <set>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include "engine/block_library.h"
#include "engine/catalog.h"
#include "engine/graph_check.h"
#include "engine/json.h"
#include "engine/semver.h"

namespace react2ap {
namespace {

using choc::value::ValueView;

constexpr size_t maxFileBytes = 4 * 1024 * 1024;
constexpr size_t maxParameters = 2048;

bool matches(const std::string& text, const std::regex& pattern) {
    return text.size() <= 256 && std::regex_match(text, pattern);
}

std::string joinPath(const std::string& path, std::string_view key) {
    return path.empty() ? std::string(key) : path + "." + std::string(key);
}

std::string indexPath(const std::string& path, size_t index) { return path + "[" + std::to_string(index) + "]"; }

class Parser {
public:
    ParseResult parse(std::string_view json, std::shared_ptr<const BlockLibrary> library) {
        graph.library = std::move(library);
        readDocument(json);
        ParseResult result;
        if (errors.empty()) result.graph = std::move(graph);
        result.errors = std::move(errors);
        return result;
    }

private:
    Graph graph;
    std::vector<GraphError> errors;
    std::unordered_map<std::string, const Parameter*> parametersById;
    std::unordered_set<std::string> nodeIds;
    size_t nodeCount = 0;

    void fail(const char* code, std::string path, std::string message) {
        errors.push_back({code, std::move(path), std::move(message)});
    }

    // ---- Field access. Each reader reports a wrong type and returns an empty value.

    // Checks that v is an object with every required field and nothing unknown.
    bool checkFields(const ValueView& v, const std::string& path, std::initializer_list<std::string_view> required,
                     std::initializer_list<std::string_view> optional = {}) {
        if (!v.isObject()) {
            fail("E_SCHEMA", path, "Expected an object");
            return false;
        }
        bool ok = true;
        for (auto name : required)
            if (!v.hasObjectMember(name)) {
                fail("E_SCHEMA", joinPath(path, name), "Missing field");
                ok = false;
            }
        for (uint32_t i = 0; i < v.size(); ++i) {
            const std::string_view name = v.getObjectMemberAt(i).name;
            if (std::find(required.begin(), required.end(), name) == required.end() &&
                std::find(optional.begin(), optional.end(), name) == optional.end()) {
                fail("E_SCHEMA", joinPath(path, name), "Unknown field");
                ok = false;
            }
        }
        return ok;
    }

    std::string readString(const ValueView& v, const std::string& path) {
        if (!v.isString()) {
            fail("E_SCHEMA", path, "Expected a string");
            return {};
        }
        std::string text(v.getString());
        if (text.empty()) fail("E_SCHEMA", path, "Must not be empty");
        return text;
    }

    // An empty result stands for null.
    std::string readStringOrNull(const ValueView& v, const std::string& path) {
        return v.isVoid() ? std::string() : readString(v, path);
    }

    std::string readIdentifier(const ValueView& v, const std::string& path) {
        auto text = readString(v, path);
        if (text.empty() || isIdentifier(text)) return text;
        fail("E_SCHEMA", path, "Not a valid id: " + text);
        return {};
    }

    bool readBool(const ValueView& v, const std::string& path) {
        if (v.isBool()) return v.getBool();
        fail("E_SCHEMA", path, "Expected true or false");
        return false;
    }

    static std::optional<double> toNumber(const ValueView& v) {
        if (v.isInt()) return static_cast<double>(v.get<int64_t>());
        if (v.isFloat() && std::isfinite(v.get<double>())) return v.get<double>();
        return {};
    }

    std::optional<double> readNumber(const ValueView& v, const std::string& path) {
        const auto n = toNumber(v);
        if (!n) fail("E_SCHEMA", path, "Expected a finite number");
        return n;
    }

    std::optional<int> readInt(const ValueView& v, const std::string& path) {
        const auto n = toNumber(v);
        if (n && *n == std::floor(*n) && std::abs(*n) <= 2147483647.0) return static_cast<int>(*n);
        fail("E_SCHEMA", path, "Expected an integer");
        return {};
    }

    std::optional<std::array<double, 2>> readPair(const ValueView& v, const std::string& path) {
        if (v.isArray() && v.size() == 2) {
            const auto a = toNumber(v[uint32_t{0}]), b = toNumber(v[uint32_t{1}]);
            if (a && b) return std::array{*a, *b};
        }
        fail("E_SCHEMA", path, "Expected two numbers");
        return {};
    }

    template <typename Enum>
    Enum readEnum(const ValueView& v, const std::string& path,
                  std::initializer_list<std::pair<std::string_view, Enum>> names) {
        if (v.isString())
            for (const auto& [name, value] : names)
                if (v.getString() == name) return value;
        fail("E_SCHEMA", path, "Not one of the allowed values");
        return names.begin()->second;
    }

    template <typename Visit>
    void forEachItem(const ValueView& v, const std::string& path, Visit visit) {
        if (!v.isArray()) return fail("E_SCHEMA", path, "Expected an array");
        for (uint32_t i = 0; i < v.size(); ++i) visit(v[i], indexPath(path, i));
    }

    template <typename Visit>
    void forEachMember(const ValueView& v, const std::string& path, Visit visit) {
        if (!v.isObject()) return fail("E_SCHEMA", path, "Expected an object");
        for (uint32_t i = 0; i < v.size(); ++i) {
            const auto member = v.getObjectMemberAt(i);
            visit(std::string(member.name), member.value, joinPath(path, member.name));
        }
    }

    // ---- Document

    void readDocument(std::string_view json) {
        if (json.size() > maxFileBytes) return fail("E_SCHEMA", "", "The file is larger than 4 MB");
        std::string message;
        const auto root = parseJson(json, message);
        if (!root) return fail("E_SCHEMA", "", message);
        readRoot(root->getView());
    }

    void readRoot(const ValueView& root) {
        if (!root.isObject()) return fail("E_SCHEMA", "", "Expected an object");
        if (!root.hasObjectMember("irVersion") || !isReadableVersion(root["irVersion"]))
            return fail("E_VERSION", "irVersion", "This engine reads graph format " + std::to_string(graphMajor) + "." +
                                                      std::to_string(graphMinor));
        if (!checkFields(root, "", {"irVersion", "plugin", "buses", "parameters", "graph"},
                         {"subgraphs", "streams", "migrations"}))
            return;

        readPlugin(root["plugin"], "plugin");
        readBuses(root["buses"], "buses");
        checkAuType();
        readParameters(root["parameters"], "parameters");

        const auto top = root["graph"];
        if (!checkFields(top, "graph", {"nodes", "edges", "resources"})) return;
        readResources(top["resources"], "graph.resources");
        readNodes(top["nodes"], "graph.nodes", graph.nodes, false);
        readEdges(top["edges"], "graph.edges", graph.edges);
        if (root.hasObjectMember("subgraphs")) readSubgraphs(root["subgraphs"], "subgraphs");
        if (root.hasObjectMember("streams")) readStreams(root["streams"], "streams");
        if (root.hasObjectMember("migrations")) readMigrations(root["migrations"], "migrations");

        // These look nodes and settings up freely, so they only run on a sound graph.
        if (errors.empty()) checkConnections(graph, errors);
    }

    static bool isReadableVersion(const ValueView& v) {
        static const std::regex pattern(R"((0|[1-9]\d{0,3})\.(0|[1-9]\d{0,3}))");
        std::smatch match;
        if (!v.isString()) return false;
        const std::string text(v.getString());
        return text.size() <= 9 && std::regex_match(text, match, pattern) &&
               std::stoi(match[1]) == graphMajor && std::stoi(match[2]) <= graphMinor;
    }

    void readPlugin(const ValueView& v, const std::string& path) {
        if (!checkFields(v, path, {"id", "name", "vendor", "version", "kind", "sdkVersion", "formats", "ui"})) return;
        auto& p = graph.plugin;
        p.id = readString(v["id"], path + ".id");
        static const std::regex idPattern(R"([a-z0-9]+(\.[a-z0-9-]+)+)");
        if (!p.id.empty() && !matches(p.id, idPattern))
            fail("E_SCHEMA", path + ".id", "Expected a reverse domain name such as com.vendor.plugin");
        p.name = readString(v["name"], path + ".name");
        p.vendor = readString(v["vendor"], path + ".vendor");
        p.version = readString(v["version"], path + ".version");
        if (!p.version.empty() && !isSemver(p.version)) {
            fail("E_SCHEMA", path + ".version", "Expected a semver version");
            p.version.clear();
        }
        p.sdkVersion = readString(v["sdkVersion"], path + ".sdkVersion");
        p.kind = readEnum<PluginKind>(v["kind"], path + ".kind",
                                      {{"effect", PluginKind::effect},
                                       {"instrument", PluginKind::instrument},
                                       {"midi", PluginKind::midi}});
        readFormats(v["formats"], path + ".formats");
        if (!v["ui"].isVoid()) readUi(v["ui"], path + ".ui");
    }

    void readFormats(const ValueView& v, const std::string& path) {
        if (!checkFields(v, path, {"clap", "vst3", "au"})) return;
        auto& p = graph.plugin;
        if (checkFields(v["clap"], path + ".clap", {"id"}) && readString(v["clap"]["id"], path + ".clap.id") != p.id)
            fail("E_SCHEMA", path + ".clap.id", "Must equal plugin.id");

        if (checkFields(v["vst3"], path + ".vst3", {"classId"})) {
            p.vst3ClassId = readString(v["vst3"]["classId"], path + ".vst3.classId");
            static const std::regex pattern("[0-9A-F]{32}");
            if (!matches(p.vst3ClassId, pattern))
                fail("E_SCHEMA", path + ".vst3.classId", "Expected 32 uppercase hex digits");
        }

        const auto au = v["au"];
        if (!checkFields(au, path + ".au", {"type", "subtype", "manufacturer"})) return;
        p.auType = readString(au["type"], path + ".au.type");
        p.auSubtype = readString(au["subtype"], path + ".au.subtype");
        p.auManufacturer = readString(au["manufacturer"], path + ".au.manufacturer");
        const auto isCode = [](const std::string& code) {
            return code.size() == 4 && std::all_of(code.begin(), code.end(), [](char c) { return c >= ' ' && c <= '~'; });
        };
        if (!isCode(p.auSubtype)) fail("E_AU_CODE", path + ".au.subtype", "Expected 4 ASCII characters");
        if (!isCode(p.auManufacturer) || std::none_of(p.auManufacturer.begin(), p.auManufacturer.end(),
                                                      [](char c) { return c >= 'A' && c <= 'Z'; }))
            fail("E_AU_CODE", path + ".au.manufacturer", "Expected 4 ASCII characters with an uppercase letter");
    }

    // Hosts send MIDI to an effect only when its type is aumf.
    void checkAuType() {
        const auto& p = graph.plugin;
        if (p.auType.empty()) return;  // Reported already.
        const bool takesMidi = std::any_of(graph.buses.begin(), graph.buses.end(),
                                           [](const Bus& bus) { return bus.isInput && bus.kind == PortKind::midi; });
        const std::string expected = p.kind == PluginKind::instrument ? "aumu"
                                     : p.kind == PluginKind::midi     ? "aumi"
                                     : takesMidi                      ? "aumf"
                                                                      : "aufx";
        if (p.auType != expected) fail("E_SCHEMA", "plugin.formats.au.type", "Expected " + expected);
    }

    void readUi(const ValueView& v, const std::string& path) {
        if (!checkFields(v, path, {"width", "height", "resizable", "aspectRatio"})) return;
        UiInfo ui;
        ui.width = readInt(v["width"], path + ".width").value_or(1);
        ui.height = readInt(v["height"], path + ".height").value_or(1);
        if (ui.width <= 0 || ui.height <= 0) fail("E_SCHEMA", path, "The size must be positive");
        ui.resizable = readBool(v["resizable"], path + ".resizable");
        if (!v["aspectRatio"].isVoid()) {
            ui.aspectRatio = readPair(v["aspectRatio"], path + ".aspectRatio");
            if (ui.aspectRatio && ((*ui.aspectRatio)[0] <= 0 || (*ui.aspectRatio)[1] <= 0))
                fail("E_SCHEMA", path + ".aspectRatio", "Both numbers must be positive");
        }
        graph.plugin.ui = ui;
    }

    void readBuses(const ValueView& v, const std::string& path) {
        forEachItem(v, path, [&](const ValueView& item, const std::string& at) {
            if (!checkFields(item, at, {"id", "direction", "kind", "main"}, {"channels"})) return;
            Bus bus;
            bus.id = readIdentifier(item["id"], at + ".id");
            bus.isInput = readEnum<bool>(item["direction"], at + ".direction", {{"in", true}, {"out", false}});
            bus.kind = readEnum<PortKind>(item["kind"], at + ".kind",
                                          {{"audio", PortKind::audio}, {"midi", PortKind::midi}});
            bus.main = readBool(item["main"], at + ".main");
            const bool hasChannels = item.hasObjectMember("channels");
            if (bus.kind == PortKind::audio) {
                if (hasChannels) bus.channels = readInt(item["channels"], at + ".channels").value_or(0);
                if (bus.channels != 1 && bus.channels != 2) fail("E_SCHEMA", at + ".channels", "Expected 1 or 2");
            } else if (hasChannels) {
                fail("E_SCHEMA", at + ".channels", "Only audio buses have channels");
            }
            if (graph.findBus(bus.id, bus.isInput)) fail("E_DUPLICATE_ID", at + ".id", "Duplicate bus id: " + bus.id);
            graph.buses.push_back(std::move(bus));
        });

        const auto count = [&](bool isInput, PortKind kind, bool mainOnly = false) {
            return std::count_if(graph.buses.begin(), graph.buses.end(), [&](const Bus& b) {
                return b.isInput == isInput && b.kind == kind && (b.main || !mainOnly);
            });
        };
        const auto require = [&](bool ok, const char* message) {
            if (!ok) fail("E_BUS", path, message);
        };
        for (bool isInput : {true, false})
            require(count(isInput, PortKind::audio) == 0 || count(isInput, PortKind::audio, true) == 1,
                    isInput ? "Expected exactly one main audio input" : "Expected exactly one main audio output");
        switch (graph.plugin.kind) {
            case PluginKind::effect:
                require(count(true, PortKind::audio) > 0, "An effect needs an audio input");
                require(count(false, PortKind::audio) > 0, "An effect needs an audio output");
                break;
            case PluginKind::instrument:
                require(count(true, PortKind::midi) > 0, "An instrument needs a MIDI input");
                require(count(false, PortKind::audio) > 0, "An instrument needs an audio output");
                break;
            case PluginKind::midi:
                require(count(true, PortKind::midi) == 1, "A MIDI plugin needs one MIDI input");
                require(count(false, PortKind::midi) == 1, "A MIDI plugin needs one MIDI output");
                break;
        }
    }

    // ---- Parameters

    void readParameters(const ValueView& v, const std::string& path) {
        if (v.isArray() && v.size() > maxParameters) return fail("E_SCHEMA", path, "More than 2048 parameters");
        std::unordered_set<uint32_t> hostIds;
        std::unordered_set<std::string> ids;
        bool hasBypass = false;
        forEachItem(v, path, [&](const ValueView& item, const std::string& at) {
            auto p = readParameter(item, at);
            if (!p) return;
            if (!ids.insert(p->id).second) fail("E_DUPLICATE_ID", at + ".id", "Duplicate parameter id: " + p->id);
            if (!hostIds.insert(p->hostId).second) fail("E_HOST_ID", at + ".hostId", "Duplicate hostId");
            if (p->isBypass && std::exchange(hasBypass, true))
                fail("E_SCHEMA", at + ".flags", "Only one parameter can be the bypass");
            graph.parameters.push_back(std::move(*p));
        });
        for (const auto& p : graph.parameters) parametersById.emplace(p.id, &p);
    }

    bool checkParameterFields(const ValueView& v, const std::string& path, ParamType type) {
        switch (type) {
            case ParamType::float_:
                return checkFields(v, path, {"id", "hostId", "type", "name", "group", "automatable", "flags",
                                             "default", "unit", "min", "max", "scale", "step", "smoothingMs"});
            case ParamType::int_:
                return checkFields(v, path, {"id", "hostId", "type", "name", "group", "automatable", "flags",
                                             "default", "unit", "min", "max"});
            case ParamType::bool_:
                return checkFields(v, path,
                                   {"id", "hostId", "type", "name", "group", "automatable", "flags", "default"});
            case ParamType::choice:
                return checkFields(v, path, {"id", "hostId", "type", "name", "group", "automatable", "flags",
                                             "default", "options"});
        }
        return false;
    }

    std::optional<Parameter> readParameter(const ValueView& v, const std::string& path) {
        if (!v.isObject() || !v.hasObjectMember("type")) {
            fail("E_SCHEMA", path, "Expected an object with a type");
            return {};
        }
        Parameter p;
        p.type = readEnum<ParamType>(v["type"], path + ".type",
                                     {{"float", ParamType::float_},
                                      {"int", ParamType::int_},
                                      {"bool", ParamType::bool_},
                                      {"choice", ParamType::choice}});
        if (!checkParameterFields(v, path, p.type)) return {};

        p.id = readIdentifier(v["id"], path + ".id");
        p.name = readString(v["name"], path + ".name");
        p.group = readStringOrNull(v["group"], path + ".group");
        p.automatable = readBool(v["automatable"], path + ".automatable");
        const auto hostId = toNumber(v["hostId"]);
        if (hostId && *hostId >= 0 && *hostId <= 2147483647.0 && *hostId == std::floor(*hostId))
            p.hostId = static_cast<uint32_t>(*hostId);
        else
            fail("E_HOST_ID", path + ".hostId", "Expected an integer from 0 to 2147483647");

        forEachItem(v["flags"], path + ".flags", [&](const ValueView& flag, const std::string& at) {
            (readEnum<bool>(flag, at, {{"bypass", true}, {"latency", false}}) ? p.isBypass : p.changesLatency) = true;
        });
        if (p.isBypass && p.type != ParamType::bool_) fail("E_SCHEMA", path + ".flags", "The bypass must be a bool");

        if (p.type == ParamType::bool_) p.defaultValue = readBool(v["default"], path + ".default") ? 1 : 0;
        else if (p.type == ParamType::choice) readChoiceParameter(v, path, p);
        else readNumberParameter(v, path, p);
        return p;
    }

    void readChoiceParameter(const ValueView& v, const std::string& path, Parameter& p) {
        forEachItem(v["options"], path + ".options", [&](const ValueView& option, const std::string& at) {
            auto text = readString(option, at);
            if (std::find(p.options.begin(), p.options.end(), text) != p.options.end())
                fail("E_SCHEMA", at, "Duplicate option");
            p.options.push_back(std::move(text));
        });
        if (p.options.empty()) return fail("E_SCHEMA", path + ".options", "Expected at least one option");
        p.max = static_cast<double>(p.options.size() - 1);
        const auto found = std::find(p.options.begin(), p.options.end(), readString(v["default"], path + ".default"));
        if (found == p.options.end()) return fail("E_RANGE", path + ".default", "Not one of the options");
        p.defaultValue = static_cast<double>(found - p.options.begin());
    }

    void readNumberParameter(const ValueView& v, const std::string& path, Parameter& p) {
        p.unit = readStringOrNull(v["unit"], path + ".unit");
        if (!p.unit.empty() && !isUnit(p.unit)) fail("E_SCHEMA", path + ".unit", "Unknown unit: " + p.unit);
        const auto read = [&](const char* name) -> double {
            const auto at = joinPath(path, name);
            if (p.type == ParamType::int_) return readInt(v[name], at).value_or(0);
            return readNumber(v[name], at).value_or(0);
        };
        const auto errorsBefore = errors.size();
        p.min = read("min");
        p.max = read("max");
        p.defaultValue = read("default");
        if (errors.size() != errorsBefore) return;
        if (p.min >= p.max) return fail("E_RANGE", path + ".min", "min must be less than max");
        if (p.defaultValue < p.min || p.defaultValue > p.max)
            fail("E_RANGE", path + ".default", "The default is outside min and max");
        if (p.type == ParamType::int_) return;

        if (!v["step"].isVoid()) {
            p.step = readNumber(v["step"], path + ".step").value_or(1);
            if (p.step <= 0) fail("E_SCHEMA", path + ".step", "Expected null or a positive number");
        }
        p.smoothingMs = readNumber(v["smoothingMs"], path + ".smoothingMs").value_or(0);
        if (p.smoothingMs < 0) fail("E_SCHEMA", path + ".smoothingMs", "Must not be negative");
        readScale(v["scale"], path + ".scale", p);
    }

    void readScale(const ValueView& v, const std::string& path, Parameter& p) {
        if (!checkFields(v, path, {"kind"}, {"center"})) return;
        p.scale.kind = readEnum<ScaleKind>(
            v["kind"], path + ".kind",
            {{"linear", ScaleKind::linear}, {"log", ScaleKind::log}, {"skew", ScaleKind::skew}});
        const bool isSkew = p.scale.kind == ScaleKind::skew;
        if (v.hasObjectMember("center") != isSkew)
            return fail("E_SCHEMA", path + ".center", "A skew scale, and no other, has a center");
        if (isSkew) {
            const auto center = readNumber(v["center"], path + ".center");
            if (center && (*center <= p.min || *center >= p.max))
                fail("E_RANGE", path + ".center", "The center must be between min and max");
            p.scale.center = center.value_or(0);
        }
        if (p.scale.kind == ScaleKind::log && p.min <= 0) fail("E_RANGE", path, "A log scale needs min above 0");
    }

    // ---- Graph contents

    void readResources(const ValueView& v, const std::string& path) {
        forEachItem(v, path, [&](const ValueView& item, const std::string& at) {
            if (!checkFields(item, at, {"id", "kind", "default", "userSelectable"})) return;
            Resource r;
            r.id = readIdentifier(item["id"], at + ".id");
            r.kind = readEnum<ResourceKind>(item["kind"], at + ".kind",
                                            {{"impulse", ResourceKind::impulse},
                                             {"sample", ResourceKind::sample},
                                             {"wavetable", ResourceKind::wavetable}});
            if (!item["default"].isVoid()) {
                r.defaultPath = readString(item["default"], at + ".default");
                if (!isInsideBundle(*r.defaultPath))
                    fail("E_SCHEMA", at + ".default", "Expected a relative path inside the bundle");
            }
            r.userSelectable = readBool(item["userSelectable"], at + ".userSelectable");
            if (graph.findResource(r.id)) fail("E_DUPLICATE_ID", at + ".id", "Duplicate resource id: " + r.id);
            graph.resources.push_back(std::move(r));
        });
    }

    static bool isInsideBundle(const std::string& path) {
        return !path.empty() && path.front() != '/' && path.find_first_of("\\:") == std::string::npos &&
               ("/" + path + "/").find("/../") == std::string::npos;
    }

    void readSubgraphs(const ValueView& v, const std::string& path) {
        forEachItem(v, path, [&](const ValueView& item, const std::string& at) {
            if (!checkFields(item, at, {"id", "nodes", "edges"})) return;
            Subgraph s;
            s.id = readIdentifier(item["id"], at + ".id");
            readNodes(item["nodes"], at + ".nodes", s.nodes, true);
            readEdges(item["edges"], at + ".edges", s.edges);
            if (graph.findSubgraph(s.id)) fail("E_DUPLICATE_ID", at + ".id", "Duplicate subgraph id: " + s.id);
            graph.subgraphs.push_back(std::move(s));
        });
    }

    void readEdges(const ValueView& v, const std::string& path, std::vector<Edge>& edges) {
        forEachItem(v, path, [&](const ValueView& item, const std::string& at) {
            if (!checkFields(item, at, {"from", "to"})) return;
            edges.push_back({readPortRef(item["from"], at + ".from"), readPortRef(item["to"], at + ".to")});
        });
    }

    PortRef readPortRef(const ValueView& v, const std::string& path) {
        const auto text = readString(v, path);
        const auto colon = text.find(':');
        if (colon != std::string::npos) {
            PortRef ref{text.substr(0, colon), text.substr(colon + 1)};
            if (isIdentifier(ref.node) && isIdentifier(ref.port)) return ref;
        }
        fail("E_SCHEMA", path, "Expected \"node:port\"");
        return {};
    }

    void readNodes(const ValueView& v, const std::string& path, std::vector<Node>& nodes, bool inSubgraph) {
        if (v.isArray() && (nodeCount += v.size()) > maxGraphNodes) return fail("E_SCHEMA", path, "More than 4096 nodes");
        std::set<std::pair<std::string, std::string>> usedBuses;
        forEachItem(v, path, [&](const ValueView& item, const std::string& at) {
            if (!checkFields(item, at, {"id", "type", "version", "bypass", "settings"})) return;
            Node node;
            node.id = readIdentifier(item["id"], at + ".id");
            if (node.id == "sub_in" || node.id == "sub_out") fail("E_SCHEMA", at + ".id", "Reserved node id");
            // Streams name nodes without a scope, so ids are unique across subgraphs too.
            if (!nodeIds.insert(node.id).second) fail("E_DUPLICATE_ID", at + ".id", "Duplicate node id: " + node.id);
            node.type = readString(item["type"], at + ".type");
            node.version = readInt(item["version"], at + ".version").value_or(0);

            const auto* block = findBlock(node.type);
            if (!block && graph.library) block = graph.library->find(node.type);
            node.block = block;
            if (!block) return fail("E_UNKNOWN_BLOCK", at + ".type", "Unknown block: " + node.type);
            if (std::find(block->versions.begin(), block->versions.end(), node.version) == block->versions.end())
                return fail("E_UNKNOWN_BLOCK", at + ".version", "This engine does not have that block version");

            if (!item["bypass"].isVoid()) {
                SettingSpec bypass;
                bypass.name = "bypass";
                bypass.kind = SettingKind::bool_;
                bypass.accepts = acceptsConst | acceptsParam;
                node.bypass = readSetting(item["bypass"], at + ".bypass", bypass, 0);
            }
            readSettings(item["settings"], at + ".settings", *block, node);
            if (node.type == "busIn" || node.type == "busOut") checkBusNode(node, at, inSubgraph, usedBuses);
            nodes.push_back(std::move(node));
        });
    }

    void checkBusNode(const Node& node, const std::string& path, bool inSubgraph,
                      std::set<std::pair<std::string, std::string>>& usedBuses) {
        if (inSubgraph) return fail("E_BUS", path, "Bus nodes belong in the top-level graph");
        const auto found = node.settings.find("bus");
        if (found == node.settings.end()) return;  // Already reported.
        const auto& id = std::get<std::string>(std::get<ConstValue>(found->second));
        if (!graph.findBus(id, node.type == "busIn")) return fail("E_BUS", path + ".settings.bus", "No such bus: " + id);
        if (!usedBuses.emplace(node.type, id).second) fail("E_BUS", path, "This bus already has a node");
    }

    // ---- Settings

    void readSettings(const ValueView& v, const std::string& path, const BlockSpec& block, Node& node) {
        if (!v.isObject()) return fail("E_SCHEMA", path, "Expected an object");

        // The count decides which numbered settings exist, so it is read first.
        int count = 0;
        if (!block.countSetting.empty()) {
            const auto& spec = *block.findSetting(block.countSetting);
            count = static_cast<int>(std::get<double>(*spec.defaultValue));
            if (v.hasObjectMember(spec.name)) {
                const auto value = readSetting(v[spec.name.c_str()], joinPath(path, spec.name), spec, 0);
                if (!value) return;
                count = static_cast<int>(std::get<double>(std::get<ConstValue>(*value)));
                node.settings.emplace(spec.name, *value);
            }
        }

        forEachMember(v, path, [&](const std::string& name, const ValueView& value, const std::string& at) {
            if (name == block.countSetting) return;
            const auto* spec = block.findSetting(name);
            if (!spec || spec->minCount > count)
                return fail("E_UNKNOWN_SETTING", at, block.name + " has no setting " + name);
            if (auto setting = readSetting(value, at, *spec, count)) node.settings.emplace(name, std::move(*setting));
        });
        for (const auto& spec : block.settings)
            if (spec.isRequired() && !v.hasObjectMember(spec.name))
                fail("E_SCHEMA", joinPath(path, spec.name), "Missing setting");

        // A reported delay is part of the plugin latency, which cannot change while running.
        if (block.name == "delaySamples") {
            const auto report = node.settings.find("report"), samples = node.settings.find("samples");
            if (report != node.settings.end() && std::get<bool>(std::get<ConstValue>(report->second)) &&
                samples != node.settings.end() && !std::holds_alternative<ConstValue>(samples->second))
                fail("E_LATENCY_PARAM", path + ".samples", "A reported delay must be constant");
        }
    }

    // count is the value of the block's count setting, or 0 when it has none.
    std::optional<SettingValue> readSetting(const ValueView& v, const std::string& path, const SettingSpec& spec,
                                            int count) {
        if (!v.isObject()) {
            fail("E_SCHEMA", path, "Expected a setting value object");
            return {};
        }
        const auto accepts = [&](Accepts form) {
            if (spec.accepts & form) return true;
            fail("E_UNKNOWN_SETTING", path, spec.name + " does not accept this kind of value");
            return false;
        };
        if (v.hasObjectMember("const")) {
            if (!checkFields(v, path, {"const"}) || !accepts(acceptsConst)) return {};
            if (auto value = readConst(v["const"], path + ".const", spec, count)) return SettingValue{std::move(*value)};
            return {};
        }
        if (v.hasObjectMember("param")) {
            if (!checkFields(v, path, {"param"}) || !accepts(acceptsParam)) return {};
            auto id = readIdentifier(v["param"], path + ".param");
            if (id.empty() || !checkParameterUse(id, path + ".param", spec, count)) return {};
            return SettingValue{ParamRef{std::move(id)}};
        }
        if (v.hasObjectMember("beats")) {
            if (!checkFields(v, path, {"beats"}) || !accepts(acceptsBeats)) return {};
            if (const auto beats = readBeats(v["beats"], path + ".beats")) return SettingValue{*beats};
            return {};
        }
        if (v.hasObjectMember("resource")) {
            if (!checkFields(v, path, {"resource"}) || !accepts(acceptsResource)) return {};
            return readResourceRef(v["resource"], path + ".resource", spec.resourceKind);
        }
        if (v.hasObjectMember("mod")) {
            if (spec.changesLatency) {
                fail("E_LATENCY_PARAM", path, spec.name + " cannot be modulated");
                return {};
            }
            if (!accepts(acceptsMod)) return {};
            return readModulation(v, path, spec, count);
        }
        fail("E_SCHEMA", path, "Expected const, param, beats, mod or resource");
        return {};
    }

    // Whether the sources exist is checked once all nodes are known.
    std::optional<SettingValue> readModulation(const ValueView& v, const std::string& path, const SettingSpec& spec,
                                               int count) {
        const auto errorsBefore = errors.size();
        ModRef ref;
        const auto readSource = [&](const ValueView& id, const std::string& idPath, const ValueView& amount,
                                    const std::string& amountPath) {
            ref.sources.push_back({readIdentifier(id, idPath), readAmount(amount, amountPath)});
        };
        if (v["mod"].isArray()) {
            if (!checkFields(v, path, {"mod", "base"})) return {};
            if (v["mod"].size() == 0) fail("E_SCHEMA", path + ".mod", "Expected at least one source");
            forEachItem(v["mod"], path + ".mod", [&](const ValueView& item, const std::string& at) {
                if (checkFields(item, at, {"source", "amount"}))
                    readSource(item["source"], at + ".source", item["amount"], at + ".amount");
            });
        } else {
            if (!checkFields(v, path, {"mod", "amount", "base"})) return {};
            readSource(v["mod"], path + ".mod", v["amount"], path + ".amount");
        }

        const auto base = v["base"];
        if (base.isObject() && (base.hasObjectMember("mod") || base.hasObjectMember("resource"))) {
            fail("E_SCHEMA", path + ".base", "Expected const, param or beats");
            return {};
        }
        const auto value = readSetting(base, path + ".base", spec, count);
        if (!value || errors.size() != errorsBefore) return {};
        if (const auto* constant = std::get_if<ConstValue>(&*value)) ref.base = *constant;
        else if (const auto* parameter = std::get_if<ParamRef>(&*value)) ref.base = *parameter;
        else ref.base = std::get<BeatsRef>(*value);
        return SettingValue{std::move(ref)};
    }

    std::variant<double, ParamRef> readAmount(const ValueView& v, const std::string& path) {
        if (!v.isObject()) {
            const double amount = readNumber(v, path).value_or(0);
            if (std::abs(amount) > 1) fail("E_RANGE", path, "The amount must be from -1 to 1");
            return amount;
        }
        if (!checkFields(v, path, {"param"})) return 0.0;
        auto id = readIdentifier(v["param"], path + ".param");
        if (id.empty()) return 0.0;
        const auto found = parametersById.find(id);
        if (found == parametersById.end())
            fail("E_PARAM_REF", path + ".param", "No such parameter: " + id);
        else if (found->second->type != ParamType::float_ || !found->second->unit.empty())
            fail("E_UNIT", path + ".param", "An amount needs a float parameter without a unit");
        return ParamRef{std::move(id)};
    }

    std::optional<SettingValue> readResourceRef(const ValueView& v, const std::string& path, ResourceKind kind) {
        auto id = readIdentifier(v, path);
        if (id.empty()) return {};
        const auto* resource = graph.findResource(id);
        if (!resource) {
            fail("E_PARAM_REF", path, "No such resource: " + id);
            return {};
        }
        if (resource->kind != kind) {
            fail("E_UNIT", path, std::string("Expected a resource of the kind ") + resourceKindNames[static_cast<size_t>(kind)]);
            return {};
        }
        return SettingValue{ResourceRef{std::move(id)}};
    }

    std::optional<ConstValue> readConst(const ValueView& v, const std::string& path, const SettingSpec& spec,
                                        int count) {
        switch (spec.kind) {
            case SettingKind::float_:
            case SettingKind::int_: {
                std::optional<double> n;
                if (spec.kind == SettingKind::float_) n = readNumber(v, path);
                else if (const auto i = readInt(v, path)) n = *i;
                if (!n) return {};
                const double max = spec.acceptsChoiceIndex ? count - 1 : spec.max;
                if (*n >= spec.min && *n <= max) return ConstValue{*n};
                fail("E_RANGE", path, spec.name + " is outside its range");
                return {};
            }
            case SettingKind::bool_:
                if (v.isBool()) return ConstValue{v.getBool()};
                fail("E_SCHEMA", path, "Expected true or false");
                return {};
            case SettingKind::choice: {
                // Number-like options such as an FFT size may be written as numbers.
                const auto text = v.isInt() ? std::to_string(v.get<int64_t>()) : readString(v, path);
                if (text.empty()) return {};
                if (std::find(spec.options.begin(), spec.options.end(), text) != spec.options.end())
                    return ConstValue{text};
                fail("E_RANGE", path, "Not an option of " + spec.name + ": " + text);
                return {};
            }
            case SettingKind::string: {
                auto text = readIdentifier(v, path);
                if (text.empty()) return {};
                return ConstValue{std::move(text)};
            }
            case SettingKind::table: return readTable(v, path, spec);
            case SettingKind::resource: break;  // Never accepts a constant.
        }
        return {};
    }

    std::optional<ConstValue> readTable(const ValueView& v, const std::string& path, const SettingSpec& spec) {
        std::vector<double> table;
        const auto errorsBefore = errors.size();
        forEachItem(v, path, [&](const ValueView& item, const std::string& at) {
            const auto n = readNumber(item, at);
            if (n && (*n < spec.min || *n > spec.max)) fail("E_RANGE", at, "Table entry is outside its range");
            table.push_back(n.value_or(0));
        });
        if (errors.size() != errorsBefore) return {};
        if (table.size() >= size_t{minTableLength} && table.size() <= size_t{maxTableLength})
            return ConstValue{std::move(table)};
        fail("E_RANGE", path, "Expected 2 to 4096 entries");
        return {};
    }

    std::optional<BeatsRef> readBeats(const ValueView& v, const std::string& path) {
        static const std::regex pattern(R"(1/(1|2|4|8|16|32|64)([.t]?))");
        const auto text = readString(v, path);
        std::smatch match;
        if (text.size() > 8 || !std::regex_match(text, match, pattern)) {
            fail("E_SCHEMA", path, "Expected a note length such as 1/8, 1/8. or 1/8t");
            return {};
        }
        const auto suffix = match[2].str();
        const double factor = suffix == "." ? 1.5 : suffix == "t" ? 2.0 / 3.0 : 1.0;
        return BeatsRef{4.0 / std::stoi(match[1]) * factor};
    }

    bool checkParameterUse(const std::string& id, const std::string& path, const SettingSpec& spec, int count) {
        const auto error = [&](const char* code, const std::string& message) {
            fail(code, path, message);
            return false;
        };
        const auto found = parametersById.find(id);
        if (found == parametersById.end()) return error("E_PARAM_REF", "No such parameter: " + id);
        const auto& p = *found->second;
        const bool isNumber = p.type == ParamType::float_ || p.type == ParamType::int_;

        if (spec.changesLatency && (p.automatable || isNumber))
            return error("E_LATENCY_PARAM", spec.name + " changes the latency, so it needs a bool or choice "
                                                        "parameter with automatable false");

        switch (spec.kind) {
            case SettingKind::bool_:
                return p.type == ParamType::bool_ || error("E_UNIT", spec.name + " needs a bool parameter");
            case SettingKind::choice:
                if (p.type != ParamType::choice) return error("E_UNIT", spec.name + " needs a choice parameter");
                for (const auto& option : p.options)
                    if (std::find(spec.options.begin(), spec.options.end(), option) == spec.options.end())
                        return error("E_UNIT", "Not an option of " + spec.name + ": " + option);
                return true;
            case SettingKind::float_:
            case SettingKind::int_: {
                if (spec.acceptsChoiceIndex && p.type == ParamType::choice)
                    return p.options.size() <= static_cast<size_t>(count) ||
                           error("E_RANGE", id + " has more options than there are inputs");
                if (!isNumber) return error("E_UNIT", spec.name + " needs a number parameter");
                const auto isTime = [](const std::string& unit) { return unit == "ms" || unit == "s"; };
                return p.unit == spec.unit || (isTime(p.unit) && isTime(spec.unit)) ||
                       error("E_UNIT", "The unit of " + id + " does not match " + spec.name);
            }
            case SettingKind::string:
            case SettingKind::table:
            case SettingKind::resource: break;  // Never accept a parameter.
        }
        return false;
    }

    // ---- Streams and migrations

    void readStreams(const ValueView& v, const std::string& path) {
        std::unordered_set<std::string> ids;
        forEachItem(v, path, [&](const ValueView& item, const std::string& at) {
            if (!checkFields(item, at, {"id", "node", "kind"}, {"size"})) return;
            Stream s;
            s.id = readIdentifier(item["id"], at + ".id");
            // Frames carry the song position under this name, next to the streams.
            if (s.id == "transport") fail("E_SCHEMA", at + ".id", "Reserved stream id");
            s.node = readIdentifier(item["node"], at + ".node");
            s.kind = readEnum<StreamKind>(item["kind"], at + ".kind",
                                          {{"spectrum", StreamKind::spectrum},
                                           {"meter", StreamKind::meter},
                                           {"waveform", StreamKind::waveform},
                                           {"correlation", StreamKind::correlation},
                                           {"modValue", StreamKind::modValue}});
            if (item.hasObjectMember("size") != (s.kind == StreamKind::spectrum))
                return fail("E_SCHEMA", at + ".size", "A spectrum stream, and no other, has a size");
            if (s.kind == StreamKind::spectrum) s.size = readInt(item["size"], at + ".size").value_or(0);
            if (!ids.insert(s.id).second) fail("E_DUPLICATE_ID", at + ".id", "Duplicate stream id: " + s.id);
            graph.streams.push_back(std::move(s));
        });
    }

    void readMigrations(const ValueView& v, const std::string& path) {
        forEachItem(v, path, [&](const ValueView& item, const std::string& at) {
            if (!checkFields(item, at, {"before"}, {"rename", "map", "remove", "set"})) return;
            if (item.size() != 2) return fail("E_SCHEMA", at, "Expected exactly one of rename, map, remove or set");
            Migration m;
            m.before = readString(item["before"], at + ".before");
            if (!isSemver(m.before)) fail("E_SCHEMA", at + ".before", "Expected a semver version");
            else if (!graph.plugin.version.empty() &&
                     versionNumbers(m.before) > versionNumbers(graph.plugin.version))
                fail("E_MIGRATION", at + ".before", "Later than the plugin version");

            if (item.hasObjectMember("rename")) m.rule = readRename(item["rename"], at + ".rename");
            else if (item.hasObjectMember("map")) m.rule = readMap(item["map"], at + ".map");
            else if (item.hasObjectMember("remove")) m.rule = readRemove(item["remove"], at + ".remove");
            else m.rule = readSet(item["set"], at + ".set");
            graph.migrations.push_back(std::move(m));
        });
    }

    void checkMigrationId(const std::string& id, const std::string& path) {
        if (!isIdentifier(id)) fail("E_SCHEMA", path, "Not a valid id: " + id);
    }

    RenameRule readRename(const ValueView& v, const std::string& path) {
        RenameRule rule;
        forEachMember(v, path, [&](const std::string& id, const ValueView& value, const std::string& at) {
            checkMigrationId(id, at);
            rule.ids.emplace(id, readIdentifier(value, at));
        });
        return rule;
    }

    MapRule readMap(const ValueView& v, const std::string& path) {
        MapRule rule;
        forEachMember(v, path, [&](const std::string& id, const ValueView& value, const std::string& at) {
            checkMigrationId(id, at);
            if (!checkFields(value, at, {"from", "to"})) return;
            const auto from = readPair(value["from"], at + ".from"), to = readPair(value["to"], at + ".to");
            if (!from || !to) return;
            if ((*from)[0] == (*from)[1]) return fail("E_SCHEMA", at + ".from", "The range must not be empty");
            rule.ids.emplace(id, MapRule::Ranges{*from, *to});
        });
        return rule;
    }

    RemoveRule readRemove(const ValueView& v, const std::string& path) {
        RemoveRule rule;
        forEachItem(v, path, [&](const ValueView& item, const std::string& at) {
            rule.ids.push_back(readIdentifier(item, at));
        });
        return rule;
    }

    SetRule readSet(const ValueView& v, const std::string& path) {
        SetRule rule;
        forEachMember(v, path, [&](const std::string& id, const ValueView& value, const std::string& at) {
            checkMigrationId(id, at);
            if (value.isBool()) rule.values.emplace(id, value.getBool());
            else if (value.isString()) rule.values.emplace(id, std::string(value.getString()));
            else if (const auto n = readNumber(value, at)) rule.values.emplace(id, *n);
        });
        return rule;
    }
};

template <typename Item>
const Item* findById(const std::vector<Item>& items, std::string_view id) {
    const auto found = std::find_if(items.begin(), items.end(), [&](const Item& item) { return item.id == id; });
    return found == items.end() ? nullptr : &*found;
}

}  // namespace

bool isIdentifier(const std::string& text) {
    static const std::regex pattern("[a-z][a-zA-Z0-9_]{0,63}");
    return matches(text, pattern);
}

bool isUnit(const std::string& text) {
    static const std::set<std::string> units{"Hz",    "dB",    "ms",      "s",  "%", "semitones",
                                             "cents", "ratio", "samples", "bpm"};
    return units.contains(text);
}

const Parameter* Graph::findParameter(std::string_view id) const { return findById(parameters, id); }
const Resource* Graph::findResource(std::string_view id) const { return findById(resources, id); }
const Subgraph* Graph::findSubgraph(std::string_view id) const { return findById(subgraphs, id); }

const Bus* Graph::findBus(std::string_view id, bool isInput) const {
    for (const auto& bus : buses)
        if (bus.isInput == isInput && bus.id == id) return &bus;
    return nullptr;
}

ParseResult parseGraph(std::string_view json, std::shared_ptr<const BlockLibrary> library) {
    return Parser().parse(json, std::move(library));
}

uint32_t hashHostId(std::string_view id) {
    uint32_t hash = 2166136261u;
    for (const char c : id) hash = (hash ^ static_cast<uint8_t>(c)) * 16777619u;
    return hash & 0x7fffffffu;
}

std::string errorsToJson(const std::vector<GraphError>& errors) {
    std::string list;
    for (const auto& error : errors)
        list += (list.empty() ? "" : ",") + (R"({"code":)" + jsonString(error.code)) + R"(,"path":)" + jsonString(error.path) +
                R"(,"message":)" + jsonString(error.message) + "}";
    return R"({"errors":[)" + list + "]}";
}

}  // namespace react2ap
