// Tells when the files in a folder have changed.
#pragma once

#include <filesystem>
#include <string>

namespace react2ap {

class FolderWatch {
public:
    explicit FolderWatch(std::filesystem::path folder);

    // Call it again and again. True once after a change, when nothing has changed since the last call, so
    // not while the files are being written.
    bool hasChanged();

private:
    std::filesystem::path folder;
    std::string told, seen;
};

}  // namespace react2ap
