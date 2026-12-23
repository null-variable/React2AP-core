#include "audio.h"

#include <CoreAudio/CoreAudio.h>

#include <algorithm>
#include <array>
#include <cmath>

#include "choc/audio/io/choc_RtAudioPlayer.h"

namespace react2ap {
namespace {

template <typename T>
T readProperty(AudioObjectID object, AudioObjectPropertySelector selector) {
    const AudioObjectPropertyAddress address{selector, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain};
    T value{};
    UInt32 size = sizeof value;
    return AudioObjectGetPropertyData(object, &address, 0, nullptr, &size, &value) == noErr ? value : T{};
}

uint32_t defaultOutput() { return readProperty<AudioObjectID>(kAudioObjectSystemObject, kAudioHardwarePropertyDefaultOutputDevice); }
uint32_t defaultInput() { return readProperty<AudioObjectID>(kAudioObjectSystemObject, kAudioHardwarePropertyDefaultInputDevice); }

choc::audio::io::AudioDeviceOptions optionsFor(uint32_t output, bool withInput) {
    choc::audio::io::AudioDeviceOptions options;
    // The rate the device has. Otherwise the player would change it for the whole system.
    options.sampleRate = static_cast<uint32_t>(std::lround(readProperty<Float64>(output, kAudioDevicePropertyNominalSampleRate)));
    options.inputChannelCount = withInput ? 2 : 0;
    options.shouldOpenMIDIOutput = [](const std::string&) { return false; };
    options.midiClientName = "React2AP";
    return options;
}

}  // namespace

struct AudioDevice::Player final : choc::audio::io::AudioMIDICallback {
    Player(DevHost& newHost, const choc::audio::io::AudioDeviceOptions& options) : host(newHost), device(options) {
        if (device.getLastError().empty()) device.addCallback(*this);
    }
    ~Player() override { device.removeCallback(*this); }

    void sampleRateChanged(double rate) override { host.setSampleRate(rate); }
    void startBlock() override {}
    void endBlock() override {}

    void processSubBlock(const choc::audio::AudioMIDIBlockDispatcher::Block& block, bool) override {
        std::array<const float*, 2> in{};
        std::array<float*, 2> out{};
        for (uint32_t c = 0; c < std::min(2u, block.audioInput.getNumChannels()); ++c) in[c] = block.audioInput.getChannel(c).data.data;
        for (uint32_t c = 0; c < std::min(2u, block.audioOutput.getNumChannels()); ++c) out[c] = block.audioOutput.getChannel(c).data.data;

        size_t count = 0;
        for (const auto& event : block.midiMessages) {
            const auto length = event.message.length();
            if (length == 0 || length > 3 || count == midi.size()) continue;  // No system exclusive.
            midi[count] = {};
            std::copy_n(static_cast<const uint8_t*>(event.message.data()), length, midi[count].begin());
            ++count;
        }
        host.process(in, out, block.audioOutput.getNumFrames(), std::span(midi).first(count));
    }

    DevHost& host;
    std::array<MidiBytes, 256> midi{};
    choc::audio::io::RtAudioMIDIPlayer device;
};

AudioDevice::AudioDevice(DevHost& newHost) : host(newHost) {}
AudioDevice::~AudioDevice() = default;

std::string AudioDevice::open(bool withInput) {
    player.reset();
    output = defaultOutput();
    input = withInput ? defaultInput() : 0;
    if (output == 0) return "There is no audio output device";
    if (withInput && input == 0) return "There is no audio input device";
    player = std::make_unique<Player>(host, optionsFor(output, withInput));
    auto problem = player->device.getLastError();
    if (!problem.empty()) player.reset();
    return problem;
}

bool AudioDevice::hasChanged() const { return output != defaultOutput() || (input != 0 && input != defaultInput()); }

void AudioDevice::play(const MidiBytes& message) {
    if (player) player->device.addMIDIEvent("keyboard", message.data(), static_cast<uint32_t>(message.size()));
}

}  // namespace react2ap
