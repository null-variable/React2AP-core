// The symbol hosts look for. Every plugin ships this same binary. What differs is graph.json, which is
// in Contents/Resources of a bundle, or in a Resources folder next to a plugin that is a single file.
#include <array>
#include <exception>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>

#include "engine/json.h"
#include "formats/clap_plugin.h"

namespace react2ap {
namespace {

struct LoadedBundle : PluginBundle {
    std::array<const char*, 3> features{};
};

std::mutex mutex;
int users = 0;  // Hosts may call init several times.
std::unique_ptr<LoadedBundle> loaded;

std::filesystem::path resourcesOf(const char* pluginPath) {
    const std::string_view text(pluginPath);
    const std::filesystem::path path(std::u8string(text.begin(), text.end()));
    std::error_code error;
    return std::filesystem::is_directory(path, error) ? path / "Contents" / "Resources" : path.parent_path() / "Resources";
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
    if (text("kind") == "instrument") info.kind = PluginKind::instrument;
    if (text("kind") == "midi") info.kind = PluginKind::midi;
    return info;
}

std::unique_ptr<LoadedBundle> load(const char* pluginPath) {
    auto bundle = std::make_unique<LoadedBundle>();
    bundle->resources = resourcesOf(pluginPath);
    std::ifstream file(bundle->resources / "graph.json", std::ios::binary);
    const std::string json{std::istreambuf_iterator<char>(file), {}};
    auto parsed = parseGraph(json);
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
    return std::string_view(id) == CLAP_PLUGIN_FACTORY_ID ? &factory : nullptr;
}

}  // namespace
}  // namespace react2ap

extern "C" {
CLAP_EXPORT const clap_plugin_entry_t clap_entry{CLAP_VERSION, react2ap::init, react2ap::deinit, react2ap::getFactory};
}
