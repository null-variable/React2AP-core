// Hands large read-only objects to the audio thread, which never waits for them and never frees them.
#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

namespace react2ap {

template <typename T>
class SharedSlot {
public:
    // Not for the audio thread. Null empties the slot.
    void set(std::shared_ptr<const T> value) {
        const std::lock_guard lock(setting);
        if (value) kept.push_back(value);
        while (busy.test_and_set(std::memory_order_acquire)) std::this_thread::yield();
        current.swap(value);
        changes.fetch_add(1, std::memory_order_release);
        busy.clear(std::memory_order_release);
        value.reset();
        // Nobody can get an earlier object any more, so one that only this list holds is out of use.
        std::erase_if(kept, [](const auto& object) { return object.use_count() == 1; });
    }

    // Not for the audio thread.
    std::shared_ptr<const T> get() const {
        while (busy.test_and_set(std::memory_order_acquire)) std::this_thread::yield();
        auto value = current;
        busy.clear(std::memory_order_release);
        return value;
    }

    // Any thread. Goes up with every change.
    uint32_t version() const { return changes.load(std::memory_order_acquire); }

    // For the audio thread. False while another thread uses the slot, so try again later. What `value`
    // held before is not freed here, as long as it came from this slot.
    bool tryGet(std::shared_ptr<const T>& value, uint32_t& version) const {
        if (busy.test_and_set(std::memory_order_acquire)) return false;
        value = current;
        version = changes.load(std::memory_order_relaxed);
        busy.clear(std::memory_order_release);
        return true;
    }

private:
    std::mutex setting;
    std::vector<std::shared_ptr<const T>> kept;  // Every object that may still be in use.
    mutable std::atomic_flag busy;  // Only held for a few instructions.
    std::shared_ptr<const T> current;
    std::atomic<uint32_t> changes{0};
};

}  // namespace react2ap
