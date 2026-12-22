#include <algorithm>
#include <cmath>
#include <memory>
#include <string>
#include <vector>

#include "blocks/eq/linear_phase.h"
#include "blocks/registry.h"
#include "dsp/filter.h"

namespace react2ap {
namespace {

class Eq final : public Block {
public:
    explicit Eq(const Settings& settings) : phase(settings["phase"]), firSize(settings["firSize"]) {
        const int count = static_cast<int>(settings["bands"].value());
        for (int n = 1; n <= count; ++n) {
            const auto name = "band" + std::to_string(n);
            bands.push_back({settings[name + "Enabled"], settings[name + "Type"], settings[name + "Frequency"],
                             settings[name + "Gain"], settings[name + "Q"], settings[name + "Slope"],
                             settings[name + "Channel"]});
        }
    }

    void prepare(const PrepareInfo& info) override {
        channels = info.outputChannels;
        linear.reset();
        filters.clear();
        if (phase.value() != 0) {
            const double size = 4096 << static_cast<int>(firSize.value());  // At 48 kHz.
            const int length = 2 * static_cast<int>(std::lround(size * info.sampleRate / 48000 / 2));
            linear = std::make_unique<LinearPhaseEq>(length, channels, info.sampleRate, 1, channels == 1 ? 1 : 4,
                                                     allBands(0));
        } else {
            filters.resize(bands.size());
            for (auto& filter : filters) filter.prepare(info.sampleRate);
        }
        reset();
    }

    void reset() override {
        if (linear) linear->reset();
        for (size_t b = 0; b < filters.size(); ++b) {
            const auto start = bands[b].at(0, false, channels);
            filters[b].reset(start.shape, start.values);
        }
    }

    void process(const ProcessArgs& args) override {
        if (linear) processLinear(args);
        else processMinimum(args);
    }

    int latencySamples() const override { return linear ? linear->latency() : 0; }

    int64_t tailSamples() const override {
        if (linear) return linear->latency();  // The second half of the FIR.
        int64_t total = 0;
        for (const auto& filter : filters) total += filter.tailSamples();
        return total;
    }

private:
    static bool usesGain(FilterType type) {
        return type == FilterType::peak || type == FilterType::lowshelf || type == FilterType::highshelf ||
               type == FilterType::tilt;
    }

    struct Band {
        const Setting& enabled;
        const Setting& type;
        const Setting& frequency;
        const Setting& gain;
        const Setting& q;
        const Setting& slope;
        const Setting& channel;

        bool isMoving() const { return frequency.moving || gain.moving || q.moving; }

        // Bands that change nothing are off. They keep their values for the filter that fades out.
        EqBand at(int segment, bool atEnd, int channelCount) const {
            using enum FilterType;
            static constexpr FilterType types[] = {peak, lowshelf, highshelf, lowpass, highpass, notch, bandpass, tilt};
            static constexpr int orders[] = {1, 2, 4, 6, 8, 12, 16};  // 6 to 96 dB per octave.

            const auto value = [&](const Setting& s) { return atEnd ? s.segmentEnd(segment) : s.segmentStart(segment); };
            EqBand out;
            out.values = {value(frequency), value(q), value(gain)};
            if (enabled.value() == 0) return out;
            FilterShape shape;
            shape.type = types[static_cast<size_t>(type.value())];
            if (usesGain(shape.type) && gain.segmentStart(segment) == 0 && gain.segmentEnd(segment) == 0) return out;
            if (shape.type == lowpass || shape.type == highpass)
                shape.order = orders[static_cast<size_t>(slope.value())];
            shape.channel = static_cast<FilterChannel>(static_cast<int>(channel.value()));
            if (channelCount == 1) {
                // A mono signal is the left channel and has no side.
                if (shape.channel == FilterChannel::right || shape.channel == FilterChannel::side) return out;
                shape.channel = FilterChannel::stereo;
            }
            out.shape = shape;
            return out;
        }
    };

    // Without the values that have no effect, so that changing them does not design a new FIR.
    EqBands allBands(int segment) const {
        EqBands out;
        for (size_t b = 0; b < bands.size(); ++b) {
            out[b] = bands[b].at(segment, false, channels);
            if (out[b].shape.type == FilterType::off) out[b].values = {};
            else if (!usesGain(out[b].shape.type)) out[b].values.gain = 0;
        }
        return out;
    }

    void processMinimum(const ProcessArgs& args) {
        const auto count = static_cast<size_t>(channels);
        forEachSegment(args.phase, args.frames, [&](int segment, int first, int frames, int segmentPhase) {
            SegmentBuffer audio;
            for (size_t c = 0; c < count; ++c) std::copy_n(args.inputs[0].channels[c] + first, frames, audio[c].begin());
            for (size_t b = 0; b < bands.size(); ++b) {
                const auto start = bands[b].at(segment, false, channels);
                if (start.shape.type == FilterType::off && filters[b].isOff()) continue;
                const auto end = bands[b].isMoving() ? bands[b].at(segment, true, channels) : start;
                filters[b].process(audio, channels, start.shape, start.values, end.values, segmentPhase, frames);
            }
            for (size_t c = 0; c < count; ++c) std::copy_n(audio[c].begin(), frames, args.output().channels[c] + first);
        });
    }

    void processLinear(const ProcessArgs& args) {
        const bool moving = std::any_of(bands.begin(), bands.end(), [](const Band& b) { return b.isMoving(); });
        auto wanted = allBands(0);
        forEachSegment(args.phase, args.frames, [&](int segment, int first, int frames, int segmentPhase) {
            if (segmentPhase == 0) {
                if (moving) wanted = allBands(segment);
                linear->update(wanted, args.offline);
            }
            std::array<const float*, 2> in{};
            std::array<float*, 2> out{};
            for (size_t c = 0; c < static_cast<size_t>(channels); ++c) {
                in[c] = args.inputs[0].channels[c] + first;
                out[c] = args.output().channels[c] + first;
            }
            linear->process(0, in, out, frames);
        });
    }

    const Setting& phase;
    const Setting& firSize;
    std::vector<Band> bands;
    int channels = 1;
    std::vector<Filter> filters;            // One per band, in minimum phase.
    std::unique_ptr<LinearPhaseEq> linear;  // Null in minimum phase.
};

}  // namespace

std::unique_ptr<Block> makeEq(const Settings& settings) { return std::make_unique<Eq>(settings); }

}  // namespace react2ap
