// Passes data from the audio thread to one reader without locks or waiting.
#pragma once

#include <atomic>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <memory>

namespace react2ap {

// Holds one value until the reader takes it. While it is full the writer keeps collecting, so
// nothing gets lost.
template <typename T>
class Mailbox {
public:
    // Writer. False while the last value is still there.
    bool post(const T& value) {
        if (full.load(std::memory_order_acquire)) return false;
        slot = value;
        full.store(true, std::memory_order_release);
        return true;
    }

    // Reader. False when there is nothing new.
    bool take(T& value) {
        if (!full.load(std::memory_order_acquire)) return false;
        value = slot;
        full.store(false, std::memory_order_release);
        return true;
    }

private:
    T slot{};
    std::atomic<bool> full{false};
};

// Holds the newest value only. The reader can look at it again until there is a newer one.
template <typename T>
class Latest {
public:
    // Writer.
    void write(const T& value) {
        slots[writing] = value;
        writing = between.exchange(writing | isNew, std::memory_order_acq_rel) & ~isNew;
    }

    // Reader. Stays valid until the next call.
    const T& read() {
        if (between.load(std::memory_order_relaxed) & isNew)
            reading = between.exchange(reading, std::memory_order_acq_rel) & ~isNew;
        return slots[reading];
    }

private:
    static constexpr unsigned isNew = 4;
    T slots[3]{};
    unsigned writing = 0, reading = 1;
    std::atomic<unsigned> between{2};
};

// Keeps the newest values and overwrites the oldest. Positions count all values ever written.
template <typename T>
class Ring {
public:
    // Room for `length` values that stay readable while up to `writeSize` more come in.
    void prepare(size_t length, size_t writeSize) {
        capacity = std::bit_ceil(length + 2 * writeSize);
        values = std::make_unique<std::atomic<T>[]>(capacity);
        claimed.store(0, std::memory_order_relaxed);
        end.store(0, std::memory_order_relaxed);
    }

    // Writer. valueAt(i) gives the values in order. `count` is at most the `writeSize` prepared.
    template <typename F>
    void write(size_t count, F&& valueAt) {
        const uint64_t from = end.load(std::memory_order_relaxed);
        claimed.store(from + count, std::memory_order_relaxed);
        // Releasing each value shows the claim to a reader that comes across an overwritten one.
        for (size_t i = 0; i < count; ++i)
            values[(from + i) & (capacity - 1)].store(valueAt(i), std::memory_order_release);
        end.store(from + count, std::memory_order_release);
    }

    // Reader.
    uint64_t written() const { return end.load(std::memory_order_acquire); }
    T at(uint64_t position) const { return values[position & (capacity - 1)].load(std::memory_order_acquire); }
    // Whether everything read from `position` on was right. Ask after reading.
    bool stillHolds(uint64_t position) const {
        return claimed.load(std::memory_order_relaxed) <= position + capacity;
    }
    uint64_t oldest() const {
        const uint64_t newest = claimed.load(std::memory_order_relaxed);
        return newest > capacity ? newest - capacity : 0;
    }

private:
    std::unique_ptr<std::atomic<T>[]> values;
    size_t capacity = 1;
    std::atomic<uint64_t> claimed{0}, end{0};
};

}  // namespace react2ap
