#include <CoreAudio/CoreAudio.h>

#include <cmath>

#include "default_device.h"

namespace react2ap {
namespace {

template <typename T>
T readProperty(AudioObjectID object, AudioObjectPropertySelector selector) {
    const AudioObjectPropertyAddress address{selector, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
    T value{};
    UInt32 size = sizeof value;
    return AudioObjectGetPropertyData(object, &address, 0, nullptr, &size, &value) == noErr ? value : T{};
}

AudioObjectID find(bool isInput) {
    return readProperty<AudioObjectID>(kAudioObjectSystemObject, isInput ? kAudioHardwarePropertyDefaultInputDevice
                                                                         : kAudioHardwarePropertyDefaultOutputDevice);
}

}  // namespace

std::string defaultDevice(bool isInput) {
    const auto device = find(isInput);
    return device == kAudioObjectUnknown ? "" : std::to_string(device);
}

uint32_t defaultOutputRate() {
    return static_cast<uint32_t>(std::lround(readProperty<Float64>(find(false), kAudioDevicePropertyNominalSampleRate)));
}

}  // namespace react2ap
