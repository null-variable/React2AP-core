// The blocks that a plugin's developer wrote, loaded from a library next to graph.json.
#pragma once

#include <filesystem>
#include <memory>
#include <span>
#include <string_view>
#include <vector>

#include "engine/block.h"
#include "engine/catalog.h"

namespace react2ap {

class BlockLibrary {
public:
    // Null, with the reasons added to `errors`, when the library cannot be used.
    static std::shared_ptr<const BlockLibrary> load(const std::filesystem::path& file, std::vector<GraphError>& errors,
                                                    bool fromCopy = false);

    ~BlockLibrary();
    BlockLibrary(const BlockLibrary&) = delete;
    BlockLibrary& operator=(const BlockLibrary&) = delete;

    std::span<const BlockSpec> blocks() const { return specs; }
    const BlockSpec* find(std::string_view name) const;

private:
    BlockLibrary() = default;

    void* handle = nullptr;
    std::filesystem::path copy;  // Deleted with the library. Empty when it runs from its own file.
    std::vector<BlockSpec> specs;
};

// The library in the folder of graph.json. Null without an error when the plugin has none. With `fromCopy` the file
// can be replaced while the library is in use, and loading it again then gives the new one.
std::shared_ptr<const BlockLibrary> loadOwnBlocks(const std::filesystem::path& folder, std::vector<GraphError>& errors,
                                                  bool fromCopy = false);

// Runs a block of a library, which must outlive it. Silent when the block fails to start.
std::unique_ptr<Block> makeOwnBlock(const BlockSpec& spec, int version, const Settings& settings);

}  // namespace react2ap
