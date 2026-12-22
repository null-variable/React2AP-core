#include "platform/realtime_pool.h"

#include <algorithm>
#include <mutex>
#include <semaphore>
#include <shared_mutex>
#include <thread>
#include <utility>
#include <vector>

#include "platform/denormals.h"

#if defined(__APPLE__)
#include <mach/mach.h>
#include <mach/mach_time.h>
#include <pthread.h>
#elif defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <pthread.h>
#include <sched.h>
#endif

namespace react2ap {
namespace {

// Best effort: without it the audio thread just does more of the work itself.
void raisePriority() {
#if defined(__APPLE__)
    mach_timebase_info_data_t base;
    mach_timebase_info(&base);
    const auto ticks = [&](double milliseconds) {
        return static_cast<uint32_t>(milliseconds * 1e6 * base.denom / base.numer);
    };
    thread_time_constraint_policy_data_t policy{ticks(10), ticks(2), ticks(10), TRUE};
    thread_policy_set(pthread_mach_thread_np(pthread_self()), THREAD_TIME_CONSTRAINT_POLICY,
                      reinterpret_cast<thread_policy_t>(&policy), THREAD_TIME_CONSTRAINT_POLICY_COUNT);
#elif defined(_WIN32)
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
#else
    sched_param parameters{};
    parameters.sched_priority = sched_get_priority_min(SCHED_RR);
    pthread_setschedparam(pthread_self(), SCHED_RR, &parameters);
#endif
}

}  // namespace

class RealtimePool {
public:
    // Ends with its last job, for the same reason as BackgroundWorker.
    static std::shared_ptr<RealtimePool> shared() {
        static std::mutex mutex;
        static std::weak_ptr<RealtimePool> current;
        const std::lock_guard lock(mutex);
        auto pool = current.lock();
        if (!pool) current = pool = std::make_shared<RealtimePool>();
        return pool;
    }

    RealtimePool() {
        const auto count = std::clamp(std::thread::hardware_concurrency() / 2, 1u, 4u);
        for (unsigned i = 0; i < count; ++i) threads.emplace_back([this] { loop(); });
    }

    ~RealtimePool() {
        stopping = true;
        wake.release(static_cast<std::ptrdiff_t>(threads.size()));
        for (auto& thread : threads) thread.join();
    }

    void add(RealtimeJob& job) {
        const std::lock_guard lock(mutex);
        jobs.push_back(&job);
    }

    void remove(RealtimeJob& job) {
        const std::lock_guard lock(mutex);
        std::erase(jobs, &job);
    }

    void notify() { wake.release(); }

private:
    void loop() {
        raisePriority();
        const FlushDenormals flush;
        for (;;) {
            wake.acquire();
            if (stopping) return;
            const std::shared_lock lock(mutex);
            for (auto* job : jobs) job->tryRun();
        }
    }

    std::shared_mutex mutex;  // Shared while working, so that remove waits. Never taken for audio.
    std::vector<RealtimeJob*> jobs;
    std::counting_semaphore<> wake{0};
    std::atomic<bool> stopping{false};
    std::vector<std::thread> threads;
};

RealtimeJob::RealtimeJob(std::function<void()> newWork) : work(std::move(newWork)), pool(RealtimePool::shared()) {
    pool->add(*this);
}

RealtimeJob::~RealtimeJob() { pool->remove(*this); }

void RealtimeJob::start() {
    state.store(queued, std::memory_order_release);
    pool->notify();
}

void RealtimeJob::finish() {
    if (!tryRun()) state.wait(running, std::memory_order_acquire);
}

bool RealtimeJob::tryRun() {
    int expected = queued;
    if (!state.compare_exchange_strong(expected, running, std::memory_order_acquire)) return false;
    work();
    state.store(idle, std::memory_order_release);
    state.notify_all();
    return true;
}

}  // namespace react2ap
