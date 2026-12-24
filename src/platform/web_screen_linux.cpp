// The web view is in a program of its own, react2ap_screen in the plugin's resources. GTK would otherwise get
// into the process of the host, which may use another version of it, and would need an event loop there.
#include <dlfcn.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "platform/files.h"
#include "platform/screen_link.h"
#include "platform/web_screen.h"

extern char** environ;

namespace react2ap {
namespace {

using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;

constexpr auto startTime = 10s;
constexpr auto endTime = 1s;

// What a file dialog needs of the screen, which may be gone before it.
struct Connection {
    explicit Connection(int socket) : link(socket) {}

    void finishDialog(std::optional<std::filesystem::path> file) {
        if (const auto finished = std::exchange(done, {})) finished(std::move(file));
    }

    ScreenLink link;
    uint32_t dialog = 0;     // The number of the last one.
    FileDialog::Done done;  // Empty without an open dialog.
};

class LinuxFileDialog final : public FileDialog {
public:
    LinuxFileDialog(const std::shared_ptr<Connection>& newConnection, uint32_t newNumber)
        : connection(newConnection), number(newNumber) {}
    ~LinuxFileDialog() override {
        const auto screen = connection.lock();
        if (!screen || screen->dialog != number || !screen->done) return;
        screen->done = {};
        screen->link.send(LinkKind::closeFile);
    }

private:
    const std::weak_ptr<Connection> connection;
    const uint32_t number;
};

// Null when the program cannot be started.
std::optional<pid_t> start(const std::string& program, const std::string& folder, const std::string& devServer, int socket) {
    // The host's own libraries are not for the system's web view.
    std::vector<char*> environment;
    for (char** entry = environ; entry && *entry; ++entry)
        if (!std::string_view(*entry).starts_with("LD_LIBRARY_PATH=")) environment.push_back(*entry);
    environment.push_back(nullptr);

    std::string arguments[] = {program, folder, devServer};
    char* const argv[] = {arguments[0].data(), arguments[1].data(), arguments[2].data(), nullptr};

    posix_spawn_file_actions_t actions;
    posix_spawnattr_t attributes;
    posix_spawn_file_actions_init(&actions);
    posix_spawnattr_init(&attributes);
    posix_spawn_file_actions_adddup2(&actions, socket, screenSocket);
    // The host may have blocked or ignored signals.
    sigset_t none, usual;
    sigemptyset(&none);
    sigemptyset(&usual);
    for (const int signal : {SIGPIPE, SIGCHLD, SIGTERM, SIGINT}) sigaddset(&usual, signal);
    posix_spawnattr_setsigmask(&attributes, &none);
    posix_spawnattr_setsigdefault(&attributes, &usual);
    posix_spawnattr_setflags(&attributes, POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF);
    pid_t process = 0;
    const int problem = posix_spawn(&process, program.c_str(), &actions, &attributes, argv, environment.data());
    posix_spawnattr_destroy(&attributes);
    posix_spawn_file_actions_destroy(&actions);
    if (problem != 0) return {};
    return process;
}

class LinuxWebScreen final : public WebScreen {
public:
    LinuxWebScreen(int socket, pid_t newProcess, ScreenSize newSize, WebScreenCallbacks newCallbacks)
        : callbacks(std::move(newCallbacks)), connection(std::make_shared<Connection>(socket)), process(newProcess), size(newSize) {}

    ~LinuxWebScreen() override {
        connection->link.close();  // Ends the program.
        for (const auto end = Clock::now() + endTime; Clock::now() < end; std::this_thread::sleep_for(2ms))
            if (waitpid(process, nullptr, WNOHANG) != 0) return;
        kill(process, SIGKILL);
        waitpid(process, nullptr, 0);
    }

    // Without WebKitGTK the program ends at once.
    bool waitUntilReady() {
        auto& link = connection->link;
        for (const auto end = Clock::now() + startTime; Clock::now() < end;) {
            pollfd wanted{link.descriptor(), POLLIN, 0};
            poll(&wanted, 1, 100);
            const bool open = link.receive();
            if (const auto message = link.next()) return message->kind == LinkKind::ready;
            if (!open) return false;
        }
        return false;
    }

    bool setParent(void* parent) override {
        if (!parent) return false;
        connection->link.sendValue(LinkKind::parent, static_cast<uint64_t>(reinterpret_cast<uintptr_t>(parent)));
        return true;
    }

    void setSize(ScreenSize newSize) override {
        size = newSize;
        sendSize();
    }

    void setScale(double newScale) override {
        scale = newScale;
        sendSize();
    }

    void setVisible(bool visible) override {
        connection->link.sendValue(LinkKind::visible, visible);
        if (visible && !isVisible) last = Clock::now();
        isVisible = visible;
    }

    void send(std::string_view text) override { connection->link.send(LinkKind::text, text); }

    int descriptor() const override { return connection->link.descriptor(); }

    bool receive() override {
        const auto kept = connection;  // A callback may delete this object.
        const std::weak_ptr<bool> alive = exists;
        const bool open = kept->link.receive();
        while (auto message = kept->link.next()) {
            if (message->kind == LinkKind::text) {
                const auto receiveText = callbacks.receive;
                receiveText(message->content);
            } else if (message->kind == LinkKind::file && message->value<uint32_t>() == kept->dialog) {
                const auto path = message->content.substr(std::min(sizeof(uint32_t), message->content.size()));
                kept->finishDialog(path.empty() ? std::nullopt : std::optional(std::filesystem::path(path)));
            }
            if (alive.expired()) return true;
        }
        if (!open) kept->finishDialog({});
        return open || alive.expired();
    }

    void frame() override {
        connection->link.flush();
        if (!isVisible) return;
        const auto now = Clock::now();
        const double seconds = std::chrono::duration<double>(now - std::exchange(last, now)).count();
        const auto update = callbacks.update;  // May delete the screen.
        update(seconds);
    }

    std::unique_ptr<FileDialog> openFileDialog(const std::vector<std::string>& extensions, FileDialog::Done done) override {
        if (!connection->link.isOpen()) return nullptr;
        const uint32_t number = ++connection->dialog;
        connection->done = std::move(done);
        std::string content(reinterpret_cast<const char*>(&number), sizeof number);
        for (const auto& extension : extensions) content += extension + " ";
        connection->link.send(LinkKind::file, content);
        return std::make_unique<LinuxFileDialog>(connection, number);
    }

private:
    void sendSize() { connection->link.sendValue(LinkKind::size, LinkSize{size.width, size.height, scale}); }

    const WebScreenCallbacks callbacks;
    const std::shared_ptr<Connection> connection;
    const std::shared_ptr<bool> exists = std::make_shared<bool>(true);
    const pid_t process;
    ScreenSize size;
    double scale = 1;
    bool isVisible = true;
    Clock::time_point last = Clock::now();
};

// The setting desktops use for the size of text, also for programs in XWayland. The library is not linked, so
// that the plugin loads on a computer without it.
double readSystemScale() {
    void* library = dlopen("libX11.so.6", RTLD_LAZY | RTLD_LOCAL);
    if (!library) return 1;
    const auto open = reinterpret_cast<void* (*)(const char*)>(dlsym(library, "XOpenDisplay"));
    const auto resources = reinterpret_cast<char* (*)(void*)>(dlsym(library, "XResourceManagerString"));
    const auto close = reinterpret_cast<int (*)(void*)>(dlsym(library, "XCloseDisplay"));
    double scale = 1;
    if (void* display = open && resources && close ? open(nullptr) : nullptr) {
        const char* text = resources(display);
        const std::string all = std::string("\n") + (text ? text : "");
        constexpr std::string_view name = "\nXft.dpi:";
        if (const auto at = all.find(name); at != std::string::npos) {
            const double dpi = std::atof(all.c_str() + at + name.size());
            if (dpi >= 96 && dpi <= 96 * 8) scale = dpi / 96;
        }
        close(display);
    }
    dlclose(library);
    return scale;
}

}  // namespace

std::unique_ptr<WebScreen> WebScreen::create(const std::filesystem::path& folder, const std::optional<std::string>& devServer,
                                             ScreenSize size, WebScreenCallbacks callbacks) {
    int sockets[2];
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sockets) != 0) return nullptr;
    const auto process = start(toUtf8(folder.parent_path() / screenProgram), toUtf8(folder), devServer.value_or(""), sockets[1]);
    ::close(sockets[1]);
    if (!process) {
        ::close(sockets[0]);
        return nullptr;
    }
    auto screen = std::make_unique<LinuxWebScreen>(sockets[0], *process, size, std::move(callbacks));
    if (!screen->waitUntilReady()) return nullptr;
    screen->setSize(size);
    return screen;
}

double WebScreen::systemScale() {
    static const double scale = readSystemScale();
    return scale;
}

}  // namespace react2ap
