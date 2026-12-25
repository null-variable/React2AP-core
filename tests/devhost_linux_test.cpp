// Runs the built development host and the app of a plugin, and looks at their windows from outside. Needs an X
// server, such as Xvfb.
#include <fcntl.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>

#include <chrono>
#include <csignal>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "clap_host.h"
#include "doctest/doctest.h"
#include "screen_page.h"

// Last, because of its macros.
#include <X11/Xlib.h>
#include <X11/Xutil.h>

using namespace react2ap::test;
namespace fs = std::filesystem;

namespace {

using Clock = std::chrono::steady_clock;

template <typename Done>
bool waitUntil(Done&& isDone) {
    for (const auto end = Clock::now() + std::chrono::seconds(30); Clock::now() < end;) {
        if (isDone()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    return false;
}

struct Program {
    explicit Program(const std::string& graph, bool isApp = false)
        : resources(isApp ? folder / "Resources" : folder / "Plugin.clap" / "Contents" / "Resources"), display(XOpenDisplay(nullptr)) {
        REQUIRE_MESSAGE(display, "These tests need an X server. Run them with xvfb-run.");
        // Windows of the program may go away at any time.
        XSetErrorHandler([](Display*, XErrorEvent*) { return 0; });
        fs::create_directories(resources / "ui");
        write(resources / "ui" / "index.html", page);
        write(resources / "ui" / "app.js", script);
        write(resources / "graph.json", graph);
        fs::create_symlink(REACT2AP_SCREEN_BINARY, resources / "react2ap_screen");
        if (isApp) {
            fs::copy_file(REACT2AP_APP_BINARY, folder / "My Filter");
            command = {(folder / "My Filter").string()};
        } else {
            command = {REACT2AP_DEVHOST_BINARY, (folder / "Plugin.clap").string()};
        }
    }
    ~Program() {
        if (process > 0) {
            kill(process, SIGKILL);
            waitpid(process, nullptr, 0);
        }
        XCloseDisplay(display);
        std::error_code error;
        fs::remove_all(folder, error);
    }

    void start() {
        std::vector<std::string> variables;
        for (char** variable = environ; *variable; ++variable)
            if (const std::string text = *variable;
                !text.starts_with("HOME=") && !text.starts_with("ASAN_OPTIONS=") && !text.starts_with("TSAN_OPTIONS="))
                variables.push_back(text);
        variables.push_back("HOME=" + (folder / "home").string());  // Leaves the real folder alone.
        variables.push_back("ASAN_OPTIONS=detect_leaks=0");         // GTK keeps memory until the end.
        // GTK and WebKit are built without ThreadSanitizer, which cannot see how their threads wait for each other.
        // This also leaves out what the C library does for our code, but not what our code reads and writes itself.
        // GDK also unlocks a mutex that it has not locked, and PulseAudio locks one that another thread has made.
        write(folder / "tsan.txt", "mutex:libgdk-3.so\nrace:libpulse\n");
        variables.push_back("TSAN_OPTIONS=ignore_noninstrumented_modules=1 suppressions='" + (folder / "tsan.txt").string() + "'");
        const auto pointers = [](std::vector<std::string>& texts) {
            std::vector<char*> result;
            for (auto& text : texts) result.push_back(text.data());
            result.push_back(nullptr);
            return result;
        };
        posix_spawn_file_actions_t files;
        posix_spawn_file_actions_init(&files);
        posix_spawn_file_actions_addopen(&files, STDOUT_FILENO, (folder / "out.txt").c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
        const int problem = posix_spawn(&process, command[0].c_str(), &files, nullptr, pointers(command).data(), pointers(variables).data());
        posix_spawn_file_actions_destroy(&files);
        REQUIRE(problem == 0);
    }

    // The program has to end by itself.
    void awaitEnd() {
        int result = 0;
        REQUIRE(waitUntil([&] { return waitpid(process, &result, WNOHANG) == process; }));
        process = 0;
        CHECK(WIFEXITED(result));
        CHECK(WEXITSTATUS(result) == 0);
    }
    void close(::Window window) {
        XEvent event{};
        event.xclient.type = ClientMessage;
        event.xclient.window = window;
        event.xclient.message_type = XInternAtom(display, "WM_PROTOCOLS", 0);
        event.xclient.format = 32;
        event.xclient.data.l[0] = static_cast<long>(XInternAtom(display, "WM_DELETE_WINDOW", 0));
        XSendEvent(display, window, 0, NoEventMask, &event);
        XSync(display, 0);
        awaitEnd();
    }

    static void write(const fs::path& file, const std::string& text) { std::ofstream(file, std::ios::binary) << text; }

    static std::string read(const fs::path& file) {
        std::ifstream in(file, std::ios::binary);
        return {std::istreambuf_iterator<char>(in), {}};
    }
    std::string printed() const { return read(folder / "out.txt"); }

    std::vector<::Window> childrenOf(::Window parent) const {
        ::Window root = 0, above = 0, *found = nullptr;
        unsigned int count = 0;
        if (!XQueryTree(display, parent, &root, &above, &found, &count)) return {};
        std::vector<::Window> children(found, found + count);
        if (found) XFree(found);
        return children;
    }

    // The visible window with this title, or 0.
    ::Window window(const std::string& title) const {
        for (const auto child : childrenOf(DefaultRootWindow(display))) {
            char* name = nullptr;
            XWindowAttributes attributes{};
            if (!XFetchName(display, child, &name) || !name) continue;
            const bool isWanted = title == name;
            XFree(name);
            if (isWanted && XGetWindowAttributes(display, child, &attributes) && attributes.map_state == IsViewable) return child;
        }
        return 0;
    }

    // The size of the plugin's visible screen in the window, 0 without one.
    std::pair<int, int> screenSize(::Window window) const {
        for (const auto child : childrenOf(window)) {
            XClassHint hint{};
            if (XGetClassHint(display, child, &hint)) {
                const bool isScreen = std::string(hint.res_name) == "react2ap_screen";
                XFree(hint.res_name);
                XFree(hint.res_class);
                XWindowAttributes attributes{};
                if (isScreen && XGetWindowAttributes(display, child, &attributes) && attributes.map_state == IsViewable)
                    return {attributes.width, attributes.height};
            }
            if (const auto inside = screenSize(child); inside.first > 0) return inside;
        }
        return {};
    }

    fs::path folder = fs::temp_directory_path() / ("react2ap-program-" + std::to_string(Clock::now().time_since_epoch().count()));
    fs::path resources;
    Display* display;
    std::vector<std::string> command;
    pid_t process = 0;
};

}  // namespace

TEST_CASE("the development host shows a plugin on Linux and follows its files") {
    const auto first = leveled().json();
    Program program(first);
    program.start();
    const bool isLoaded = waitUntil([&] { return program.printed().find(R"({"loaded":"com.vendor.myfilter"})") != std::string::npos; });
    CAPTURE(program.printed());
    REQUIRE(isLoaded);
    ::Window window = 0;
    REQUIRE(waitUntil([&] { return (window = program.window("My Filter")) != 0; }));
    CHECK(waitUntil([&] { return program.screenSize(window) == std::pair(640, 400); }));

    Program::write(program.resources / "graph.json", "{");
    CHECK(waitUntil([&] { return program.printed().find(R"({"errors":[)") != std::string::npos; }));
    CHECK(program.window("My Filter") == window);  // The one before stays.

    Program::write(program.resources / "graph.json", replaceAll(first, "My Filter", "Other"));
    CHECK(waitUntil([&] { return program.window("Other") == window; }));
    CHECK(waitUntil([&] { return program.screenSize(window) == std::pair(640, 400); }));

    program.close(window);
}

TEST_CASE("the plugin's screen follows the size of the development host on Linux") {
    Program program(replaceAll(leveled().json(), R"("aspectRatio":null)", R"("aspectRatio":[16,10])"));
    program.start();
    ::Window window = 0;
    REQUIRE(waitUntil([&] { return (window = program.window("My Filter")) != 0; }));
    REQUIRE(waitUntil([&] { return program.screenSize(window) == std::pair(640, 400); }));
    XResizeWindow(program.display, window, 960, 1000);
    XSync(program.display, 0);
    CHECK(waitUntil([&] { return program.screenSize(window) == std::pair(960, 600); }));
    program.close(window);
}

TEST_CASE("the app of a plugin keeps its settings on Linux") {
    Program program(leveled().json(), true);
    const auto memory = program.folder / "home" / ".local" / "share" / "com.vendor.myfilter";
    const auto open = [&] {
        program.start();
        ::Window window = 0;
        REQUIRE(waitUntil([&] { return (window = program.window("My Filter")) != 0; }));
        CHECK(waitUntil([&] { return program.screenSize(window).first > 0; }));
        return window;
    };
    program.close(open());
    CHECK(Program::read(memory / "settings.json") == "{\"signal\":\"silence\",\"tempo\":120,\"keyboard\":false}\n");
    CHECK(!Program::read(memory / "state").empty());
    CHECK(program.printed().empty());

    // The controls hold them in between.
    const std::string changed = "{\"signal\":\"sine\",\"tempo\":97.5,\"keyboard\":true}\n";
    Program::write(memory / "settings.json", changed);
    open();
    fs::remove(memory / "settings.json");
    kill(program.process, SIGTERM);  // As at the end of a session.
    program.awaitEnd();
    CHECK(Program::read(memory / "settings.json") == changed);
}
