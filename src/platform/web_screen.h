// The system's web view, showing the screen files of a plugin. Everything runs on the main thread.
#pragma once

#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>

#include "bridge/screen.h"

namespace react2ap {

struct WebScreenCallbacks {
    std::function<void(std::string_view text)> receive;  // A message from the page.
    std::function<void(double seconds)> update;          // Once for each frame, with the time since the last one.
};

class WebScreen {
public:
    // Loads index.html of `folder`, or the page at `devServer` when there is one, which has to have a
    // `localOrigin`. Null when the system has no web view.
    static std::unique_ptr<WebScreen> create(const std::filesystem::path& folder, const std::optional<std::string>& devServer,
                                             ScreenSize size, WebScreenCallbacks callbacks);

    // Either callback may delete the screen.
    virtual ~WebScreen() = default;

    // The parent is what the window system uses, an NSView on macOS.
    virtual bool setParent(void* parent) = 0;
    virtual void setSize(ScreenSize size) = 0;
    // Visible from the start, because some hosts never ask for it.
    virtual void setVisible(bool visible) = 0;
    virtual void send(std::string_view text) = 0;
};

}  // namespace react2ap
