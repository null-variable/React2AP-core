#include "piano.h"

#include <algorithm>
#include <utility>

namespace react2ap {

Piano::Piano(const Codes& newCodes, std::function<void(const MidiBytes&)> newPlay) : codes(newCodes), play(std::move(newPlay)) {}

bool Piano::press(int code) {
    constexpr int down = 17;  // The place of Z. X is after it.
    const auto place = static_cast<int>(std::find(codes.begin(), codes.end(), code) - codes.begin());
    if (place == static_cast<int>(codes.size())) return false;
    if (place >= down) {
        octave = std::clamp(octave + (place == down ? -1 : 1), 0, 9);
        return true;
    }
    if (held.contains(code)) return true;
    const auto note = static_cast<uint8_t>(octave * 12 + place);  // At most 124.
    held[code] = note;
    play({0x90, note, 100});
    return true;
}

bool Piano::release(int code) {
    const auto found = held.find(code);
    if (found == held.end()) return false;
    play({0x80, found->second, 0});
    held.erase(found);
    return true;
}

void Piano::releaseAll() {
    for (const auto& [code, note] : held) play({0x80, note, 0});
    held.clear();
}

}  // namespace react2ap
