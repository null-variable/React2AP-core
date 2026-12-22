// Carries the screen's edits to the thread that hands events to the host.
#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <deque>

namespace react2ap {

struct Edit {
    enum class Kind { begin, value, end };
    Kind kind = Kind::value;
    size_t parameter = 0;
    double value = 0;  // Only for Kind::value.
};

class EditQueue {
public:
    // Message thread. Nothing is dropped, because a lost end would leave the host's gesture open.
    void push(const Edit& edit) {
        waiting.push_back(edit);
        moveWaiting();
    }

    // Message thread. Moves the edits that found no room before.
    void moveWaiting() {
        size_t to = written.load(std::memory_order_relaxed);
        while (!waiting.empty() && to - read.load(std::memory_order_acquire) < edits.size()) {
            edits[to++ % edits.size()] = waiting.front();
            waiting.pop_front();
            written.store(to, std::memory_order_release);
        }
        overflowing.store(!waiting.empty(), std::memory_order_relaxed);
    }

    // Any thread. Whether moveWaiting() has to be called once there is room.
    bool isOverflowing() const { return overflowing.load(std::memory_order_relaxed); }

    // Any thread. Whether the reader has nothing to fetch.
    bool isEmpty() const {
        return read.load(std::memory_order_acquire) == written.load(std::memory_order_acquire);
    }

    // One reader at a time. Hands over the edits in order until `send` returns false, which keeps that one
    // and gives false.
    template <typename Send>
    bool drain(Send&& send) {
        const size_t to = written.load(std::memory_order_acquire);
        for (size_t from = read.load(std::memory_order_relaxed); from != to; ++from) {
            if (!send(edits[from % edits.size()])) return false;
            read.store(from + 1, std::memory_order_release);
        }
        return true;
    }

private:
    std::array<Edit, 1024> edits{};  // A power of two, so that the counters may wrap around.
    std::atomic<size_t> written{0}, read{0};
    std::atomic<bool> overflowing{false};
    std::deque<Edit> waiting;
};

}  // namespace react2ap
