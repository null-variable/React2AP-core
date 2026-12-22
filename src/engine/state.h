// The state file: what hosts keep in their projects, and presets on disk. Projects live for years, so
// every version of the format has to stay readable.
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "engine/checksum.h"
#include "engine/graph.h"

namespace react2ap {

// A file the user picked, byte for byte.
struct ResourceFile {
    explicit ResourceFile(std::vector<std::byte> content) : bytes(std::move(content)), hash(sha256(bytes)) {}
    // For content whose hash is known already.
    ResourceFile(std::vector<std::byte> content, const Sha256& known) : bytes(std::move(content)), hash(known) {}

    std::vector<std::byte> bytes;
    Sha256 hash;
};

enum class ResourceSource { default_, embedded, path, none };

struct ResourceState {
    ResourceSource source = ResourceSource::default_;
    std::string name;  // Embedded and path only: the file name to show.
    std::shared_ptr<const ResourceFile> file;  // Embedded only. Null when a loaded state lacks the data.
    std::string path;   // Path only, like the next two.
    uint64_t size = 0;
    Sha256 hash{};
};

struct PluginState {
    std::vector<double> parameters;        // In the order of Graph::parameters.
    std::vector<ResourceState> resources;  // In the order of Graph::resources.
    std::string ui;  // JSON text that belongs to the plugin's screen. Empty when there is none.
};

// The contents of the embedded files with their checksum. Hosts save often and files are large, so this
// is built only when a resource changes.
class EmbeddedFiles {
public:
    EmbeddedFiles() = default;
    explicit EmbeddedFiles(std::span<const ResourceState> resources);

private:
    friend std::optional<std::vector<std::byte>> writeState(const Graph&, const PluginState&, const EmbeddedFiles&);
    struct Entry {
        Sha256 hash;
        uint64_t offset, length;  // The offset counts from the start of `data`.
    };
    std::vector<Entry> entries;
    std::vector<std::byte> data;
    uint32_t checksum = 0;
};

// `files` must be built from state.resources. The same state gives the same bytes. Leaves out the
// screen's part when the text would be too long, and is empty when that does not help.
std::optional<std::vector<std::byte>> writeState(const Graph& graph, const PluginState& state,
                                                 const EmbeddedFiles& files);

// Reads a state of this or an older version of the plugin, and applies the migrations. Empty, with the
// reason in `message`, when the state is damaged, too new, or of another plugin.
std::optional<PluginState> readState(const Graph& graph, std::span<const std::byte> bytes, std::string& message);

}  // namespace react2ap
