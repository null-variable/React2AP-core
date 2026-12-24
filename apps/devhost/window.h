// The window that a plugin runs in, with the audio devices and the controls around it.
#pragma once

#include <filesystem>

namespace react2ap {

struct WindowOptions {
    std::filesystem::path resources;  // Has graph.json and the files that belong to it.
    // For the users of a finished plugin: the state and the settings stay from one run to the next.
    // Otherwise the plugin is loaded again whenever its files change, and each load prints a line of JSON:
    // {"loaded":"<plugin id>"} or {"errors":[{code,path,message}]}.
    bool isApp = false;
};

// Returns the exit code when the window is closed. On macOS the program ends instead.
int runWindow(const WindowOptions& options);

}  // namespace react2ap
