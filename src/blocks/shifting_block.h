// The part that the blocks around a Shifter share.
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>

#include "dsp/shifter.h"
#include "engine/block.h"

namespace react2ap {

// Starts the shifter with the first audible sample and ends it after a rest counted in samples, so that the
// output does not depend on when the engine calls the block.
class ShiftingBlock : public Block {
public:
    void prepare(const PrepareInfo& info) final {
        shifter = makeShifter(info);
        reset();
    }

    void reset() final {
        sounding = false;
        quiet = 0;
    }

    void process(const ProcessArgs& args) final {
        const auto& in = args.inputs[0];
        const auto& out = args.output();
        forEachSegment(args.phase, args.frames, [&](int segment, int first, int count, int phase) {
            std::array<std::array<float, controlInterval>, 2> sound{};
            std::array<Shift, controlInterval> shifts;
            for (int i = 0; i < count; ++i) {
                const auto at = static_cast<size_t>(i);
                for (size_t c = 0; c < 2; ++c) sound[c][at] = in.channels[c][first + i];
                shifts[at] = shiftAt(segment, phase + i);
            }
            for (int i = 0; i < count;) i += processPart(sound, shifts, i, count);
            for (size_t c = 0; c < static_cast<size_t>(out.channelCount); ++c)
                std::copy_n(sound[c].begin(), count, out.channels[c] + first);
        });
    }

    int latencySamples() const final { return shifter->latencySamples(); }
    int64_t tailSamples() const final { return shifter->restSamples(); }

protected:
    virtual std::unique_ptr<Shifter> makeShifter(const PrepareInfo& info) const = 0;
    // `at` counts samples from the grid point.
    virtual Shift shiftAt(int segment, int at) const = 0;

private:
    // Handles the samples up to the next start or end of the sound. Returns their number.
    int processPart(std::array<std::array<float, controlInterval>, 2>& sound, const std::array<Shift, controlInterval>& shifts, int first, int count) {
        const auto audible = [&](int i) {
            const auto at = static_cast<size_t>(i);
            return std::max(std::fabs(sound[0][at]), std::fabs(sound[1][at])) >= silenceLevel;
        };
        int end = first;
        if (!sounding) {
            while (end < count && !audible(end)) ++end;
            for (auto& channel : sound) std::fill(channel.begin() + first, channel.begin() + end, 0.0f);
            if (end < count) {
                sounding = true;
                quiet = 0;
                shifter->reset(shifts[static_cast<size_t>(end)]);
            }
            return end - first;
        }
        while (end < count && quiet < shifter->restSamples()) {
            if (audible(end)) {
                quiet = 0;
            } else {
                // The engine does this to whole buffers, which in small ones hits single zero crossings. The
                // shifters may answer the smallest change of their input with a far larger one.
                sound[0][static_cast<size_t>(end)] = sound[1][static_cast<size_t>(end)] = 0;
                ++quiet;
            }
            ++end;
        }
        shifter->process({sound[0].data() + first, sound[1].data() + first}, shifts.data() + first, end - first);
        if (quiet >= shifter->restSamples()) sounding = false;
        return end - first;
    }

    std::unique_ptr<Shifter> shifter;
    bool sounding = false;
    int64_t quiet = 0;  // Samples since the last one above silence.
};

}  // namespace react2ap
