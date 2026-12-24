// The system's web view, showing the screen files of a plugin. Everything runs on the main thread.
#pragma once

#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "bridge/bridge.h"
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

    // How many pixels of a window make one of a page, until the host tells. 1 where the system scales by itself.
    static double systemScale();

    // The parent is what the window system uses, an NSView on macOS, an HWND on Windows and
    // the number of an X11 window on Linux.
    virtual bool setParent(void* parent) = 0;
    virtual void setSize(ScreenSize size) = 0;  // In pixels of the window.
    // Visible from the start, because some hosts never ask for it.
    virtual void setVisible(bool visible) = 0;
    virtual void send(std::string_view text) = 0;

#if defined(__linux__)
    // Linux has no event loop that every host runs, so the plugin has the host call these.
    virtual void setScale(double scale) = 0;  // As systemScale(). 1 until it is called.
    virtual int descriptor() const = 0;       // Can be read when receive() has something to do.
    virtual bool receive() = 0;               // False once the screen has ended by itself.
    virtual void frame() = 0;                 // For every frame.
    // As in file_dialog.h, which the other systems have.
    virtual std::unique_ptr<FileDialog> openFileDialog(const std::vector<std::string>& extensions, FileDialog::Done done) = 0;
#endif
};

}  // namespace react2ap
