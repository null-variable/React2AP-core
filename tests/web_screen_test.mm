// Opens the window of the built plugin with a real page in it. Built without ARC.
#import <AppKit/AppKit.h>
#include <arpa/inet.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

#include "bridge/screen.h"
#include "clap_host.h"
#include "doctest/doctest.h"
#include "formats/clap_plugin.h"
#include "test_view.h"

using namespace react2ap;
using namespace react2ap::test;

namespace {

// Reports what it saw as the saved screen data, where the test can read it.
constexpr const char* page = R"(<!doctype html><script src="app.js"></script>)";
constexpr const char* script = R"js(
const say = message => window.__react2ap.send(JSON.stringify({ v: 1, ...message }));
let framed = false, started = false;
window.addEventListener('message', () => { framed = true; });
window.__react2ap.receive = async text => {
  const message = JSON.parse(text);
  if (message.t !== 'hello' || started) return;
  started = true;
  say({ t: 'param.set', id: 'level', value: -30 });
  const missing = await fetch('missing.json').then(r => !r.ok, () => true);
  const outside = await fetch('/%2e%2e/graph.json').then(r => !r.ok, () => true);
  const frame = document.createElement('iframe');
  frame.src = "data:text/html,<script>parent.postMessage('loaded', '*')<\/script>";
  document.documentElement.append(frame);
  await new Promise(done => setTimeout(done, 300));
  say({ t: 'ui.set', data: { report: ['done', missing, outside, framed, 'é\u2028"', innerWidth].join('|') } });
};
say({ t: 'ready', protocol: '1.0', sdk: '1.0.0' });
)js";

// Answers with the page and its script, one request after the other.
class Server {
public:
    Server() : listener(socket(AF_INET, SOCK_STREAM, 0)) {
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        socklen_t size = sizeof address;
        REQUIRE(bind(listener, reinterpret_cast<sockaddr*>(&address), size) == 0);
        REQUIRE(listen(listener, 16) == 0);
        REQUIRE(getsockname(listener, reinterpret_cast<sockaddr*>(&address), &size) == 0);
        port = ntohs(address.sin_port);
        thread = std::thread([this] { run(); });
    }
    ~Server() {
        // Wakes the thread up with an empty request, after which it ends.
        const int last = socket(AF_INET, SOCK_STREAM, 0);
        sockaddr_in address{};
        address.sin_family = AF_INET;
        address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        address.sin_port = htons(port);
        stopping = true;
        connect(last, reinterpret_cast<sockaddr*>(&address), sizeof address);
        thread.join();
        close(last);
        close(listener);
    }

    std::string url() const { return "http://127.0.0.1:" + std::to_string(port) + "/"; }

private:
    void run() {
        for (;;) {
            const int client = accept(listener, nullptr, nullptr);
            if (stopping) {
                close(client);
                return;
            }
            const timeval patience{1, 0};  // Browsers open connections they may not use.
            setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, &patience, sizeof patience);
            const int on = 1;
            setsockopt(client, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof on);
            char buffer[4096];
            const auto count = recv(client, buffer, sizeof buffer, 0);
            const std::string request(buffer, count > 0 ? static_cast<size_t>(count) : 0);
            const bool isPage = request.starts_with("GET / "), isScript = request.starts_with("GET /app.js ");
            const std::string body = isPage ? page : isScript ? script : "";
            const std::string answer = std::string("HTTP/1.1 ") + (isPage || isScript ? "200 OK" : "404 Not Found") +
                                       "\r\nContent-Type: " + (isScript ? "text/javascript" : "text/html") +
                                       "; charset=utf-8\r\nConnection: close\r\nContent-Length: " + std::to_string(body.size()) +
                                       "\r\n\r\n" + body;
            send(client, answer.data(), answer.size(), 0);
            close(client);
        }
    }

    int listener;
    uint16_t port = 0;
    std::atomic<bool> stopping{false};
    std::thread thread;
};

struct Window {
    explicit Window(Host& newHost) : host(newHost), gui(host.extension<clap_plugin_gui_t>(CLAP_EXT_GUI)) {
        [NSApplication sharedApplication];
        const auto ui = host.folder / "Contents" / "Resources" / "ui";
        fs::create_directories(ui);
        std::ofstream(ui / "index.html", std::ios::binary) << page;
        std::ofstream(ui / "app.js", std::ios::binary) << script;
        window = [[NSWindow alloc] initWithContentRect:NSMakeRect(0, 0, 640, 400)
                                             styleMask:NSWindowStyleMaskTitled
                                               backing:NSBackingStoreBuffered
                                                 defer:NO];
        window.releasedWhenClosed = NO;
    }
    ~Window() {
        gui->destroy(host.plugin);
        [window close];
        [window release];
    }

    bool open() {
        clap_window_t parent{};
        parent.api = CLAP_WINDOW_API_COCOA;
        parent.cocoa = window.contentView;
        return gui->create(host.plugin, CLAP_WINDOW_API_COCOA, false) && gui->set_parent(host.plugin, &parent) &&
               gui->show(host.plugin);
    }

    // Runs the main loop until the page has reported, for 30 seconds at most.
    std::string report() const {
        for (int i = 0; i < 3000; ++i) {
            @autoreleasepool {
                [NSRunLoop.mainRunLoop runMode:NSDefaultRunLoopMode beforeDate:[NSDate dateWithTimeIntervalSinceNow:0.01]];
            }
            const auto saved = host.save();
            if (saved.find("done|") != std::string::npos) return saved;
        }
        return "";
    }

    Host& host;
    const clap_plugin_gui_t* gui;
    NSWindow* window;
};

}  // namespace

TEST_CASE("a page in the plugin's window reaches the engine") {
    @autoreleasepool {
        Host host(leveled().json());
        Window window(host);
        REQUIRE(window.open());
        CHECK(!window.open());  // Only one at a time.
        CHECK(window.window.contentView.subviews.count == 1);

        // Neither a missing file nor one outside the folder was read, and the frame did not load.
        const auto saved = window.report();
        CAPTURE(saved);
        CHECK(saved.find("done|true|true|false|") != std::string::npos);
        CHECK(saved.find("|640") != std::string::npos);
        CHECK(host.value("level") == doctest::Approx(0.5));

        window.gui->destroy(host.plugin);
        CHECK(window.window.contentView.subviews.count == 0);
        CHECK(window.open());
    }
}

TEST_CASE("the plugin's window shows the page of a development server") {
    @autoreleasepool {
        const Server server;
        Host host(leveled().json());
        Window window(host);
        // Only the server has the page.
        const auto resources = host.folder / "Contents" / "Resources";
        fs::remove_all(resources / "ui");
        std::ofstream(resources / "dev.json", std::ios::binary) << R"({"url":")" << server.url() << R"("})";
        REQUIRE(window.open());

        // Pages from elsewhere stay out, as the frame shows.
        const auto saved = window.report();
        CAPTURE(saved);
        CHECK(saved.find("done|true|true|false|") != std::string::npos);
        CHECK(host.value("level") == doctest::Approx(0.5));
    }
}

TEST_CASE("the plugin's window keeps to the sizes of the graph") {
    @autoreleasepool {
        Host host(replaceAll(leveled().json(), R"("aspectRatio":null)", R"("aspectRatio":[16,10])"));
        Window window(host);
        const auto* gui = window.gui;
        CHECK(!gui->is_api_supported(host.plugin, CLAP_WINDOW_API_COCOA, true));
        CHECK(!gui->is_api_supported(host.plugin, CLAP_WINDOW_API_X11, false));
        REQUIRE(window.open());

        uint32_t width = 0, height = 0;
        REQUIRE(gui->get_size(host.plugin, &width, &height));
        CHECK(width == 640);
        CHECK(height == 400);
        CHECK(gui->can_resize(host.plugin));
        clap_gui_resize_hints_t hints{};
        REQUIRE(gui->get_resize_hints(host.plugin, &hints));
        CHECK(hints.preserve_aspect_ratio);
        CHECK(hints.aspect_ratio_width == 16000);
        CHECK(hints.aspect_ratio_height == 10000);

        width = 1600;
        height = 2000;
        REQUIRE(gui->adjust_size(host.plugin, &width, &height));
        CHECK(width == 1600);
        CHECK(height == 1000);
        CHECK(gui->set_size(host.plugin, width, height));
        CHECK(NSEqualSizes(window.window.contentView.subviews.firstObject.frame.size, NSMakeSize(1600, 1000)));
        CHECK(!gui->set_size(host.plugin, 1600, 2000));

        // Opens again at the size it had.
        gui->destroy(host.plugin);
        REQUIRE(window.open());
        REQUIRE(gui->get_size(host.plugin, &width, &height));
        CHECK(width == 1600);
    }
}

TEST_CASE("the screen changes the size of the plugin's window") {
    @autoreleasepool {
        Host host(replaceAll(leveled().json(), R"("aspectRatio":null)", R"("aspectRatio":[16,10])"));
        Window window(host);
        const auto* gui = window.gui;
        const auto* calls = host.extension<ScreenExtension>(screenExtension);
        REQUIRE(window.open());
        // Takes the place of the page, to see the answers.
        std::string answer;
        REQUIRE(calls->open(host.plugin, &answer, [](void* context, const char* text, size_t size) {
            static_cast<std::string*>(context)->assign(text, size);
        }));
        const auto say = [&](const std::string& text) { calls->receive(host.plugin, text.data(), text.size()); };
        say(R"({"v":1,"t":"ready","protocol":"1.0","sdk":"1.0.0"})");
        const auto ask = [&](int width, int height) {
            say(R"({"v":1,"t":"call","req":1,"method":"ui.resize","args":{"width":)" + std::to_string(width) +
                R"(,"height":)" + std::to_string(height) + "}}");
        };
        const auto shown = [&] { return window.window.contentView.subviews.firstObject.frame.size; };

        ask(800, 500);
        CHECK(answer.find("E_HOST_REFUSED") != std::string::npos);
        CHECK(NSEqualSizes(shown(), NSMakeSize(640, 400)));

        // A host that only agrees. It is asked for a size that fits the graph.
        ScreenSize asked;
        host.resize = [&](uint32_t width, uint32_t height) {
            asked = {width, height};
            return true;
        };
        ask(800, 900);
        CHECK(asked == ScreenSize{800, 500});
        CHECK(answer.find(R"("value":{"width":800,"height":500})") != std::string::npos);
        CHECK(NSEqualSizes(shown(), NSMakeSize(800, 500)));

        // The size it has already needs no host.
        asked = {};
        ask(800, 500);
        CHECK(asked == ScreenSize{});
        CHECK(answer.find(R"("width":800)") != std::string::npos);

        // A host that has less room.
        host.resize = [&](uint32_t, uint32_t) { return gui->set_size(host.plugin, 960, 600); };
        ask(1600, 1000);
        CHECK(answer.find(R"("value":{"width":960,"height":600})") != std::string::npos);
        CHECK(NSEqualSizes(shown(), NSMakeSize(960, 600)));
    }
}

TEST_CASE("the plugin opens and closes the system's file dialog") {
    @autoreleasepool {
        auto document = leveled();
        document.resources = R"({"id":"room","kind":"impulse","default":null,"userSelectable":true})";
        Host host(document.json());
        Window window(host);
        const auto* calls = host.extension<ScreenExtension>(screenExtension);
        REQUIRE(window.open());
        std::vector<std::string> answers;
        REQUIRE(calls->open(host.plugin, &answers, [](void* context, const char* text, size_t size) {
            static_cast<std::vector<std::string>*>(context)->emplace_back(text, size);
        }));
        const auto say = [&](const std::string& text) { calls->receive(host.plugin, text.data(), text.size()); };
        const auto choose = [&](int req) {
            say(R"({"v":1,"t":"call","req":)" + std::to_string(req) + R"(,"method":"resource.choose","args":{"id":"room"}})");
        };
        const auto has = [&](const std::string& part) {
            for (const auto& answer : answers)
                if (answer.find(part) != std::string::npos) return true;
            return false;
        };
        const auto panel = []() -> NSOpenPanel* {
            for (NSWindow* shown in NSApp.windows)
                if ([shown isKindOfClass:NSOpenPanel.class] && shown.visible) return static_cast<NSOpenPanel*>(shown);
            return nil;
        };
        say(R"({"v":1,"t":"ready","protocol":"1.0","sdk":"1.0.0"})");

        choose(1);
        REQUIRE(runUntil([&] { return panel() != nil; }));
        choose(2);
        CHECK(has(R"("req":2,"code":"E_BUSY")"));
        CHECK(!has(R"("req":1)"));
        [panel() cancel:nil];
        CHECK(runUntil([&] { return has(R"("req":1,"value":null)"); }));
        CHECK(runUntil([&] { return panel() == nil; }));

        // Closing the window closes the dialog, and nobody gets an answer.
        choose(3);
        REQUIRE(runUntil([&] { return panel() != nil; }));
        window.gui->destroy(host.plugin);
        CHECK(runUntil([&] { return panel() == nil; }));
        CHECK(!has(R"("req":3)"));
    }
}

TEST_CASE("a plugin without a screen offers no window") {
    Host host(replaceAll(leveled().json(), R"("ui":{"width":640,"height":400,"resizable":true,"aspectRatio":null})", R"("ui":null)"));
    REQUIRE(host.plugin);
    CHECK(host.logged.empty());
    CHECK(!host.plugin->get_extension(host.plugin, CLAP_EXT_GUI));
}
