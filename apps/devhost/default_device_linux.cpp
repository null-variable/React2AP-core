#include <alsa/asoundlib.h>

#include "default_device.h"

namespace react2ap {

// ALSA has one name for the default device, which PipeWire and PulseAudio lead to the one the user has chosen.
// The cards are part of the result, so that the device is opened again after one has come or gone.
std::string defaultDevice(bool) {
    std::string result = "default";
    for (int card = -1; snd_card_next(&card) == 0 && card >= 0;) result += ":" + std::to_string(card);
    return result;
}

// The default device converts from any rate and does not tell its own. This is what sound servers run at.
uint32_t defaultOutputRate() { return 48000; }

}  // namespace react2ap
