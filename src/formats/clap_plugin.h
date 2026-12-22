// One plugin instance behind the CLAP interface.
#pragma once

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

// The bundle must outlive the plugin, which deletes itself in destroy().
const clap_plugin_t* createClapPlugin(const PluginBundle& bundle, const clap_host_t* host);

}  // namespace react2ap
