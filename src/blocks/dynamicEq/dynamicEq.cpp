#include <algorithm>
#include <array>
#include <cmath>
#include <string>
#include <vector>

#include "blocks/reduction_stream.h"
#include "blocks/registry.h"
#include "dsp/decibels.h"
#include "dsp/dynamics.h"
#include "dsp/filter.h"
#include "engine/signal_path.h"

namespace react2ap {
namespace {

// Smaller changes of a band's gain, in dB, are not worth new coefficients.
constexpr float smallestStep = 1e-3f;

class Band {
public:
    Band(const Settings& settings, const std::string& name)
        : enabled(settings[name + "Enabled"]),
          type(settings[name + "Type"]),
          frequency(settings[name + "Frequency"]),
          q(settings[name + "Q"]),
          gain(settings[name + "Gain"]),
          threshold(settings[name + "Threshold"]),
          range(settings[name + "Range"]),
          ratio(settings[name + "Ratio"]),
          attack(settings[name + "Attack"]),
          release(settings[name + "Release"]),
          detector(settings["detector"]),
          stereoLink(settings["stereoLink"]) {}

    void prepare(double sampleRate) {
        keyFilter.prepare(sampleRate);
        for (auto& filter : filters) filter.prepare(sampleRate);
        meter.prepare(sampleRate);
        attackTime.prepare(sampleRate);
        releaseTime.prepare(sampleRate);
    }

    void reset(int channels) {
        gains = {};
        wasEnabled = isEnabled();
        separate = channels == 2 && stereoLink.value() < 100;
        keyFilter.reset(keyShape(), keyValues(frequency.value(), q.value()));
        for (size_t f = 0; f < 2; ++f) filters[f].reset(shape(f), {frequency.value(), q.value(), gain.value()});
        meter.reset();
    }

    void process(const SegmentBuffer& key, int keyChannels, SegmentBuffer& audio, int channels, int segment, int phase,
                 int count) {
        if (phase == 0) startSegment(keyChannels, channels, segment);
        for (size_t f = 0; f < 2; ++f) {
            const auto wanted = shape(f);
            if (wanted.type == FilterType::off && filters[f].isOff()) continue;
            const auto& g = gains[f];
            filters[f].process(audio, channels, wanted,
                               {frequency.segmentStart(segment), q.segmentStart(segment),
                                gain.segmentStart(segment) + static_cast<double>(g.start)},
                               {frequency.segmentEnd(segment), q.segmentEnd(segment),
                                gain.segmentEnd(segment) + static_cast<double>(g.end)},
                               phase, count);
        }
        if (isEnabled()) detect(key, keyChannels, channels, segment, phase, count);
    }

    // What the detection adds to a channel right now, in dB.
    float addedGain(size_t channel) const { return isEnabled() ? gains[separate ? channel : 0].now : 0.0f; }

    int64_t tailSamples() const { return filters[0].tailSamples() + filters[1].tailSamples(); }

private:
    // What the detection adds to a channel's gain, in dB. The filter follows one segment behind,
    // because the gain at the end of a segment is only known once the whole segment has come in.
    struct Gain {
        float now = 0;
        float start = 0, end = 0;  // At the grid points around the current segment.
    };

    bool isEnabled() const { return enabled.value() != 0; }

    void startSegment(int keyChannels, int channels, int segment) {
        if (isEnabled() && !wasEnabled) {
            gains = {};
            meter.reset();
            keyFilter.reset(keyShape(), keyValues(frequency.segmentStart(segment), q.segmentStart(segment)));
        }
        wasEnabled = isEnabled();

        const bool linked = stereoLink.segmentStart(segment) >= 100 && stereoLink.segmentEnd(segment) >= 100;
        const bool separates = channels == 2 && keyChannels == 2 && !linked;
        if (separates && !separate) gains[1] = gains[0];
        separate = separates;

        for (auto& g : gains) {
            g.start = g.end;
            if (std::fabs(g.now - g.end) > smallestStep) g.end = g.now;
        }
    }

    // The first filter does both channels while they share a gain. Otherwise each has its own.
    FilterShape shape(size_t filter) const {
        static constexpr FilterType types[] = {FilterType::peak, FilterType::lowshelf, FilterType::highshelf};
        FilterShape out;
        out.type = isEnabled() && (filter == 0 || separate) ? types[static_cast<size_t>(type.value())] : FilterType::off;
        if (separate) out.channel = filter == 0 ? FilterChannel::left : FilterChannel::right;
        return out;
    }

    // Listens to the part of the sound that the band changes.
    FilterShape keyShape() const {
        static constexpr FilterType types[] = {FilterType::bandpass, FilterType::lowpass, FilterType::highpass};
        return {types[static_cast<size_t>(type.value())]};
    }
    static FilterValues keyValues(double hz, double resonance) { return {hz, resonance, 0}; }

    void detect(const SegmentBuffer& key, int keyChannels, int channels, int segment, int phase, int count) {
        SegmentBuffer levels = key;
        keyFilter.process(levels, keyChannels, keyShape(),
                          keyValues(frequency.segmentStart(segment), q.segmentStart(segment)),
                          keyValues(frequency.segmentEnd(segment), q.segmentEnd(segment)), phase, count);
        meter.process(levels, keyChannels, detector.value() != 0, count);
        linkLevels(levels, keyChannels, separate ? 2 : 1, linkShare(stereoLink, segment), phase, count);

        const Glide limit(threshold, segment), most(range, segment);
        const Glide slope(1 - 1 / ratio.segmentStart(segment), 1 - 1 / ratio.segmentEnd(segment));
        const Glide attackKeep = attackTime.glide(attack, segment), releaseKeep = releaseTime.glide(release, segment);
        for (size_t c = 0; c < (separate ? static_cast<size_t>(channels) : 1); ++c) {
            float now = gains[c].now;
            for (int i = 0; i < count; ++i) {
                const int at = phase + i;
                const float over = toDecibels(levels[c][static_cast<size_t>(i)]) - limit(at);
                const float size = std::min(std::max(0.0f, over) * slope(at), std::fabs(most(at)));
                const float wanted = std::copysign(size, most(at));
                now = wanted + (now - wanted) * (size > std::fabs(now) ? attackKeep(at) : releaseKeep(at));
            }
            gains[c].now = now;
        }
    }

    const Setting& enabled;
    const Setting& type;
    const Setting& frequency;
    const Setting& q;
    const Setting& gain;
    const Setting& threshold;
    const Setting& range;
    const Setting& ratio;
    const Setting& attack;
    const Setting& release;
    const Setting& detector;
    const Setting& stereoLink;
    Filter keyFilter;
    std::array<Filter, 2> filters;
    LevelMeter meter;
    SmoothingTime attackTime, releaseTime;
    std::array<Gain, 2> gains;
    bool wasEnabled = false;
    bool separate = false;  // Whether the channels have gains of their own.
};

class DynamicEq final : public Block {
public:
    explicit DynamicEq(const Settings& settings) : lookahead(settings["lookahead"]) {
        const int count = static_cast<int>(settings["bands"].value());
        for (int n = 1; n <= count; ++n) bands.emplace_back(settings, "band" + std::to_string(n));
    }

    void prepare(const PrepareInfo& info) override {
        hasSidechain = info.hasSidechain;
        channels = info.outputChannels;
        latency = lookaheadSamples(lookaheadTimes[static_cast<size_t>(lookahead.value())], info.sampleRate);
        delay.prepare(latency, info.inputChannels, info.maxFrames);
        for (auto& band : bands) band.prepare(info.sampleRate);
        reduction.prepare(channels);
        reset();
    }

    void reset() override {
        delay.reset();
        for (auto& band : bands) band.reset(channels);
        reduction.reset();
    }

    void process(const ProcessArgs& args) override {
        const auto& key = args.inputs[hasSidechain ? 1 : 0];
        const auto delayed = delay.run(args.inputs[0], args.frames);
        forEachSegment(args.phase, args.frames, [&](int segment, int first, int count, int phase) {
            SegmentBuffer levels{}, audio;
            for (size_t c = 0; c < static_cast<size_t>(key.channelCount); ++c)
                std::copy_n(key.channels[c] + first, count, levels[c].begin());
            for (size_t c = 0; c < static_cast<size_t>(channels); ++c)
                std::copy_n(delayed.channels[c] + first, count, audio[c].begin());
            for (auto& band : bands) band.process(levels, key.channelCount, audio, channels, segment, phase, count);
            for (size_t c = 0; c < static_cast<size_t>(channels); ++c)
                std::copy_n(audio[c].begin(), count, args.output().channels[c] + first);

            // Bands change different parts of the sound, so only the strongest one shows.
            std::array<float, 2> lowest{};
            for (const auto& band : bands)
                for (size_t c = 0; c < static_cast<size_t>(channels); ++c)
                    lowest[c] = std::min(lowest[c], band.addedGain(c));
            reduction.add(lowest);
        });
        reduction.publish();
    }

    StreamSource* stream() override { return &reduction; }

    int latencySamples() const override { return latency; }
    int64_t tailSamples() const override {
        int64_t total = 0;
        for (const auto& band : bands) total += band.tailSamples();
        return total;
    }

private:
    const Setting& lookahead;
    std::vector<Band> bands;
    ReductionStream reduction;
    AlignmentDelay delay;
    int channels = 1;
    int latency = 0;
    bool hasSidechain = false;
};

}  // namespace

std::unique_ptr<Block> makeDynamicEq(const Settings& settings) { return std::make_unique<DynamicEq>(settings); }

}  // namespace react2ap
