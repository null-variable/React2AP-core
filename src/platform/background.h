// Work the audio thread hands to a background thread. All plugin instances share one thread, which
// lives as long as there are tasks.
#pragma once

#include <atomic>
#include <functional>
#include <memory>

namespace react2ap {

class BackgroundWorker;

class BackgroundTask {
public:
    // Message thread. The destructor waits for a running `work` to finish.
    explicit BackgroundTask(std::function<void()> work);
    ~BackgroundTask();
    BackgroundTask(const BackgroundTask&) = delete;
    BackgroundTask& operator=(const BackgroundTask&) = delete;

    // Any thread, without locks or allocation. Only while done.
    void start();
    bool done() const { return !pending.load(std::memory_order_acquire); }
    // Blocks, so never call it while playing in real time.
    void wait() const { pending.wait(true, std::memory_order_acquire); }

private:
    friend class BackgroundWorker;
    std::function<void()> work;
    std::atomic<bool> pending{false};
    std::shared_ptr<BackgroundWorker> worker;
};

}  // namespace react2ap
