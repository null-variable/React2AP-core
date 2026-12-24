// Audio work with a deadline, spread over a few threads that all plugin instances share. Slow work
// without a deadline belongs in BackgroundTask.
#pragma once

#include <atomic>
#include <functional>
#include <memory>

#include "platform/realtime.h"

namespace react2ap {

class RealtimePool;

class RealtimeJob {
public:
    // Not on the audio thread. The destructor waits for a running `work` to finish.
    explicit RealtimeJob(std::function<void()> work);
    ~RealtimeJob();
    RealtimeJob(const RealtimeJob&) = delete;
    RealtimeJob& operator=(const RealtimeJob&) = delete;

    // Audio thread, without locks or allocation. Only after finish.
    void start();
    // Returns once the work is done. Does it right here when no thread has begun it, so the audio
    // thread never waits for a thread that is not running.
    void finish();

private:
    friend class RealtimePool;
    enum State { idle, queued, running };
    bool tryRun() REACT2AP_REALTIME;

    std::function<void()> work;
    std::atomic<int> state{idle};
    std::shared_ptr<RealtimePool> pool;
};

}  // namespace react2ap
