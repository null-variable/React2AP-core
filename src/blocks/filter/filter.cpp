#include "dsp/filter.h"

#include "blocks/registry.h"
#include "dsp/crossfade.h"
#include "dsp/ladder.h"

namespace react2ap {
namespace {

class FilterBlock final : public Block {
public:
    explicit FilterBlock(const Settings& settings)
        : type(settings["type"]),
          frequency(settings["frequency"]),
          q(settings["q"]),
          gain(settings["gain"]),
          slope(settings["slope"]),
          model(settings["model"]),
          drive(settings["drive"]) {}

    void prepare(const PrepareInfo& info) override {
        filter.prepare(info.sampleRate);
        ladder.prepare(info.sampleRate);
        fade.prepare(info.sampleRate);
        reset();
    }

    void reset() override {
        fade.snap(wantsLadder() ? 1 : 0);
        filter.reset(shape(), values(0, false));
        ladder.reset(isSteep(), ladderValues(0, false));
    }

    void process(const ProcessArgs& args) override {
        const int channels = args.output().channelCount;
        forEachSegment(args.phase, args.frames, [&](int segment, int first, int count, int phase) {
            if (phase == 0 && !fade.active() && wantsLadder() != (fade.target() == 1)) {
                // The model that comes in has not run for a while.
                if (wantsLadder()) ladder.reset(isSteep(), ladderValues(segment, false));
                else filter.reset(shape(), values(segment, false));
                fade.request(wantsLadder() ? 1 : 0);
            }
            SegmentBuffer audio;
            for (size_t c = 0; c < static_cast<size_t>(channels); ++c)
                std::copy_n(args.inputs[0].channels[c] + first, count, audio[c].begin());
            SegmentBuffer other = audio;
            const bool toLadder = fade.target() == 1;
            if (!toLadder || fade.active())
                filter.process(toLadder ? other : audio, channels, shape(), values(segment, false),
                               values(segment, true), phase, count);
            if (toLadder || fade.active())
                ladder.process(toLadder ? audio : other, channels, isSteep(), ladderValues(segment, false),
                               ladderValues(segment, true), phase, count);
            for (size_t c = 0; c < static_cast<size_t>(channels); ++c)
                for (int i = 0; i < count; ++i) {
                    const auto at = static_cast<size_t>(i);
                    args.output().channels[c][first + i] =
                        fade.active() ? other[c][at] + (audio[c][at] - other[c][at]) * fade.progress(i) : audio[c][at];
                }
            fade.advance(count);
        });
    }

    int64_t tailSamples() const override {
        const bool isLadder = fade.target() == 1;
        const int64_t current = isLadder ? ladder.tailSamples() : filter.tailSamples();
        if (!fade.active()) return current;
        // The old model is gone after the fade, however long it would go on.
        return std::max<int64_t>(current, fade.remaining());
    }

private:
    bool wantsLadder() const {
        return model.value() == 1 && static_cast<FilterType>(static_cast<int>(type.value())) == FilterType::lowpass;
    }

    bool isSteep() const { return slope.value() >= 2; }  // From 24 dB per octave on.

    FilterShape shape() const {
        static constexpr int orders[] = {1, 2, 4, 6, 8};  // 6, 12, 24, 36 and 48 dB per octave.
        FilterShape out{static_cast<FilterType>(static_cast<int>(type.value()))};  // Same order as the options.
        if (out.type == FilterType::lowpass || out.type == FilterType::highpass)
            out.order = orders[static_cast<size_t>(slope.value())];
        return out;
    }

    static double valueOf(const Setting& s, int segment, bool atEnd) {
        return atEnd ? s.segmentEnd(segment) : s.segmentStart(segment);
    }

    FilterValues values(int segment, bool atEnd) const {
        return {valueOf(frequency, segment, atEnd), valueOf(q, segment, atEnd), valueOf(gain, segment, atEnd)};
    }

    LadderValues ladderValues(int segment, bool atEnd) const {
        return {valueOf(frequency, segment, atEnd), valueOf(q, segment, atEnd), valueOf(drive, segment, atEnd)};
    }

    const Setting& type;
    const Setting& frequency;
    const Setting& q;
    const Setting& gain;
    const Setting& slope;
    const Setting& model;
    const Setting& drive;
    Filter filter;
    Ladder ladder;
    Crossfade fade;  // From the state variable filter, 0, to the ladder, 1.
};

}  // namespace

std::unique_ptr<Block> makeFilter(const Settings& settings) { return std::make_unique<FilterBlock>(settings); }

}  // namespace react2ap
