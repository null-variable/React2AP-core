#include "engine/state.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <map>
#include <string_view>
#include <utility>

#include "engine/json.h"
#include "engine/parameters.h"
#include "engine/semver.h"

namespace react2ap {
namespace {

using choc::value::ValueView;

constexpr std::string_view magic = "R2AP";
constexpr uint32_t stateVersion = 1;
constexpr size_t headerBytes = 32, entryBytes = 48;
constexpr size_t maxJsonBytes = 4 * 1024 * 1024;

constexpr uint64_t aligned(uint64_t position) { return (position + 7) / 8 * 8; }

void putNumber(std::vector<std::byte>& out, uint64_t value, int size) {
    for (int i = 0; i < size; ++i) out.push_back(static_cast<std::byte>(value >> (8 * i)));
}

uint64_t getNumber(std::span<const std::byte> bytes, size_t position, size_t size) {
    uint64_t value = 0;
    for (size_t i = 0; i < size; ++i) value |= std::to_integer<uint64_t>(bytes[position + i]) << (8 * i);
    return value;
}

// ---- Writing

// Not named quoted: for a std::string, that would find std::quoted.
std::string jsonString(std::string_view text) { return choc::json::getEscapedQuotedString(text); }

template <typename Number>
std::string shortest(Number value) {
    char buffer[32];
    return {buffer, std::to_chars(buffer, buffer + sizeof buffer, value).ptr};
}

std::string parameterText(const Parameter& parameter, double value) {
    switch (parameter.type) {
        case ParamType::bool_: return value != 0 ? "true" : "false";
        case ParamType::choice: return jsonString(parameter.options[static_cast<size_t>(value)]);
        case ParamType::int_: return shortest(static_cast<int64_t>(value));
        case ParamType::float_: break;
    }
    return shortest(static_cast<float>(value));
}

constexpr const char* kindNames[] = {"impulse", "sample", "wavetable"};

std::string resourceText(const Resource& resource, const ResourceState& state) {
    auto text = R"({"kind":")" + std::string(kindNames[static_cast<size_t>(resource.kind)]) + R"(","source":)";
    switch (state.source) {
        case ResourceSource::default_: return text + R"("default"})";
        case ResourceSource::none: return text + R"("none"})";
        case ResourceSource::embedded:
            return text + R"("embedded","name":)" + jsonString(state.name) + R"(,"sha256":")" +
                   toHex(state.file ? state.file->hash : state.hash) + "\"}";
        case ResourceSource::path: break;
    }
    return text + R"("path","name":)" + jsonString(state.name) + R"(,"path":)" + jsonString(state.path) + R"(,"size":)" +
           shortest(state.size) + R"(,"sha256":")" + toHex(state.hash) + "\"}";
}

std::string bodyText(const Graph& graph, const PluginState& state, bool withUi) {
    auto text = R"({"plugin":{"id":)" + jsonString(graph.plugin.id) + R"(,"version":)" + jsonString(graph.plugin.version) +
                R"(},"engine":")" REACT2AP_VERSION R"(","parameters":{)";
    for (size_t i = 0; i < graph.parameters.size(); ++i)
        text += (i ? "," : "") + jsonString(graph.parameters[i].id) + ":" + parameterText(graph.parameters[i], state.parameters[i]);
    text += R"(},"resources":{)";
    for (size_t i = 0; i < graph.resources.size(); ++i)
        text += (i ? "," : "") + jsonString(graph.resources[i].id) + ":" + resourceText(graph.resources[i], state.resources[i]);
    text += "}";
    if (withUi && !state.ui.empty()) text += R"(,"ui":)" + state.ui;
    return text + "}";
}

// ---- Reading

using Values = std::map<std::string, ConstValue>;

std::string textOf(const ValueView& object, const char* name) {
    if (!object.isObject() || !object.hasObjectMember(name) || !object[name].isString()) return {};
    return std::string(object[name].getString());
}

std::optional<double> numberOf(const ValueView& v) {
    if (v.isInt()) return static_cast<double>(v.get<int64_t>());
    if (v.isFloat() && std::isfinite(v.get<double>())) return v.get<double>();
    return {};
}

template <typename Use>
void forEachMember(const ValueView& root, const char* name, Use&& use) {
    if (!root.hasObjectMember(name) || !root[name].isObject()) return;
    const auto object = root[name];
    for (uint32_t i = 0; i < object.size(); ++i) {
        const auto member = object.getObjectMemberAt(i);
        use(std::string(member.name), member.value);
    }
}

void apply(const RenameRule& rule, Values& values) {
    Values renamed;  // Taken out first, so that two ids can trade places.
    for (const auto& [from, to] : rule.ids)
        if (const auto found = values.find(from); found != values.end()) {
            renamed.insert_or_assign(to, std::move(found->second));
            values.erase(found);
        }
    for (auto& [id, value] : renamed) values.insert_or_assign(id, std::move(value));
}

void apply(const MapRule& rule, Values& values) {
    for (const auto& [id, ranges] : rule.ids) {
        const auto found = values.find(id);
        if (found == values.end() || !std::holds_alternative<double>(found->second)) continue;
        const auto [a, b] = ranges.from;
        const auto [c, d] = ranges.to;
        const double mapped = c + (std::get<double>(found->second) - a) / (b - a) * (d - c);
        found->second = std::clamp(mapped, std::min(c, d), std::max(c, d));
    }
}

void apply(const RemoveRule& rule, Values& values) {
    for (const auto& id : rule.ids) values.erase(id);
}

void apply(const SetRule& rule, Values& values) {
    for (const auto& [id, value] : rule.values) values.emplace(id, value);
}

double valueFor(const Parameter& parameter, const Values& values) {
    const auto found = values.find(parameter.id);
    if (found == values.end()) return parameter.defaultValue;
    if (parameter.type == ParamType::bool_) {
        const auto* on = std::get_if<bool>(&found->second);
        return on ? (*on ? 1 : 0) : parameter.defaultValue;
    }
    if (parameter.type == ParamType::choice) {
        const auto* text = std::get_if<std::string>(&found->second);
        const auto option = text ? std::find(parameter.options.begin(), parameter.options.end(), *text) : parameter.options.end();
        return option == parameter.options.end() ? parameter.defaultValue
                                                 : static_cast<double>(option - parameter.options.begin());
    }
    const auto* number = std::get_if<double>(&found->second);
    return number ? constrainValue(parameter, *number) : parameter.defaultValue;
}

std::optional<Sha256> hashFrom(const std::string& text) {
    Sha256 hash{};
    if (text.size() != hash.size() * 2) return {};
    for (size_t i = 0; i < hash.size(); ++i) {
        const auto* start = text.data() + 2 * i;
        if (std::from_chars(start, start + 2, hash[i], 16).ptr != start + 2) return {};
    }
    return hash;
}

using Files = std::map<Sha256, std::shared_ptr<const ResourceFile>>;

// The default when the entry makes no sense or belongs to another kind of resource.
ResourceState readResource(const Resource& resource, const ValueView& v, const Files& files) {
    const auto source = textOf(v, "source");
    ResourceState state;
    if (textOf(v, "kind") != kindNames[static_cast<size_t>(resource.kind)]) return state;
    if (source == "none") state.source = ResourceSource::none;
    if (source != "embedded" && source != "path") return state;

    const auto hash = hashFrom(textOf(v, "sha256"));
    if (!hash) return state;
    state.name = textOf(v, "name");
    state.hash = *hash;
    if (source == "embedded") {
        state.source = ResourceSource::embedded;
        if (const auto found = files.find(*hash); found != files.end()) state.file = found->second;
        return state;
    }
    state.source = ResourceSource::path;
    state.path = textOf(v, "path");
    if (v.hasObjectMember("size")) state.size = static_cast<uint64_t>(std::clamp(numberOf(v["size"]).value_or(0), 0.0, 1e15));
    return state;
}

}  // namespace

EmbeddedFiles::EmbeddedFiles(std::span<const ResourceState> resources) {
    for (const auto& resource : resources) {
        if (resource.source != ResourceSource::embedded || !resource.file) continue;
        const auto& file = *resource.file;
        if (std::any_of(entries.begin(), entries.end(), [&](const Entry& e) { return e.hash == file.hash; })) continue;
        data.resize(aligned(data.size()));
        entries.push_back({file.hash, data.size(), file.bytes.size()});
        data.insert(data.end(), file.bytes.begin(), file.bytes.end());
    }
    checksum = crc32(data);
}

std::optional<std::vector<std::byte>> writeState(const Graph& graph, const PluginState& state,
                                                 const EmbeddedFiles& files) {
    auto text = bodyText(graph, state, true);
    if (text.size() > maxJsonBytes) text = bodyText(graph, state, false);
    if (text.size() > maxJsonBytes) return {};

    // Without embedded files the state ends with the text.
    const uint64_t table = aligned(headerBytes + text.size());
    const uint64_t dataStart = table + files.entries.size() * entryBytes;
    const uint64_t total = files.entries.empty() ? headerBytes + text.size() : dataStart + files.data.size();

    std::vector<std::byte> body;
    body.reserve(total - headerBytes);
    const auto textBytes = std::as_bytes(std::span(text));
    body.assign(textBytes.begin(), textBytes.end());
    if (!files.entries.empty()) body.resize(table - headerBytes);
    for (const auto& entry : files.entries) {
        const auto hash = std::as_bytes(std::span(entry.hash));
        body.insert(body.end(), hash.begin(), hash.end());
        putNumber(body, dataStart + entry.offset, 8);
        putNumber(body, entry.length, 8);
    }
    const auto checksum = joinCrc32(crc32(body), files.checksum, files.data.size());

    std::vector<std::byte> out;
    out.reserve(total);
    for (const char c : magic) out.push_back(static_cast<std::byte>(c));
    putNumber(out, stateVersion, 2);
    putNumber(out, 0, 2);
    putNumber(out, text.size(), 4);
    putNumber(out, files.entries.size(), 4);
    putNumber(out, total, 8);
    putNumber(out, checksum, 4);
    putNumber(out, 0, 4);
    out.insert(out.end(), body.begin(), body.end());
    out.insert(out.end(), files.data.begin(), files.data.end());
    return out;
}

std::optional<PluginState> readState(const Graph& graph, std::span<const std::byte> bytes, std::string& message) {
    const auto fail = [&](std::string reason) {
        message = std::move(reason);
        return std::nullopt;
    };
    if (bytes.size() < headerBytes ||
        !std::equal(magic.begin(), magic.end(), bytes.begin(), [](char c, std::byte b) { return static_cast<std::byte>(c) == b; }))
        return fail("Not a plugin state");
    if (getNumber(bytes, 4, 2) > stateVersion) return fail("The state was saved by a newer engine");
    if (getNumber(bytes, 4, 2) == 0) return fail("The state is damaged");
    const uint64_t jsonLength = getNumber(bytes, 8, 4), count = getNumber(bytes, 12, 4);
    if (getNumber(bytes, 16, 8) != bytes.size() || getNumber(bytes, 24, 4) != crc32(bytes.subspan(headerBytes)))
        return fail("The state is damaged");
    const uint64_t table = aligned(headerBytes + jsonLength), dataStart = table + count * entryBytes;
    if (jsonLength > maxJsonBytes || headerBytes + jsonLength > bytes.size() || (count > 0 && dataStart > bytes.size()))
        return fail("The state is damaged");

    const std::string_view text(reinterpret_cast<const char*>(bytes.data()) + headerBytes, jsonLength);
    const auto parsed = parseJson(text, message);
    if (!parsed) return {};
    const auto root = parsed->getView();
    if (!root.isObject() || !root.hasObjectMember("plugin")) return fail("The state names no plugin");
    if (textOf(root["plugin"], "id") != graph.plugin.id) return fail("The state belongs to another plugin");
    const auto version = textOf(root["plugin"], "version");
    if (!isSemver(version)) return fail("The state has no valid plugin version");

    Files files;
    for (uint64_t i = 0; i < count; ++i) {
        const auto entry = bytes.subspan(table + i * entryBytes, entryBytes);
        const uint64_t offset = getNumber(entry, 32, 8), length = getNumber(entry, 40, 8);
        if (offset < dataStart || offset > bytes.size() || length > bytes.size() - offset)
            return fail("The state is damaged");
        Sha256 hash;
        for (size_t b = 0; b < hash.size(); ++b) hash[b] = std::to_integer<uint8_t>(entry[b]);
        const auto content = bytes.subspan(offset, length);
        files.emplace(hash, std::make_shared<ResourceFile>(std::vector<std::byte>(content.begin(), content.end()), hash));
    }

    Values values;
    forEachMember(root, "parameters", [&](const std::string& id, const ValueView& v) {
        if (v.isBool()) values.emplace(id, v.getBool());
        else if (v.isString()) values.emplace(id, std::string(v.getString()));
        else if (const auto number = numberOf(v)) values.emplace(id, *number);
    });
    for (const auto& migration : graph.migrations)
        if (versionNumbers(version) < versionNumbers(migration.before))
            std::visit([&](const auto& rule) { apply(rule, values); }, migration.rule);

    PluginState state;
    for (const auto& parameter : graph.parameters) state.parameters.push_back(valueFor(parameter, values));
    state.resources.resize(graph.resources.size());
    forEachMember(root, "resources", [&](const std::string& id, const ValueView& v) {
        if (const auto* resource = graph.findResource(id))
            state.resources[static_cast<size_t>(resource - graph.resources.data())] = readResource(*resource, v, files);
    });
    if (root.hasObjectMember("ui")) state.ui = choc::json::toString(root["ui"]);
    return state;
}

}  // namespace react2ap
