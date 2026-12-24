// Collects the MIDI that a block sends, and knows which of its notes still sound.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <span>
#include <vector>

#include "engine/block.h"

namespace react2ap {

// Every note-on gets exactly one note-off. There is always room left for the note-offs of the notes that
// sound; without room for more, other events are dropped.
class MidiOutput {
public:
    // The most events in one buffer of the host. More than twice the notes that can sound at once.
    static constexpr size_t capacity = 4096 + 1024;

    MidiOutput() { sent.reserve(capacity); }

    // Forgets the notes that sound.
    void reset() {
        counts.fill(0);
        sounding = 0;
        sent.clear();
    }
    void beginBuffer() { used = 0; }
    void beginChunk() { sent.clear(); }

    // In time order, as long as the calls below are.
    std::span<const MidiEvent> events() const { return sent; }

    // A note that sounds already ends first, and then lasts until each of its starts has had its end.
    // Returns false when the note was dropped, which then must not be ended.
    bool start(int time, int channel, int key, int velocity) {
        auto& count = counts[indexOf(channel, key)];
        const bool isNew = count == 0;
        if (used + sounding + 2 > capacity || count == std::numeric_limits<uint16_t>::max()) return false;
        if (isNew) ++sounding;
        else send(time, 0x80 | channel, key, 0);
        ++count;
        send(time, 0x90 | channel, key, velocity);
        return true;
    }

    void end(int time, int channel, int key, int velocity) {
        auto& count = counts[indexOf(channel, key)];
        if (count == 0 || --count > 0) return;
        --sounding;
        send(time, 0x80 | channel, key, velocity);
    }

    void endAll(int time) {
        if (sounding == 0) return;
        for (int channel = 0; channel < 16; ++channel)
            for (int key = 0; key < 128; ++key) {
                auto& count = counts[indexOf(channel, key)];
                if (count == 0) continue;
                count = 1;
                end(time, channel, key, 0);
            }
    }

    // For everything but notes.
    void pass(const MidiEvent& event) {
        if (used + sounding + 1 > capacity) return;
        ++used;
        sent.push_back({event.time, event.bytes});
    }

private:
    static size_t indexOf(int channel, int key) { return static_cast<size_t>(channel * 128 + key); }

    void send(int time, int status, int key, int velocity) {
        ++used;
        sent.push_back({time, {static_cast<uint8_t>(status), static_cast<uint8_t>(key), static_cast<uint8_t>(velocity)}});
    }

    std::vector<MidiEvent> sent;  // In this chunk.
    std::array<uint16_t, 16 * 128> counts{};  // The starts of each note that have not ended.
    size_t sounding = 0;  // Notes with a count.
    size_t used = 0;      // Events in this buffer.
};

}  // namespace react2ap
