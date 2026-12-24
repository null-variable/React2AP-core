// What the MIDI blocks share: which notes each key made, and the bypass.
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

#include "engine/block.h"
#include "engine/midi_output.h"

namespace react2ap {

// Hands the events to the block in time order. Everything but notes passes unchanged.
class MidiBlock : public Block {
public:
    void prepare(const PrepareInfo& info) override {
        sampleRate = info.sampleRate;
        presses.reserve(maxMidiEvents);
        reset();
    }

    void reset() override {
        presses.clear();
        bypassed = false;
    }

    void process(const ProcessArgs& newArgs) final {
        args = &newArgs;
        output = newArgs.midiOutput;
        if (newArgs.bypassed && !bypassed) {
            output->endAll(0);
            presses.clear();
            forget();
        }
        bypassed = newArgs.bypassed;
        begin();
        for (const auto& event : newArgs.midi) {
            playUntil(event.time);
            handle(event);
        }
        playUntil(newArgs.frames);
        finish();
    }

    // Stays awake while notes sound, so that a bypass ends them in time.
    bool isResting() const override { return presses.empty(); }

protected:
    // A key that is down, and the notes that it made.
    struct Press {
        uint64_t id = 0;
        int channel = 0;
        int key = 0;
        std::array<uint8_t, 8> notes{};
        size_t count = 0;
    };

    virtual void noteOn(int time, int channel, int key, int velocity) = 0;
    // A key without a press was released.
    virtual void keyUp(int /*time*/, int /*channel*/, int /*key*/) {}
    // The notes of a channel have to end, those without a press too.
    virtual void endChannel(int /*time*/, int /*channel*/) {}
    // A press ended, so nothing may be added to it.
    virtual void pressEnded(uint64_t /*id*/) {}
    // All notes were ended.
    virtual void forget() {}
    // Around the events of each call.
    virtual void begin() {}
    virtual void finish() {}
    // Plays what the block does by itself before `time`.
    virtual void playUntil(int /*time*/) {}

    // Null without room, and then the key has to be ignored. Valid until the next event.
    Press* open(int channel, int key) {
        if (presses.size() == presses.capacity()) return nullptr;
        return &presses.emplace_back(Press{.id = ++lastId, .channel = channel, .key = key});
    }

    Press* findPress(uint64_t id) {
        const auto found = std::find_if(presses.begin(), presses.end(), [&](const Press& press) { return press.id == id; });
        return found == presses.end() ? nullptr : &*found;
    }

    // Drops notes outside the range of MIDI.
    void play(Press& press, int time, int key, int velocity) {
        if (key < 0 || key > 127 || press.count == press.notes.size()) return;
        if (output->start(time, press.channel, key, velocity)) press.notes[press.count++] = static_cast<uint8_t>(key);
    }

    // For Setting::segmentStart.
    int segmentAt(int time) const { return (args->phase + time) / controlInterval; }

    const ProcessArgs* args = nullptr;  // Only during a call.
    MidiOutput* output = nullptr;
    double sampleRate = 48000;

private:
    void handle(const MidiEvent& event) {
        const int channel = event.bytes[0] & 0x0F;
        const int first = event.bytes[1] & 0x7F;
        const int second = event.bytes[2] & 0x7F;
        const int kind = event.bytes[0] & 0xF0;
        if (kind == 0x90 && second > 0) {
            if (!bypassed) return noteOn(event.time, channel, first, second);
            if (auto* press = open(channel, first)) play(*press, event.time, first, second);
            return;
        }
        if (kind == 0x80 || kind == 0x90) return noteOff(event.time, channel, first, second);
        // All sound off, and all notes off with the mode messages that imply it.
        if (kind == 0xB0 && (first == 120 || first >= 123)) {
            for (size_t i = presses.size(); i-- > 0;)
                if (presses[i].channel == channel) endPress(i, event.time, 0);
            endChannel(event.time, channel);
        }
        output->pass(event);
    }

    void noteOff(int time, int channel, int key, int velocity) {
        const auto found = std::find_if(presses.begin(), presses.end(), [&](const Press& press) {
            return press.channel == channel && press.key == key;
        });
        if (found == presses.end()) return keyUp(time, channel, key);
        endPress(static_cast<size_t>(found - presses.begin()), time, velocity);
    }

    void endPress(size_t index, int time, int velocity) {
        const Press press = presses[index];
        presses.erase(presses.begin() + static_cast<std::ptrdiff_t>(index));
        for (size_t i = 0; i < press.count; ++i) output->end(time, press.channel, press.notes[i], velocity);
        pressEnded(press.id);
    }

    std::vector<Press> presses;  // In the order they came.
    uint64_t lastId = 0;
    bool bypassed = false;
};

}  // namespace react2ap
