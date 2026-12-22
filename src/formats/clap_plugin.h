// One plugin instance behind the CLAP interface.
#pragma once

#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>

#include "clap/clap.h"
#include "engine/graph.h"

namespace react2ap {

// What the bundle holds, shared by all instances.
struct PluginBundle {
    std::filesystem::path resources;
    PluginInfo info;
    std::optional<Graph> graph;  // Empty when graph.json cannot be used. The plugin is then silent.
    std::string problem;         // Why there is no graph.
    clap_plugin_descriptor_t descriptor{};
};

// The plugin's own extension for whatever shows the screen. The messages are those of the bridge, as
// UTF-8 text. Everything runs on the main thread.
inline constexpr const char* screenExtension = "react2ap.screen/1";
struct ScreenExtension {
    // Replaces an earlier screen. `send` gets the messages for the new one until close(). False when
    // there is no usable graph.
    bool(CLAP_ABI* open)(const clap_plugin_t* plugin, void* context,
                         void(CLAP_ABI* send)(void* context, const char* text, size_t size));
    void(CLAP_ABI* receive)(const clap_plugin_t* plugin, const char* text, size_t size);
    // Once for each screen frame, `seconds` after the last one.
    void(CLAP_ABI* update)(const clap_plugin_t* plugin, double seconds);
    void(CLAP_ABI* close)(const clap_plugin_t* plugin);
};

// The bundle must outlive the plugin, which deletes itself in destroy().
const clap_plugin_t* createClapPlugin(const PluginBundle& bundle, const clap_host_t* host);

}  // namespace react2ap
