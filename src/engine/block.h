// What a DSP block sees of the engine: its settings, its buffers and its lifecycle.
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

#include "engine/catalog.h"

namespace react2ap {

struct ResourceSlot;
class MidiOutput;
class StreamSource;

// Values only change on a grid of 16 samples counted from activation, never from the start of a
// buffer. That keeps the output independent of the host's buffer size.
inline constexpr int controlInterval = 16;

// Signals below -120 dBFS count as silence.
inline constexpr float silenceLevel = 1e-6f;

inline constexpr int64_t infiniteTail = std::numeric_limits<int64_t>::max();

// One setting during one process call. Only float settings move; bool, choice and int settings hold
// one value for the whole call. choice values are option indices.
struct Setting {
    std::vector<double> points{0.0};  // While moving: the value at each grid point around the call.
    bool moving = false;
    double maximum = 0;  // The largest value it can take, for sizing buffers.
    std::vector<double> table;  // Only for table settings, which are constant.
    const ResourceSlot* resource = nullptr;  // Only for resource settings. Outlives the block.
    double quarterNotes = 0;  // Above 0 while the value follows the tempo and nothing modulates it.

    double value() const { return points[0]; }
    double segmentStart(int segment) const { return points[moving ? static_cast<size_t>(segment) : 0]; }
    double segmentEnd(int segment) const { return points[moving ? static_cast<size_t>(segment) + 1 : 0]; }
};

// The settings of one node. References stay valid for the life of the object, also when it is moved.
class Settings {
public:
    explicit Settings(const BlockSpec& blockSpec) : spec(&blockSpec), values(blockSpec.settings.size()) {}

    Setting& operator[](std::string_view name) { return values[indexOf(name)]; }
    const Setting& operator[](std::string_view name) const { return values[indexOf(name)]; }

private:
    size_t indexOf(std::string_view name) const {
        return static_cast<size_t>(spec->findSetting(name) - spec->settings.data());
    }

    const BlockSpec* spec;
    std::vector<Setting> values;
};

// In a mono view both channel pointers are the same, so reading two channels always works.
struct AudioView {
    std::array<const float*, 2> channels{};
    int channelCount = 1;
    bool silent = true;
};

struct OutputView {
    std::array<float*, 2> channels{};
    int channelCount = 1;
};

// One short MIDI message.
struct MidiEvent {
    int time = 0;  // In samples from the start of the buffer.
    std::array<uint8_t, 3> bytes{};
    size_t bus = 0;  // Among the MIDI buses of its direction. Only counts at the host's side.
};

// The most MIDI events the engine takes in one buffer.
inline constexpr size_t maxMidiEvents = 1024;

// Keeps the order of time, and of arrival at the same time. Never allocates: without room the event is
// dropped.
inline void insertInOrder(std::vector<MidiEvent>& events, const MidiEvent& event) {
    if (events.size() == events.capacity()) return;
    const auto place = std::upper_bound(events.begin(), events.end(), event.time,
                                        [](int time, const MidiEvent& other) { return time < other.time; });
    events.insert(place, event);
}

// The note that one voice plays, for the blocks inside that voice. Changes only between their calls.
struct Voice {
    double velocity = 0;
    double releaseVelocity = 0;
    double gate = 0;
    double pressure = 0;
    double timbre = 0;
    double random = 0;
    uint64_t order = 0;  // Counts the starts of all voices, so no two starts share one.
    int key = 60;        // Of the last note-on, as in MIDI. A legato note keeps the one before.
    uint64_t notes = 0;  // Counts the note-ons of this voice, also those that go on without a restart.
    std::vector<MidiEvent> midi;  // Their times count from the start of the engine's chunk.
    // In semitones, as MIDI counts them, at the grid points of the host's sample rate around the call.
    std::vector<double> pitch{60.0, 60.0};
    int pitchStart = 0;  // Where the first of them lies, in samples from the grid point at or before the chunk.

    // `position` counts from that grid point too, in samples of a scope that runs `factor` times faster.
    double pitchAt(int position, int factor) const {
        const int step = controlInterval * factor;
        const int distance = position - pitchStart * factor;
        const auto index = static_cast<size_t>(distance / step);
        const int rest = distance % step;
        if (rest == 0) return pitch[index];
        return pitch[index] + (pitch[index + 1] - pitch[index]) * rest / step;
    }
};

// The nodes inside a structure block such as oversample or feedback. The block prepares, resets and
// runs them.
class SubgraphRunner {
public:
    virtual ~SubgraphRunner() = default;

    // The sample rate is a whole multiple of the block's own. A block that feeds the output back to
    // the input passes the delay of that loop, and delays inside get shorter by it where they can.
    virtual void prepare(double sampleRate, int maxFrames, int channels, int loopDelay) = 0;
    virtual void reset() = 0;
    // Like reset, and starts the modulation sources inside anew.
    virtual void restart() = 0;
    // Before prepare: the voice that the nodes inside belong to. Outlives their use.
    virtual void setVoice(const Voice* voice) = 0;
    // Whether an envelope inside is in use, which then decides how a released note ends.
    virtual bool hasEnvelope() const = 0;
    // Whether a block inside plays its sound to the end although the note was released.
    virtual bool playsOn() const = 0;
    // `start` is ProcessArgs::start in samples of the subgraph. The result has as many channels as
    // prepared and lasts until the next call.
    virtual AudioView process(const AudioView& input, int start, int frames) = 0;
    // Below 0 when the output is early because a delay inside was shortened.
    virtual int latencySamples() const = 0;
    virtual int64_t tailSamples() = 0;
};

struct PrepareInfo {
    double sampleRate = 48000;
    int maxFrames = 0;
    int inputChannels = 1;  // Of the first audio input.
    int outputChannels = 1;
    SubgraphRunner* subgraph = nullptr;  // Only for structure blocks. Outlives the block.
    bool hasSidechain = false;  // Whether anything is connected to the second audio input.
    std::span<SubgraphRunner* const> voices = {};  // Only for the voices block: one copy for each voice.
    const Voice* voice = nullptr;  // Only inside a voice. Outlives the block's use.
};

struct ProcessArgs {
    std::span<const AudioView> inputs;  // The audio input ports in catalog order.
    // The audio output ports in catalog order. The first may be the same memory as inputs[0] when the
    // channel counts match.
    std::span<const OutputView> outputs;
    int frames = 0;
    int phase = 0;  // Samples since the last grid point.
    int start = 0;  // Samples since the start of the engine's chunk. Above 0 only inside subgraphs.
    int64_t position = 0;  // Samples since activation at the first sample, also counting calls that were skipped.
    bool offline = false;  // Rendering, not playing: waiting for background work is fine.
    std::optional<double> beat = std::nullopt;  // The song position at the first sample. Empty while the host is stopped.
    double beatsPerSample = 0;
    // Only for modulation sources that listen to audio, while something uses their value. For each
    // segment that starts at a grid point, process puts the value from the signal before it here.
    double* heard = nullptr;
    std::span<const MidiEvent> midi = {};  // Only for blocks without an audio input. Counts from the first sample.
    const Setting* pitch = nullptr;  // Only inside a voice: its pitch in semitones.
    MidiOutput* midiOutput = nullptr;  // Only for MIDI blocks, which put everything they send here.
    bool bypassed = false;  // Only for MIDI blocks, which also run while bypassed.

    const OutputView& output() const { return outputs[0]; }
};

// A grid point at which a modulation source gives its value.
struct ModPoint {
    int index = 0;        // Among the points of the settings.
    int64_t steps = 0;    // Grid points since the last value. 0 at the start, above 1 after a pause.
    double interval = 0;  // Seconds between grid points.
    std::optional<double> beat = std::nullopt;  // The song position. Empty while the host is stopped.
    double pitch = 60;    // Of the voice, in semitones. Only counts inside one.
};

class Block {
public:
    virtual ~Block() = default;

    // Allocates everything process needs. Settings already hold their starting values.
    virtual void prepare(const PrepareInfo& info) = 0;
    // Clears audio state and jumps to the current settings. Runs on the audio thread.
    virtual void reset() = 0;
    virtual void process(const ProcessArgs& args) = 0;

    // Fixed between activations.
    virtual int latencySamples() const { return 0; }
    // How long the output stays above silence once the input is silent, latency not included. May be
    // infiniteTail.
    virtual int64_t tailSamples() const { return 0; }
    // Whether a block with an endless tail holds sound that may come back after a silence of any length.
    virtual bool holdsSound() const { return false; }
    // False while an input has no effect on the output. The engine then skips what feeds it.
    virtual bool usesInput(size_t /*port*/) const { return true; }
    // True while the answer of usesInput may change without a setting changing.
    virtual bool isSwitching() const { return false; }

    // Only for blocks without an audio input: whether they stay silent until the next MIDI event.
    virtual bool isResting() const { return false; }
    // Only for sound sources: whether the sound goes on to its own end after the note was released. Also
    // true for a note that process has not seen yet.
    virtual bool playsOn() const { return false; }

    // Whether the block only listens. The engine then hands its input on without a copy, and process
    // writes no output.
    virtual bool passesInput() const { return false; }
    // Takes the place of process while the engine skips the block, because of silence or a bypass.
    virtual void sleep(bool /*bypassed*/) {}
    // Only for modulation sources with a MIDI input: an event that counts from the next modValue call on.
    virtual void receive(const MidiEvent& /*event*/) {}
    // Only for modulation sources: the value at a grid point. Called once for each point, in order.
    // Those that listen to audio give the value from everything they have heard.
    virtual double modValue(const ModPoint& /*point*/) { return 0; }
    // Whether a source only changes when one of its settings does.
    virtual bool holdsStill() const { return false; }
    // The analysis data for the screen, if there is any. Lives as long as the block.
    virtual StreamSource* stream() { return nullptr; }
};

// Calls f(segment, first, count, phase) for each stretch between grid points. `first` is the index
// in the buffer and `phase` the distance from the grid point the segment starts at.
template <typename F>
void forEachSegment(int phase, int frames, F&& f) {
    int segment = 0;
    for (int first = 0; first < frames; ++segment) {
        const int count = std::min(controlInterval - phase, frames - first);
        f(segment, first, count, phase);
        first += count;
        phase = 0;
    }
}

}  // namespace react2ap
