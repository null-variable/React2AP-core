// Musical scales as sets of notes.
#pragma once

#include <array>
#include <initializer_list>

namespace react2ap {

// One bit for each semitone above the root.
constexpr unsigned scaleOf(std::initializer_list<int> notes) {
    unsigned bits = 0;
    for (const int note : notes) bits |= 1u << note;
    return bits;
}

inline constexpr unsigned chromaticScale = 0xfff;

// In the order of the catalog.
inline constexpr std::array scales{
    scaleOf({0, 2, 4, 5, 7, 9, 11}),  // major
    scaleOf({0, 2, 3, 5, 7, 8, 10}),  // minor
    scaleOf({0, 2, 3, 5, 7, 8, 11}),  // harmonicMinor
    scaleOf({0, 2, 3, 5, 7, 9, 11}),  // melodicMinor
    scaleOf({0, 2, 3, 5, 7, 9, 10}),  // dorian
    scaleOf({0, 1, 3, 5, 7, 8, 10}),  // phrygian
    scaleOf({0, 2, 4, 6, 7, 9, 11}),  // lydian
    scaleOf({0, 2, 4, 5, 7, 9, 10}),  // mixolydian
    scaleOf({0, 1, 3, 5, 6, 8, 10}),  // locrian
    scaleOf({0, 2, 4, 7, 9}),         // majorPentatonic
    scaleOf({0, 3, 5, 7, 10}),        // minorPentatonic
    scaleOf({0, 3, 5, 6, 7, 10}),     // blues
    scaleOf({0, 2, 4, 6, 8, 10}),     // wholeTone
};

// The same scale with one bit for each semitone above C. `root` is 0 to 11.
constexpr unsigned rootedAt(unsigned scale, int root) { return (scale << root | scale >> (12 - root)) & 0xfffu; }

// `key` is a MIDI note, which may lie below 0. `scale` counts from C.
constexpr bool isInScale(unsigned scale, int key) { return (scale >> ((key % 12 + 12) % 12) & 1u) != 0; }

}  // namespace react2ap
