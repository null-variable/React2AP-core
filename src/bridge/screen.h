// The rules for showing a plugin's screen that do not depend on the system: which files the page may
// read, which links leave it, and which sizes it takes.
#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

#include "engine/graph.h"

namespace react2ap {

struct ScreenFile {
    std::string content;
    std::string mimeType;
};

// `urlPath` is the decoded path of an address, such as "/assets/index.js"; "/" is index.html. Empty for
// anything that is not a file inside `folder`, also when a link in the folder leads out of it.
std::optional<ScreenFile> readScreenFile(const std::filesystem::path& folder, std::string_view urlPath);

// The origin of an `http` address of this computer, such as "http://127.0.0.1:5173". Empty for any other.
std::optional<std::string> localOrigin(std::string_view uri);

// The address in dev.json, which `react2ap dev` puts in a bundle to show the screen from its server.
// Empty without the file, and when the address is not one of this computer.
std::optional<std::string> readDevServer(const std::filesystem::path& resources);

// Whether the system's browser or mail program may open the address.
bool isExternalLink(std::string_view uri);

struct ScreenSize {
    uint32_t width = 0;
    uint32_t height = 0;
    bool operator==(const ScreenSize&) const = default;
};

// The largest usable size inside `wanted`. Fitting the result again does not change it.
ScreenSize fitScreen(const UiInfo& ui, ScreenSize wanted);

}  // namespace react2ap
