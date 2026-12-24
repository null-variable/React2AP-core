// Runs a plugin the way a DAW does. Knows nothing of windows and audio devices.
#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <vector>

#include "bridge/screen.h"
#include "clap/clap.h"
#include "engine/graph.h"
#include "resources/impulse.h"

namespace react2ap {

// What the plugin's main input gets.
enum class Signal { silence, sine, noise, file, device };

using MidiBytes = std::array<uint8_t, 3>;

// Everything but process() and setSampleRate() belongs to the main thread.
class DevHost {
public:
    // `resize` is called when the plugin wants its window to have another size. False refuses. `format` is
    // what the plugin's screen is told it runs as.
    explicit DevHost(std::function<bool(ScreenSize size)> resize, std::string format = "devhost");
    ~DevHost();

    // Loads the plugin in `folder`, which has graph.json and the files that belong to it. It takes over
    // the state of the one before when both have the same id. That one is gone afterwards, with its
    // window. When something is wrong with the new one, the result says what, and the old one stays.
    std::vector<GraphError> load(const std::filesystem::path& folder);
    // Null before the first load.
    const clap_plugin_t* plugin() const;
    const PluginInfo& info() const;
    bool takesMidi() const;
    // What the plugin saves. Empty when it cannot. Both need a plugin.
    std::vector<std::byte> state() const;
    // False when the plugin does not take it. It then stays as it was.
    bool setState(std::span<const std::byte> bytes);

    // Any thread. Silent until update() has prepared the plugin for the rate.
    void setSampleRate(double rate);
    // Does what the plugin has asked for since the last time. Call it many times a second.
    void update();

    void setSignal(Signal next) { signal = next; }
    // Repeats the first minute of a file and switches to it. False, with the reason, when it cannot be read.
    bool setFile(const std::filesystem::path& file, std::string& message);

    void setPlaying(bool on) { playing = on; }  // Stopping goes back to the start.
    void setTempo(double beatsPerMinute) { tempo = beatsPerMinute; }

    // Audio thread. The channels of the device, null when it does not have them. `midi` is played at the
    // start.
    void process(const std::array<const float*, 2>& input, const std::array<float*, 2>& output, uint32_t frames,
                 std::span<const MidiBytes> midi);

private:
    struct Instance;
    using Channels = std::array<std::vector<float>, 2>;

    void prepare(Instance& instance) const;
    void fitFile();
    void fillInput(const std::array<const float*, 2>& input, uint32_t start, uint32_t frames);
    clap_event_transport_t transportNow() const;

    std::function<bool(ScreenSize size)> resize;
    const std::string format;
    std::mutex audio;  // Whoever changes what process() uses holds it. process() is silent instead of waiting.
    std::unique_ptr<Instance> instance;
    std::shared_ptr<const Impulse> file;
    Channels loop;  // The file at the sample rate.

    std::atomic<double> wantedRate{0};
    double sampleRate = 0;  // What the plugin is prepared for. 0 before there is a device.
    std::atomic<Signal> signal{Signal::silence};
    std::atomic<bool> playing{false};
    std::atomic<double> tempo{120};

    // Audio thread.
    std::array<std::array<float, 512>, 2> source{};
    double phase = 0;
    uint32_t noise = 1;
    size_t loopPosition = 0;
    bool isPlaying = false;
    double beats = 0, seconds = 0;
};

}  // namespace react2ap
