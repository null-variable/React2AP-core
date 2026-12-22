// The gain reduction stream of the dynamics blocks.
#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cstddef>

#include "engine/stream.h"
#include "platform/handoff.h"

namespace react2ap {

class ReductionStream final : public StreamSource {
public:
    void prepare(int channelCount) {
        channels = channelCount;
        reset();
    }

    // ---- Audio thread

    void reset() { strongest = {}; }

    // The lowest gain of each channel in a stretch of sound, in dB. Boosts count as no reduction.
    void add(const std::array<float, 2>& lowestGain) {
        for (size_t c = 0; c < 2; ++c) strongest[c] = std::max(strongest[c], -lowestGain[c]);
    }

    // Once for each process call.
    void publish() {
        if (!isActive() || box.post(strongest)) strongest = {};
    }

    // What the block does to silence, which it sleeps through.
    void setResting(float reduction) { resting.store(reduction, std::memory_order_relaxed); }

private:
    void restart() override {
        std::array<float, 2> old;
        box.take(old);
    }

    News read(StreamData& out) override {
        std::array<float, 2> reduction;
        if (!box.take(reduction)) return News::none;
        out = ReductionData{channels, reduction};
        return News::ready;
    }

    bool readSilence(double, StreamData& out) override {
        const float reduction = resting.load(std::memory_order_relaxed);
        out = ReductionData{channels, {reduction, reduction}};
        return true;
    }

    int channels = 1;
    std::array<float, 2> strongest{};
    Mailbox<std::array<float, 2>> box;
    std::atomic<float> resting{0};
};

}  // namespace react2ap
