// Opens the window of the built plugin with a real page in it. Needs an X server, such as Xvfb.
#include <poll.h>

#include <chrono>
#include <fstream>
#include <string>
#include <vector>

#include "clap_host.h"
#include "doctest/doctest.h"
#include "formats/clap_plugin.h"
#include "screen_page.h"

// Last, because of its macros.
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/extensions/XTest.h>
#include <X11/keysym.h>

using namespace react2ap;
using namespace react2ap::test;

namespace {

using Clock = std::chrono::steady_clock;

struct HostWindow {
    explicit HostWindow(Host& newHost, bool hasProgram = true)
        : host(newHost), gui(host.extension<clap_plugin_gui_t>(CLAP_EXT_GUI)), display(XOpenDisplay(nullptr)) {
        REQUIRE_MESSAGE(display, "These tests need an X server. Run them with xvfb-run.");
        // Windows of the program may go away at any time.
        XSetErrorHandler([](Display*, XErrorEvent*) { return 0; });
        const auto resources = host.folder / "Contents" / "Resources";
        fs::create_directories(resources / "ui");
        std::ofstream(resources / "ui" / "index.html", std::ios::binary) << page;
        std::ofstream(resources / "ui" / "app.js", std::ios::binary) << script;
        if (hasProgram) fs::create_symlink(REACT2AP_SCREEN_BINARY, resources / "react2ap_screen");
        window = XCreateSimpleWindow(display, DefaultRootWindow(display), 0, 0, 1300, 900, 0, 0, 0);
        XSelectInput(display, window, KeyPressMask);
        XMapWindow(display, window);
        XSync(display, 0);
    }
    ~HostWindow() {
        gui->destroy(host.plugin);
        XDestroyWindow(display, window);
        XCloseDisplay(display);
    }

    bool open() {
        clap_window_t parent{};
        parent.api = CLAP_WINDOW_API_X11;
        parent.x11 = window;
        return gui->create(host.plugin, CLAP_WINDOW_API_X11, false) && gui->set_scale(host.plugin, 1) &&
               gui->set_parent(host.plugin, &parent) && gui->show(host.plugin);
    }

    // Does what the event loop of a host does until `isDone`, for 30 seconds at most.
    template <typename Done>
    bool runUntil(Done&& isDone) {
        const auto* timers = host.extension<clap_plugin_timer_support_t>(CLAP_EXT_TIMER_SUPPORT);
        const auto* descriptors = host.extension<clap_plugin_posix_fd_support_t>(CLAP_EXT_POSIX_FD_SUPPORT);
        for (const auto end = Clock::now() + std::chrono::seconds(30); Clock::now() < end;) {
            for (const int descriptor : std::vector(host.descriptors)) {
                pollfd wanted{descriptor, POLLIN, 0};
                if (poll(&wanted, 1, 0) > 0) descriptors->on_fd(host.plugin, descriptor, CLAP_POSIX_FD_READ);
            }
            for (const clap_id timer : std::vector(host.timers)) timers->on_timer(host.plugin, timer);
            if (isDone()) return true;
            poll(nullptr, 0, 10);
        }
        return false;
    }

    std::vector<::Window> childrenOf(::Window parent) const {
        ::Window root = 0, above = 0, *found = nullptr;
        unsigned int count = 0;
        if (!XQueryTree(display, parent, &root, &above, &found, &count)) return {};
        std::vector<::Window> children(found, found + count);
        if (found) XFree(found);
        return children;
    }

    // The size of the visible screen, 0 without one.
    std::pair<int, int> shown() const {
        const auto children = childrenOf(window);
        XWindowAttributes attributes{};
        if (children.empty() || !XGetWindowAttributes(display, children[0], &attributes)) return {};
        if (attributes.map_state != IsViewable) return {};
        return {attributes.width, attributes.height};
    }

    // The visible file dialog, or 0.
    ::Window dialog() const {
        for (const auto child : childrenOf(DefaultRootWindow(display))) {
            char* name = nullptr;
            XWindowAttributes attributes{};
            if (!XFetchName(display, child, &name) || !name) continue;
            const bool isDialog = std::string(name) == "Open";
            XFree(name);
            if (isDialog && XGetWindowAttributes(display, child, &attributes) && attributes.map_state == IsViewable) return child;
        }
        return 0;
    }

    void closeDialog() const {
        XEvent event{};
        event.xclient.type = ClientMessage;
        event.xclient.window = dialog();
        event.xclient.message_type = XInternAtom(display, "WM_PROTOCOLS", 0);
        event.xclient.format = 32;
        event.xclient.data.l[0] = static_cast<long>(XInternAtom(display, "WM_DELETE_WINDOW", 0));
        XSendEvent(display, event.xclient.window, 0, NoEventMask, &event);
        XSync(display, 0);
    }

    Host& host;
    const clap_plugin_gui_t* gui;
    Display* display;
    ::Window window = 0;
};

bool isLoaded(const Host& host) { return host.save().find("done|") != std::string::npos; }

}  // namespace

TEST_CASE("the plugin's window shows its page on Linux") {
    Host host(leveled().json());
    HostWindow window(host);
    REQUIRE(window.open());
    REQUIRE(window.runUntil([&] { return isLoaded(host); }));
    // Missing files and files outside of the folder are refused, and the frame did not load.
    const auto saved = host.save();
    CHECK_MESSAGE(saved.find("done|true|true|false|") != std::string::npos, saved);
    CHECK(saved.find("|640") != std::string::npos);
    CHECK(host.value("level") == doctest::Approx(0.5));

    CHECK(window.gui->hide(host.plugin));
    CHECK(window.runUntil([&] { return window.shown().first == 0; }));
    CHECK(window.gui->show(host.plugin));
    CHECK(window.runUntil([&] { return window.shown().first == 640; }));

    window.gui->destroy(host.plugin);
    CHECK(host.timers.empty());
    CHECK(host.descriptors.empty());
    CHECK(window.runUntil([&] { return window.childrenOf(window.window).empty(); }));
}

TEST_CASE("the plugin's window follows the scale of the host on Linux") {
    Host host(replaceAll(leveled().json(), R"("aspectRatio":null)", R"("aspectRatio":[16,10])"));
    HostWindow window(host);
    const auto* gui = window.gui;
    CHECK(gui->is_api_supported(host.plugin, CLAP_WINDOW_API_X11, false));
    CHECK(!gui->is_api_supported(host.plugin, CLAP_WINDOW_API_X11, true));
    REQUIRE(window.open());
    CHECK(window.runUntil([&] { return window.shown() == std::pair(640, 400); }));
    for (const auto& [scale, width, height] : {std::tuple(1.5, 960, 600), std::tuple(2.0, 1280, 800)}) {
        CAPTURE(scale);
        CHECK(gui->set_scale(host.plugin, scale));
        uint32_t w = 0, h = 0;
        REQUIRE(gui->get_size(host.plugin, &w, &h));
        CHECK(static_cast<int>(w) == width);
        CHECK(static_cast<int>(h) == height);
        CHECK(window.runUntil([&] { return window.shown() == std::pair(width, height); }));
    }
    CHECK(gui->set_size(host.plugin, 1200, 750));
    CHECK(window.runUntil([&] { return window.shown() == std::pair(1200, 750); }));
}

TEST_CASE("keys that the page leaves alone reach the host on Linux") {
    Host host(leveled().json());
    HostWindow window(host);
    REQUIRE(window.open());
    REQUIRE(window.runUntil([&] { return isLoaded(host) && window.shown().first > 0; }));
    // A click gives the screen the keyboard.
    XTestFakeMotionEvent(window.display, -1, 100, 100, 0);
    XTestFakeButtonEvent(window.display, 1, 1, 0);
    XTestFakeButtonEvent(window.display, 1, 0, 0);
    XSync(window.display, 0);
    const auto screen = window.childrenOf(window.window).at(0);
    REQUIRE(window.runUntil([&] {
        ::Window focused = 0;
        int revert = 0;
        XGetInputFocus(window.display, &focused, &revert);
        return focused == screen;
    }));
    const auto code = XKeysymToKeycode(window.display, XK_a);
    XEvent received{};
    // WebKit can lose a key that comes a few milliseconds after the click, so press it until it arrives.
    auto next = Clock::now();
    CHECK(window.runUntil([&] {
        if (Clock::now() >= next) {
            XTestFakeKeyEvent(window.display, code, 1, 0);
            XTestFakeKeyEvent(window.display, code, 0, 0);
            XSync(window.display, 0);
            next = Clock::now() + std::chrono::milliseconds(500);
        }
        return XCheckWindowEvent(window.display, window.window, KeyPressMask, &received) != 0;
    }));
    CHECK(received.xkey.keycode == code);
}

TEST_CASE("the plugin opens and closes the file dialog of Linux") {
    auto document = leveled();
    document.resources = R"({"id":"room","kind":"impulse","default":null,"userSelectable":true})";
    Host host(document.json());
    HostWindow window(host);
    const auto* calls = host.extension<ScreenExtension>(screenExtension);
    REQUIRE(window.open());
    // The page connects once it has loaded, which would end the calls below.
    REQUIRE(window.runUntil([&] { return isLoaded(host); }));
    std::vector<std::string> answers;
    REQUIRE(calls->open(host.plugin, &answers, [](void* context, const char* text, size_t size) {
        static_cast<std::vector<std::string>*>(context)->emplace_back(text, size);
    }));
    const auto say = [&](const std::string& text) { calls->receive(host.plugin, text.data(), text.size()); };
    const auto choose = [&](int req) {
        say(R"({"v":1,"t":"call","req":)" + std::to_string(req) + R"(,"method":"resource.choose","args":{"id":"room"}})");
    };
    const auto has = [&](const std::string& part) {
        return std::any_of(answers.begin(), answers.end(), [&](const auto& answer) { return answer.find(part) != std::string::npos; });
    };
    say(R"({"v":1,"t":"ready","protocol":"1.0","sdk":"1.0.0"})");

    choose(1);
    REQUIRE(window.runUntil([&] { return window.dialog() != 0; }));
    window.closeDialog();
    CHECK(window.runUntil([&] { return has(R"("req":1,"value":null)"); }));
    CHECK(window.runUntil([&] { return window.dialog() == 0; }));

    // Closing the window closes the dialog, and nobody gets an answer.
    choose(2);
    REQUIRE(window.runUntil([&] { return window.dialog() != 0; }));
    window.gui->destroy(host.plugin);
    CHECK(window.runUntil([&] { return window.dialog() == 0; }));
    CHECK(!has(R"("req":2)"));
}

TEST_CASE("the plugin goes on without the program for its screen") {
    Host host(leveled().json());
    SUBCASE("which is missing") {
        HostWindow window(host, false);
        CHECK(!window.open());
        CHECK(host.timers.empty());
    }
    SUBCASE("which has ended") {
        HostWindow window(host);
        REQUIRE(window.open());
        REQUIRE(window.runUntil([&] { return window.shown().first > 0; }));
        XKillClient(window.display, window.childrenOf(window.window).at(0));
        XSync(window.display, 0);
        CHECK(window.runUntil([&] { return host.descriptors.empty(); }));
        window.gui->destroy(host.plugin);
        CHECK(window.open());
    }
    host.activate();
    CHECK(host.run(0.5f, 512, 512).size() == 512);
}
