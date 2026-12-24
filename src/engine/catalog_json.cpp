// Writes the block catalog as JSON. All strings are plain ASCII names from catalog.cpp, so none need
// escaping.
#include <charconv>

#include "engine/catalog.h"

namespace react2ap {
namespace {

std::string quoted(std::string_view s) { return '"' + std::string(s) + '"'; }

std::string numberText(double value) {
    char buffer[32];
    const auto end = std::to_chars(buffer, buffer + sizeof buffer, value).ptr;
    return {buffer, end};
}

template <typename Range, typename ToText>
std::string joined(const Range& items, ToText toText) {
    std::string out;
    for (const auto& item : items) {
        if (!out.empty()) out += ", ";
        out += toText(item);
    }
    return out;
}

std::string constText(const ConstValue& value) {
    if (const auto* b = std::get_if<bool>(&value)) return *b ? "true" : "false";
    if (const auto* d = std::get_if<double>(&value)) return numberText(*d);
    if (const auto* s = std::get_if<std::string>(&value)) return quoted(*s);
    return "[" + joined(std::get<std::vector<double>>(value), numberText) + "]";
}

const char* kindText(SettingKind kind) {
    switch (kind) {
        case SettingKind::float_: return "float";
        case SettingKind::int_: return "int";
        case SettingKind::bool_: return "bool";
        case SettingKind::choice: return "choice";
        case SettingKind::string: return "string";
        case SettingKind::table: return "table";
        case SettingKind::resource: return "resource";
    }
    return "";
}

std::string acceptsText(uint8_t accepts) {
    std::vector<std::string> names;
    if (accepts & acceptsConst) names.push_back("const");
    if (accepts & acceptsParam) names.push_back("param");
    if (accepts & acceptsBeats) names.push_back("beats");
    if (accepts & acceptsMod) names.push_back("mod");
    if (accepts & acceptsResource) names.push_back("resource");
    return "[" + joined(names, quoted) + "]";
}

std::string settingText(const SettingSpec& s) {
    const bool isNumber = s.kind == SettingKind::float_ || s.kind == SettingKind::int_;
    std::string out = "{ \"kind\": " + quoted(kindText(s.kind));
    if (isNumber) out += ", \"unit\": " + (s.unit.empty() ? std::string("null") : quoted(s.unit));
    if (isNumber || s.kind == SettingKind::table)
        out += ", \"min\": " + numberText(s.min) + ", \"max\": " + numberText(s.max);
    if (s.kind == SettingKind::table)
        out += ", \"minLength\": " + std::to_string(minTableLength) +
               ", \"maxLength\": " + std::to_string(maxTableLength);
    if (s.kind == SettingKind::choice) out += ", \"options\": [" + joined(s.options, quoted) + "]";
    if (s.kind == SettingKind::resource)
        out += ", \"resourceKind\": " + quoted(resourceKindNames[static_cast<size_t>(s.resourceKind)]);
    if (!s.isRequired())
        out += ", \"default\": " + (s.defaultValue ? constText(*s.defaultValue) : std::string("null"));
    if (s.kind == SettingKind::float_)
        out += ", \"scale\": { \"kind\": " + quoted(s.scale.kind == ScaleKind::log ? "log" : "linear") + " }";
    out += ", \"accepts\": " + acceptsText(s.accepts);
    if (s.changesLatency) out += ", \"latency\": true";
    if (s.acceptsChoiceIndex) out += ", \"choiceIndex\": true";
    if (s.minCount > 0) out += ", \"minCount\": " + std::to_string(s.minCount);
    return out + " }";
}

std::string blockText(const BlockSpec& b) {
    constexpr const char* latencyNames[] = {"none", "fixed", "settings"};
    constexpr const char* tailNames[] = {"none", "fixed", "settings", "infinite"};
    constexpr const char* channelNames[] = {"same", "stereo", "none"};

    std::string out = "    " + quoted(b.name) + ": {\n";
    out += "      \"versions\": [" + joined(b.versions, [](int v) { return std::to_string(v); }) + "],\n";
    out += "      \"ports\": { " + joined(b.ports, [](const PortSpec& p) {
        return quoted(p.name) + ": " + quoted(p.kind == PortKind::audio ? "audio" : "midi");
    }) + " },\n";
    if (!b.countSetting.empty()) {
        out += "      \"countSetting\": " + quoted(b.countSetting) + ",\n";
        std::vector<PortSpec> numbered;
        for (const auto& p : b.ports)
            if (p.minCount > 0) numbered.push_back(p);
        if (!numbered.empty())
            out += "      \"portMinCounts\": { " + joined(numbered, [](const PortSpec& p) {
                return quoted(p.name) + ": " + std::to_string(p.minCount);
            }) + " },\n";
    }
    out += "      \"settings\": {\n";
    for (size_t i = 0; i < b.settings.size(); ++i)
        out += "        " + quoted(b.settings[i].name) + ": " + settingText(b.settings[i]) +
               (i + 1 < b.settings.size() ? ",\n" : "\n");
    out += "      },\n";
    out += "      \"latency\": " + quoted(latencyNames[static_cast<int>(b.latency)]) + ",\n";
    out += "      \"tail\": " + quoted(tailNames[static_cast<int>(b.tail)]) + ",\n";
    out += "      \"channels\": " + quoted(channelNames[static_cast<int>(b.channels)]);
    if (b.modSource != ModSource::none)
        out += ",\n      \"modSource\": " + quoted(b.modSource == ModSource::unipolar ? "unipolar" : "bipolar");
    out += "\n";
    return out + "    }";
}

}  // namespace

std::string catalogToJson() {
    std::string out = "{\n  \"catalogVersion\": \"1.0\",\n  \"blocks\": {\n";
    const auto catalog = blockCatalog();
    for (size_t i = 0; i < catalog.size(); ++i)
        out += blockText(catalog[i]) + (i + 1 < catalog.size() ? ",\n" : "\n");
    return out + "  }\n}\n";
}

}  // namespace react2ap
