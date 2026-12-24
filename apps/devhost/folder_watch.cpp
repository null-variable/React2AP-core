#include "folder_watch.h"

#include <cstdint>
#include <map>
#include <system_error>
#include <utility>

#include "platform/files.h"

namespace react2ap {
namespace {

namespace fs = std::filesystem;

// Differs after any file in the folder has changed.
std::string fingerprint(const fs::path& folder) {
    std::map<std::string, std::string> files;
    std::error_code error;
    for (fs::recursive_directory_iterator it(folder, error), end; !error && it != end; it.increment(error)) {
        std::error_code gone;
        if (!it->is_regular_file(gone)) continue;
        const auto written = static_cast<int64_t>(it->last_write_time(gone).time_since_epoch().count());
        files[toUtf8(it->path())] = std::to_string(written) + "/" + std::to_string(it->file_size(gone));
    }
    std::string result;
    for (const auto& [name, state] : files) result += name + "\n" + state + "\n";
    return result;
}

}  // namespace

FolderWatch::FolderWatch(fs::path newFolder) : folder(std::move(newFolder)), told(fingerprint(folder)), seen(told) {}

bool FolderWatch::hasChanged() {
    auto files = fingerprint(folder);
    const bool isSettled = files == seen;
    seen = std::move(files);
    if (!isSettled || seen == told) return false;
    told = seen;
    return true;
}

}  // namespace react2ap
