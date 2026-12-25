// The symbol hosts look for. Every plugin ships this same binary. What differs is graph.json, which is
// in Contents/Resources of a bundle, or in a Resources folder next to a plugin that is a single file.
#include <algorithm>
#include <array>
#include <exception>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "engine/block_library.h"
#include "engine/json.h"
#include "formats/clap_plugin.h"

// Needs the CLAP headers before it.
#include "clapwrapper/vst3.h"

namespace react2ap {
namespace {

struct LoadedBundle : PluginBundle {
    std::array<const char*, 3> features{};
    array_of_16_bytes vst3Id{};
    clap_plugin_info_as_vst3_t vst3{};
};

std::mutex mutex;
int users = 0;  // Hosts may call init several times.
std::unique_ptr<LoadedBundle> loaded;

std::filesystem::path resourcesOf(const char* pluginPath) {
    const std::string_view text(pluginPath);
    const std::filesystem::path path(std::u8string(text.begin(), text.end()));
    std::error_code error;
    if (std::filesystem::is_directory(path, error)) return path / "Contents" / "Resources";
    // VST3 bundles have a folder for each system in Contents, and clap-wrapper passes the file inside.
    const auto folder = path.parent_path();
    return (folder.parent_path().filename() == "Contents" ? folder.parent_path() : folder) / "Resources";
}

// The bytes in the order of a Windows GUID, which is what clap-wrapper expects.
bool readVst3Id(std::string_view hex, array_of_16_bytes& id) {
    const auto isDigit = [](char c) { return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'F'); };
    if (hex.size() != 32 || !std::all_of(hex.begin(), hex.end(), isDigit)) return false;
    constexpr std::array<size_t, 16> order{3, 2, 1, 0, 5, 4, 7, 6, 8, 9, 10, 11, 12, 13, 14, 15};
    const auto digit = [](char c) { return c <= '9' ? c - '0' : c - 'A' + 10; };
    for (size_t i = 0; i < order.size(); ++i)
        id[i] = static_cast<uint8_t>(digit(hex[order[i] * 2]) * 16 + digit(hex[order[i] * 2 + 1]));
    return true;
}

// As much as a graph.json that fails the checks still tells, so that projects find their plugin.
PluginInfo readInfoOnly(std::string_view json) {
    PluginInfo info;
    std::string message;
    const auto parsed = parseJson(json, message);
    if (!parsed || !parsed->getView().isObject() || !parsed->getView().hasObjectMember("plugin")) return info;
    const auto plugin = parsed->getView()["plugin"];
    const auto text = [&](const char* name) {
        return plugin.isObject() && plugin.hasObjectMember(name) && plugin[name].isString() ? std::string(plugin[name].getString())
                                                                                            : std::string();
    };
    info.id = text("id");
    info.name = text("name");
    info.vendor = text("vendor");
    info.version = text("version");
    if (plugin.isObject() && plugin.hasObjectMember("formats")) {
        const auto formats = plugin["formats"];
        if (formats.isObject() && formats.hasObjectMember("vst3") && formats["vst3"].isObject() &&
            formats["vst3"].hasObjectMember("classId") && formats["vst3"]["classId"].isString())
            info.vst3ClassId = std::string(formats["vst3"]["classId"].getString());
    }
    if (text("kind") == "instrument") info.kind = PluginKind::instrument;
    if (text("kind") == "midi") info.kind = PluginKind::midi;
    return info;
}

std::unique_ptr<LoadedBundle> load(const char* pluginPath) {
    auto bundle = std::make_unique<LoadedBundle>();
    bundle->resources = resourcesOf(pluginPath);
    std::ifstream file(bundle->resources / "graph.json", std::ios::binary);
    const std::string json{std::istreambuf_iterator<char>(file), {}};
    std::vector<GraphError> errors;
    auto library = loadOwnBlocks(bundle->resources, errors);
    ParseResult parsed;
    if (errors.empty()) parsed = parseGraph(json, std::move(library));
    else parsed.errors = std::move(errors);
    if (parsed.graph) {
        bundle->info = parsed.graph->plugin;
        bundle->graph = std::move(parsed.graph);
    } else {
        bundle->info = readInfoOnly(json);
        bundle->problem = parsed.errors.front().path + ": " + parsed.errors.front().message;
    }

    const auto& info = bundle->info;
    bundle->features[0] = info.kind == PluginKind::effect       ? CLAP_PLUGIN_FEATURE_AUDIO_EFFECT
                          : info.kind == PluginKind::instrument ? CLAP_PLUGIN_FEATURE_INSTRUMENT
                                                                : CLAP_PLUGIN_FEATURE_NOTE_EFFECT;
    if (bundle->graph)
        for (const auto& bus : bundle->graph->buses)
            if (bus.main && !bus.isInput && bus.kind == PortKind::audio)
                bundle->features[1] = bus.channels == 1 ? CLAP_PLUGIN_FEATURE_MONO : CLAP_PLUGIN_FEATURE_STEREO;
    bundle->descriptor = {CLAP_VERSION, info.id.c_str(), info.name.c_str(), info.vendor.c_str(), "", "", "",
                          info.version.c_str(), "", bundle->features.data()};
    if (readVst3Id(info.vst3ClassId, bundle->vst3Id)) bundle->vst3.componentId = &bundle->vst3Id;
    return bundle;
}

// Without an id there is nothing a host could ask for.
bool hasPlugin() { return loaded && !loaded->info.id.empty() && !loaded->info.name.empty(); }

const clap_plugin_factory_t factory{
    [](const clap_plugin_factory_t*) -> uint32_t { return hasPlugin() ? 1 : 0; },
    [](const clap_plugin_factory_t*, uint32_t index) -> const clap_plugin_descriptor_t* {
        return hasPlugin() && index == 0 ? &loaded->descriptor : nullptr;
    },
    [](const clap_plugin_factory_t*, const clap_host_t* host, const char* id) -> const clap_plugin_t* {
        if (!hasPlugin() || loaded->info.id != id || !clap_version_is_compatible(host->clap_version)) return nullptr;
        try {
            return createClapPlugin(*loaded, host);
        } catch (const std::exception&) {
            return nullptr;
        }
    }};

const clap_plugin_factory_as_vst3_t vst3Factory{
    nullptr, nullptr, nullptr,
    [](const clap_plugin_factory_as_vst3_t*, uint32_t index) -> const clap_plugin_info_as_vst3_t* {
        return hasPlugin() && index == 0 ? &loaded->vst3 : nullptr;
    },
    nullptr};

bool init(const char* pluginPath) {
    const std::lock_guard lock(mutex);
    try {
        if (!loaded) loaded = load(pluginPath);
    } catch (const std::exception&) {
        return false;
    }
    ++users;
    return true;
}

void deinit() {
    const std::lock_guard lock(mutex);
    if (users > 0 && --users == 0) loaded.reset();
}

const void* getFactory(const char* id) {
    const std::string_view name(id);
    if (name == CLAP_PLUGIN_FACTORY_ID) return &factory;
    if (name == CLAP_PLUGIN_FACTORY_INFO_VST3 || name == CLAP_PLUGIN_FACTORY_INFO_VST3_V1) return &vst3Factory;
    return nullptr;
}

}  // namespace
}  // namespace react2ap

extern "C" {
CLAP_EXPORT const clap_plugin_entry_t clap_entry{CLAP_VERSION, react2ap::init, react2ap::deinit, react2ap::getFactory};
}
