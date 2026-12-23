// Carries MIDI from the screen to the audio thread, which plays each event at its time.
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "bridge/message.h"

namespace react2ap {

class MidiQueue {
public:
    MidiQueue() { pending.reserve(capacity); }

    // Message thread. The first event is for the start of the next buffer, the others follow at their
    // distance to it. Takes all of them, or none and gives false when there is no room.
    bool push(const std::vector<TimedMidi>& events) {
        const size_t from = written.load(std::memory_order_relaxed);
        if (events.size() > capacity - (from - finished.load(std::memory_order_acquire))) return false;
        for (size_t i = 0; i < events.size(); ++i)
            slots[(from + i) % capacity] = {std::max(0.0, events[i].seconds - events[0].seconds), events[i].bytes};
        written.store(from + events.size(), std::memory_order_release);
        return true;
    }

    // Audio thread, once for each buffer. Calls give(time in samples, bytes) for the events in it.
    template <typename Give>
    void take(int frames, double sampleRate, Give&& give) {
        for (const size_t to = written.load(std::memory_order_acquire); moved != to; ++moved) {
            const auto& event = slots[moved % capacity];
            constexpr double longest = 1e15;  // Still exact as an integer.
            pending.push_back({static_cast<int64_t>(std::min(std::round(event.seconds * sampleRate), longest)), event.bytes});
        }
        size_t kept = 0;
        for (auto event : pending) {
            if (event.wait < frames) {
                give(static_cast<int>(event.wait), event.bytes);
            } else {
                event.wait -= frames;
                pending[kept++] = event;
            }
        }
        finish(kept);
    }

    // Audio thread. Whether events wait for a later buffer.
    bool isWaiting() const { return !pending.empty(); }

    // Audio thread, or any while there is none.
    void clear() {
        moved = written.load(std::memory_order_acquire);
        finish(0);
    }

private:
    struct Pending {
        int64_t wait = 0;  // Samples from the start of the next buffer.
        std::array<uint8_t, 3> bytes{};
    };

    void finish(size_t kept) {
        pending.resize(kept);
        finished.store(moved - kept, std::memory_order_release);
    }

    static constexpr size_t capacity = 1024;  // A power of two, so that the counters may wrap around.
    std::array<TimedMidi, capacity> slots{};
    std::atomic<size_t> written{0}, finished{0};  // What is between them is in `slots` or `pending`.
    size_t moved = 0;                             // From `slots` to `pending`.
    std::vector<Pending> pending;
};

}  // namespace react2ap
