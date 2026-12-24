#include "audio.h"

#include <algorithm>
#include <array>

#include "choc/audio/io/choc_RtAudioPlayer.h"
#include "default_device.h"

namespace react2ap {
namespace {

choc::audio::io::AudioDeviceOptions optionsFor(bool withInput) {
    choc::audio::io::AudioDeviceOptions options;
    // The rate the device has. Otherwise the player would change it for the whole system.
    options.sampleRate = defaultOutputRate();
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
    output = defaultDevice(false);
    input = withInput ? defaultDevice(true) : "";
    if (output.empty()) return "There is no audio output device";
    if (withInput && input.empty()) return "There is no audio input device";
    player = std::make_unique<Player>(host, optionsFor(withInput));
    auto problem = player->device.getLastError();
    if (!problem.empty()) player.reset();
    return problem;
}

bool AudioDevice::hasChanged() const { return output != defaultDevice(false) || (!input.empty() && input != defaultDevice(true)); }

void AudioDevice::play(const MidiBytes& message) {
    if (player) player->device.addMIDIEvent("keyboard", message.data(), static_cast<uint32_t>(message.size()));
}

}  // namespace react2ap
