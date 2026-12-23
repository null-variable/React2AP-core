// Keeps track of the notes that are down, for the blocks that listen to MIDI.
#pragma once

#include <algorithm>
#include <array>
#include <bitset>
#include <cstddef>
#include <cstdint>

#include "engine/block.h"

namespace react2ap {

class HeldNotes {
public:
    void reset() { held = {}; }

    // Returns whether the event starts a note.
    bool receive(const MidiEvent& event) {
        const int kind = event.bytes[0] & 0xF0;
        auto& notes = held[event.bytes[0] & 0x0F];
        const size_t key = event.bytes[1] & 0x7F;
        if (kind == 0x90 && event.bytes[2] > 0) {
            notes.set(key);
            return true;
        }
        if (kind == 0x80 || kind == 0x90) notes.reset(key);
        // All sound off, and all notes off with the mode messages that imply it.
        if (kind == 0xB0 && (key == 120 || key >= 123)) notes.reset();
        return false;
    }

    // `channel` counts from 1. 0 stands for all channels.
    bool any(int channel = 0) const {
        if (channel > 0) return held[static_cast<size_t>(channel) - 1].any();
        return std::any_of(held.begin(), held.end(), [](const auto& notes) { return notes.any(); });
    }

private:
    std::array<std::bitset<128>, 16> held;
};

}  // namespace react2ap
