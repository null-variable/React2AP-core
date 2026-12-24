// What the app of a plugin keeps from one run to the next.
#pragma once

#include <cstddef>
#include <filesystem>
#include <optional>
#include <span>
#include <vector>

#include "engine/graph.h"
#include "host.h"

namespace react2ap {

struct AppSettings {
    Signal signal = Signal::silence;  // A file is not kept.
    double tempo = 120;
    bool keyboard = false;
    bool operator==(const AppSettings&) const = default;
};

// Empty when the user's home folder is unknown.
std::filesystem::path appDataFolder(const PluginInfo& plugin);

class AppMemory {
public:
    // With an empty path nothing is kept. The folder need not exist.
    explicit AppMemory(std::filesystem::path newFolder) : folder(std::move(newFolder)) {}

    // Those of a new app when there are none or they cannot be read.
    AppSettings settings() const;
    std::optional<std::vector<std::byte>> state() const;
    // False when something cannot be written. The files are then as they were. An empty state is not written.
    bool save(const AppSettings& settings, std::span<const std::byte> state) const;

private:
    std::filesystem::path folder;
};

}  // namespace react2ap
