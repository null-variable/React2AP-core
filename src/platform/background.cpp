#include "platform/background.h"

#include <mutex>
#include <semaphore>
#include <thread>
#include <utility>
#include <vector>

namespace react2ap {

class BackgroundWorker {
public:
    // Ends with its last task instead of with the process, because joining a thread while a plugin
    // binary is being unloaded can deadlock.
    static std::shared_ptr<BackgroundWorker> shared() {
        static std::mutex mutex;
        static std::weak_ptr<BackgroundWorker> current;
        const std::lock_guard lock(mutex);
        auto worker = current.lock();
        if (!worker) current = worker = std::make_shared<BackgroundWorker>();
        return worker;
    }

    BackgroundWorker() : thread([this] { loop(); }) {}

    ~BackgroundWorker() {
        stopping = true;
        wake.release();
        thread.join();
    }

    void add(BackgroundTask& task) {
        const std::lock_guard lock(mutex);
        tasks.push_back(&task);
    }

    void remove(BackgroundTask& task) {
        const std::lock_guard lock(mutex);
        std::erase(tasks, &task);
    }

    void notify() { wake.release(); }

private:
    void loop() {
        for (;;) {
            wake.acquire();
            if (stopping) return;
            const std::lock_guard lock(mutex);
            for (auto* task : tasks) {
                if (task->done()) continue;
                task->work();
                task->pending.store(false, std::memory_order_release);
                task->pending.notify_all();
            }
        }
    }

    std::mutex mutex;  // Held while working, so that remove waits. The audio thread never takes it.
    std::vector<BackgroundTask*> tasks;
    std::counting_semaphore<> wake{0};
    std::atomic<bool> stopping{false};
    std::thread thread;
};

BackgroundTask::BackgroundTask(std::function<void()> newWork)
    : work(std::move(newWork)), worker(BackgroundWorker::shared()) {
    worker->add(*this);
}

BackgroundTask::~BackgroundTask() { worker->remove(*this); }

void BackgroundTask::start() {
    pending.store(true, std::memory_order_release);
    worker->notify();
}

}  // namespace react2ap
