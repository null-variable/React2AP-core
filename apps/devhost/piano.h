// Plays notes with the keys of the computer.
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <map>

#include "host.h"

namespace react2ap {

class Piano {
public:
    // The system's codes of the keys at these places of a US keyboard: the piano's keys from C on,
    // A W S E D F T G Y H U J K O L P ; and then Z and X, which change the octave.
    using Codes = std::array<int, 19>;

    Piano(const Codes& codes, std::function<void(const MidiBytes& message)> play);

    // True when the key belongs to the piano. A key that repeats plays once.
    bool press(int code);
    // True when the key was playing a note.
    bool release(int code);
    void releaseAll();

private:
    Codes codes;
    std::function<void(const MidiBytes& message)> play;
    std::map<int, uint8_t> held;  // Notes by the key that plays them.
    int octave = 5;
};

}  // namespace react2ap
