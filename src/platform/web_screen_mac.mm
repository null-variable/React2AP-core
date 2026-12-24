// Built without ARC, which choc's web view does not need.
#import <AppKit/AppKit.h>
#import <WebKit/WebKit.h>
#include <dlfcn.h>

#include <utility>

#include "choc/gui/choc_WebView.h"
#include "choc/text/choc_JSON.h"
#include "platform/web_screen.h"

namespace react2ap {
namespace {

constexpr double frameSeconds = 1.0 / 60;

// The page replaces `receive` with its own function.
constexpr const char* connectScript = R"((() => {
  const post = window.__react2apPost;
  window.__react2ap = { send(text) { post(text); }, receive() {} };
})();)";

class MacWebScreen final : public WebScreen {
public:
    MacWebScreen(const std::filesystem::path& folder, const std::optional<std::string>& devServer, ScreenSize size,
                 WebScreenCallbacks newCallbacks)
        : callbacks(std::move(newCallbacks)), web(options(folder, devServer)) {
        if (!web.loadedOK()) return;
        web.bind("__react2apPost", [this](const choc::value::ValueView& arguments) {
            if (arguments.isArray() && arguments.size() == 1 && arguments[0].isString()) {
                const std::string text(arguments[0].getString());
                const auto receive = callbacks.receive;  // Survives this object, which the call may delete.
                receive(text);
            }
            return choc::value::Value();
        });
        web.addInitScript(connectScript);
        if (devServer) web.navigate(*devServer);
        setSize(size);
        startTimer();
    }

    ~MacWebScreen() override {
        stopTimer();
        [view() removeFromSuperview];
    }

    bool isLoaded() const { return web.loadedOK(); }

    bool setParent(void* parent) override {
        if (!parent) return false;
        [static_cast<NSView*>(parent) addSubview:view()];
        return true;
    }

    void setSize(ScreenSize size) override { [view() setFrame:NSMakeRect(0, 0, size.width, size.height)]; }

    void setVisible(bool visible) override {
        [view() setHidden:!visible];
        if (visible) startTimer();
        else stopTimer();
    }

    void send(std::string_view text) override {
        web.evaluateJavascript("window.__react2ap.receive(" + choc::json::getEscapedQuotedString(text) + ");");
    }

private:
    static choc::ui::WebView::Options options(const std::filesystem::path& folder, const std::optional<std::string>& devServer) {
        using Options = choc::ui::WebView::Options;
        Options o;
        o.customSchemeURI = "react2ap://plugin/";
        o.acceptsFirstMouseClick = true;
        o.transparentBackground = true;
        // With it, the web view goes to the plugin's own files by itself.
        if (!devServer)
            o.fetchResource = [folder](const std::string& path) -> std::optional<Options::Resource> {
                auto file = readScreenFile(folder, path);
                if (!file) return {};
                return Options::Resource(file->content, std::move(file->mimeType));
            };
        // Asked only about addresses outside the plugin. No page from there may load, not even in a frame,
        // so every message comes from the plugin's own files, or from the development server.
        const auto origin = devServer ? localOrigin(*devServer) : std::nullopt;
        o.shouldAllowRequest = [origin](const Options::Request& request) {
            if (origin && request.type == Options::Request::Type::navigation && localOrigin(request.uri) == origin) return true;
            if ((request.type == Options::Request::Type::newWindow || request.isMainFrame) && isExternalLink(request.uri))
                if (NSURL* url = [NSURL URLWithString:@(request.uri.c_str())]) [NSWorkspace.sharedWorkspace openURL:url];
            return false;
        };
        return o;
    }

    NSView* view() const { return static_cast<NSView*>(web.getViewHandle()); }

    void startTimer() {
        if (timer) return;
        last = NSProcessInfo.processInfo.systemUptime;
        timer = [NSTimer timerWithTimeInterval:frameSeconds
                                       repeats:YES
                                         block:^(NSTimer*) {
                                             const double now = NSProcessInfo.processInfo.systemUptime;
                                             const auto update = callbacks.update;  // As in `receive`.
                                             update(now - std::exchange(last, now));
                                         }];
        // Also while the user drags something or has a menu open.
        [NSRunLoop.mainRunLoop addTimer:timer forMode:NSRunLoopCommonModes];
    }

    void stopTimer() {
        [timer invalidate];
        timer = nil;
    }

    WebScreenCallbacks callbacks;
    NSTimer* timer = nil;  // Kept by the run loop until it is invalidated.
    double last = 0;
    choc::ui::WebView web;
};

}  // namespace

std::unique_ptr<WebScreen> WebScreen::create(const std::filesystem::path& folder, const std::optional<std::string>& devServer,
                                             ScreenSize size, WebScreenCallbacks callbacks) {
    // The system may still use the web view's classes after it is closed, so their code has to stay loaded.
    static const char here = 0;
    Dl_info image{};
    if (dladdr(&here, &image)) dlopen(image.dli_fname, RTLD_LOCAL | RTLD_NOW | RTLD_NOLOAD | RTLD_NODELETE);

    auto screen = std::make_unique<MacWebScreen>(folder, devServer, size, std::move(callbacks));
    if (!screen->isLoaded()) return nullptr;
    return screen;
}

double WebScreen::systemScale() { return 1; }

}  // namespace react2ap
