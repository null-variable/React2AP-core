// The system's dialog for choosing a file. Everything runs on the main thread.
#pragma once

#include <memory>
#include <string>
#include <vector>

#include "bridge/bridge.h"

namespace react2ap {

// Shows only files with these extensions. `done` is called as FileDialog describes.
std::unique_ptr<FileDialog> openFileDialog(const std::vector<std::string>& extensions, FileDialog::Done done);

}  // namespace react2ap
