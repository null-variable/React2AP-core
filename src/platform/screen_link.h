// The socket between a plugin on Linux and the program that shows its screen, apps/screen.
#pragma once

#include <sys/socket.h>
#include <unistd.h>

#include <cerrno>
#include <cstdint>
#include <cstring>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

namespace react2ap {

// The program finds its end of the socket here.
constexpr int screenSocket = 3;
constexpr const char* screenProgram = "react2ap_screen";

enum class LinkKind : char {
    // From the program.
    ready = 'r',  // Once, when it has a web view.
    // Both ways.
    text = 't',  // A message of the page or for it.
    file = 'f',  // Opens a dialog: its number, then the extensions with a space after each. The answer: the same
                 // number, then the path, which is empty when the user cancels.
    // From the plugin.
    parent = 'p',   // The X11 window as uint64_t.
    size = 's',     // LinkSize.
    visible = 'v',  // A bool.
    closeFile = 'c',
};

struct LinkSize {
    uint32_t width, height;  // In pixels of the window.
    double scale;            // How many of them make one of the page.
};

struct LinkMessage {
    LinkKind kind;
    std::string content;

    // Both ends come from the same build, so values travel as they are in memory.
    template <typename Value>
    Value value() const {
        static_assert(std::is_trivially_copyable_v<Value>);
        Value result{};
        if (content.size() >= sizeof result) std::memcpy(&result, content.data(), sizeof result);
        return result;
    }
};

class ScreenLink {
public:
    explicit ScreenLink(int newSocket) : socket(newSocket) {}
    ~ScreenLink() { close(); }
    ScreenLink(const ScreenLink&) = delete;
    ScreenLink& operator=(const ScreenLink&) = delete;

    int descriptor() const { return socket; }
    bool isOpen() const { return socket >= 0; }

    void close() {
        if (socket >= 0) ::close(std::exchange(socket, -1));
    }

    // Never waits. What the socket does not take stays for the next flush().
    void send(LinkKind kind, std::string_view content = {}) {
        if (!isOpen()) return;
        const auto length = static_cast<uint32_t>(content.size());
        char header[headerSize];
        header[0] = static_cast<char>(kind);
        std::memcpy(header + 1, &length, sizeof length);
        outgoing.append(header, headerSize).append(content);
        flush();
    }

    template <typename Value>
    void sendValue(LinkKind kind, const Value& value) {
        static_assert(std::is_trivially_copyable_v<Value>);
        send(kind, {reinterpret_cast<const char*>(&value), sizeof value});
    }

    // Whether everything has been sent.
    bool flush() {
        size_t done = 0;
        while (isOpen() && done < outgoing.size()) {
            const auto count = ::send(socket, outgoing.data() + done, outgoing.size() - done, MSG_DONTWAIT | MSG_NOSIGNAL);
            if (count < 0 && errno == EINTR) continue;
            if (count < 0) break;  // Full, or closed, which receive() finds out.
            done += static_cast<size_t>(count);
        }
        outgoing.erase(0, done);
        return outgoing.empty();
    }

    // Takes what has arrived, without waiting. False once the other end is closed.
    bool receive() {
        char part[16 * 1024];
        while (isOpen()) {
            const auto count = ::recv(socket, part, sizeof part, MSG_DONTWAIT);
            if (count > 0) incoming.append(part, static_cast<size_t>(count));
            else if (count < 0 && errno == EINTR) continue;
            else return count < 0 && (errno == EAGAIN || errno == EWOULDBLOCK);
        }
        return false;
    }

    std::optional<LinkMessage> next() {
        uint32_t length = 0;
        if (incoming.size() < headerSize) return {};
        std::memcpy(&length, incoming.data() + 1, sizeof length);
        if (incoming.size() - headerSize < length) return {};
        LinkMessage message{static_cast<LinkKind>(incoming[0]), incoming.substr(headerSize, length)};
        incoming.erase(0, headerSize + length);
        return message;
    }

private:
    static constexpr size_t headerSize = 1 + sizeof(uint32_t);

    int socket;
    std::string incoming, outgoing;
};

}  // namespace react2ap
