// The system's default audio devices and all MIDI inputs, playing a DevHost. Main thread only.
#pragma once

#include <cstdint>
#include <memory>
#include <string>

#include "host.h"

namespace react2ap {

class AudioDevice {
public:
    explicit AudioDevice(DevHost& host);
    ~AudioDevice();

    // Opens the devices that are the default now. The input only when it is needed, because the system
    // asks the user for permission. Returns what went wrong, or nothing.
    std::string open(bool withInput);
    // Whether the user has chosen other default devices since open().
    bool hasChanged() const;
    // Plays a message as if it came from a MIDI device.
    void play(const MidiBytes& message);

private:
    struct Player;

    DevHost& host;
    std::unique_ptr<Player> player;
    uint32_t output = 0, input = 0;  // The devices at the last open(). 0 for none.
};

}  // namespace react2ap
