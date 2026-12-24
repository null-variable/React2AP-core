#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <numbers>

#include "blocks/registry.h"
#include "dsp/band_filters.h"
#include "dsp/dynamics.h"
#include "dsp/random_value.h"

namespace react2ap {
namespace {

// The filters of one side at the grid points around a segment. Designs only when a value changes.
class MovingBands {
public:
    void prepare(const BandLayout& newLayout, bool whitened) {
        layout = newLayout;
        whiten = whitened;
        ends = {};
    }

    // Width in percent and shift in semitones.
    void moveTo(double startWidth, double startShift, double endWidth, double endShift) {
        if (!ends[0].matches(startWidth, startShift) && ends[1].matches(startWidth, startShift)) std::swap(ends[0], ends[1]);
        update(ends[0], startWidth, startShift);
        moving = startWidth != endWidth || startShift != endShift;
        if (moving) update(ends[1], endWidth, endShift);
    }

    // `at` counts samples from the first grid point.
    template <typename F>
    void forEach(size_t group, int phase, int count, F&& f) const {
        const auto& start = ends[0].design.groups[group];
        for (int i = 0; i < count; ++i) {
            if (moving)
                f(static_cast<size_t>(i), BandCoefficients::blend(start, ends[1].design.groups[group],
                                                                  static_cast<float>(phase + i) / static_cast<float>(controlInterval)));
            else
                f(static_cast<size_t>(i), start);
        }
    }

    double decaySamples() const { return std::max(ends[0].design.decaySamples, moving ? ends[1].design.decaySamples : 0.0); }

private:
    struct End {
        double width = 0, shift = 0;  // A width of 0 stands for no design.
        BandDesign design;

        bool matches(double otherWidth, double otherShift) const { return width == otherWidth && shift == otherShift; }
    };

    void update(End& end, double width, double shift) {
        if (!end.matches(width, shift)) end = {width, shift, designBands(layout, width / 100, std::exp2(shift / 12), whiten)};
    }

    BandLayout layout;
    bool whiten = false;
    bool moving = false;
    std::array<End, 2> ends;
};

class Vocoder final : public Block {
public:
    explicit Vocoder(const Settings& settings)
        : bands(settings["bands"]),
          lowFrequency(settings["lowFrequency"]),
          highFrequency(settings["highFrequency"]),
          width(settings["width"]),
          formant(settings["formant"]),
          attack(settings["attack"]),
          release(settings["release"]),
          sibilance(settings["sibilance"]) {}

    void prepare(const PrepareInfo& info) override {
        sampleRate = info.sampleRate;
        hasSidechain = info.hasSidechain;
        constexpr std::array<size_t, 5> counts{8, 16, 24, 32, 40};
        BandLayout layout;
        layout.count = counts[static_cast<size_t>(bands.value())];
        layout.lowest = lowFrequency.value();
        layout.highest = highFrequency.value();
        layout.sampleRate = sampleRate;
        groups = layout.count / 4;
        voiceBands.prepare(layout, false);
        carrierBands.prepare(layout, !hasSidechain);
        attackTime.prepare(sampleRate);
        releaseTime.prepare(sampleRate);
        highPass = SvfCoefficients::make(layout.highest, std::numbers::sqrt2, sampleRate);
        presenceKeep = static_cast<float>(std::exp(-1 / (0.05 * sampleRate)));
        reset();
    }

    void reset() override {
        for (auto& channel : voices) channel = {};
        for (auto& channel : carriers)
            for (auto& filters : channel) filters.reset();
        presence = 0;
        noisePosition = 0;
        quiet = longRest;
        voiceBands.moveTo(width.value(), 0, width.value(), 0);
    }

    // The sound that ends this rest starts the noise anew, wherever it lies in its buffer.
    void sleep(bool /*bypassed*/) override { quiet = longRest; }

    void process(const ProcessArgs& args) override {
        const auto& in = args.inputs[0];
        const auto& out = args.output();
        const auto voiceCount = static_cast<size_t>(in.channelCount);
        const auto outCount = static_cast<size_t>(out.channelCount);
        const size_t carrierCount = hasSidechain ? std::min(outCount, static_cast<size_t>(args.inputs[1].channelCount)) : 1;

        forEachSegment(args.phase, args.frames, [&](int segment, int first, int count, int phase) {
            voiceBands.moveTo(width.segmentStart(segment), 0, width.segmentEnd(segment), 0);
            carrierBands.moveTo(width.segmentStart(segment), formant.segmentStart(segment), width.segmentEnd(segment),
                                formant.segmentEnd(segment));
            const Glide attackGlide = attackTime.glide(attack, segment), releaseGlide = releaseTime.glide(release, segment);
            const Glide direct(sibilance, segment);

            SegmentBuffer voice, carrier;
            for (size_t c = 0; c < voiceCount; ++c) std::copy_n(in.channels[c] + first, count, voice[c].begin());
            if (hasSidechain) readCarrier(args.inputs[1], carrierCount, first, count, carrier);
            const size_t restart = hasSidechain ? controlInterval : makeNoise(voice, voiceCount, count, tailFor(release.segmentStart(segment)), carrier);

            std::array<float, controlInterval> attackKeep, releaseKeep, directGain;
            for (int i = 0; i < count; ++i) {
                const auto at = static_cast<size_t>(i);
                attackKeep[at] = attackGlide(phase + i);
                releaseKeep[at] = releaseGlide(phase + i);
                directGain[at] = direct(phase + i) / 100 * carrierPresence(carrier, carrierCount, at);
            }

            using Bands = std::array<Lanes, controlInterval>;
            std::array<Bands, 2> sums{};
            for (size_t g = 0; g < groups; ++g) {
                std::array<Bands, 2> carried, levels;
                for (size_t c = 0; c < carrierCount; ++c)
                    carrierBands.forEach(g, phase, count, [&](size_t i, const BandCoefficients& coefficients) {
                        if (i == restart) carriers[c][g].reset();
                        carried[c][i] = carriers[c][g].process(carrier[c][i], coefficients);
                    });
                for (size_t c = 0; c < voiceCount; ++c) {
                    auto& level = voices[c].levels[g];
                    voiceBands.forEach(g, phase, count, [&](size_t i, const BandCoefficients& coefficients) {
                        const Lanes heard = voices[c].filters[g].process(voice[c][i], coefficients);
                        for (size_t n = 0; n < 4; ++n) {
                            const float wanted = std::fabs(heard[n]);
                            const float keep = wanted > level[n] ? attackKeep[i] : releaseKeep[i];
                            level[n] = wanted + (level[n] - wanted) * keep;
                        }
                        levels[c][i] = level;
                    });
                }
                for (size_t c = 0; c < outCount; ++c) {
                    const auto& level = levels[std::min(c, voiceCount - 1)];
                    const auto& sound = carried[std::min(c, carrierCount - 1)];
                    for (size_t i = 0; i < static_cast<size_t>(count); ++i)
                        for (size_t n = 0; n < 4; ++n) sums[c][i][n] += level[i][n] * sound[i][n];
                }
            }

            SegmentBuffer consonants;
            for (size_t c = 0; c < voiceCount; ++c)
                for (size_t i = 0; i < static_cast<size_t>(count); ++i) {
                    auto& filters = voices[c].highPass;
                    const float once = filters[0].process(voice[c][i], highPass).high;
                    consonants[c][i] = filters[1].process(once, highPass).high * directGain[i];
                }
            for (size_t c = 0; c < outCount; ++c)
                for (size_t i = 0; i < static_cast<size_t>(count); ++i) {
                    const auto& sum = sums[c][i];
                    out.channels[c][static_cast<size_t>(first) + i] =
                        (sum[0] + sum[1]) + (sum[2] + sum[3]) + consonants[std::min(c, voiceCount - 1)][i];
                }
        });
    }

    int64_t tailSamples() const override { return tailFor(release.value()); }

private:
    static constexpr size_t maxGroups = BandLayout::maxBands / 4;
    static constexpr int64_t longRest = std::numeric_limits<int64_t>::max() / 2;

    // The voice's filters ring first, then its levels fall. 16 time constants are 139 dB.
    int64_t tailFor(double releaseMs) const {
        return static_cast<int64_t>(std::ceil(16 * (voiceBands.decaySamples() + releaseMs * sampleRate / 1000)));
    }

    struct VoiceChannel {
        std::array<BandFilters, maxGroups> filters;
        std::array<Lanes, maxGroups> levels{};
        std::array<Svf, 2> highPass;
    };

    static void readCarrier(const AudioView& key, size_t channels, int first, int count, SegmentBuffer& carrier) {
        for (int i = 0; i < count; ++i) {
            const auto at = static_cast<size_t>(i);
            const float left = key.channels[0][first + i], right = key.channels[1][first + i];
            // Both pointers are the same for mono.
            carrier[0][at] = channels == 1 ? 0.5f * (left + right) : left;
            carrier[1][at] = right;
        }
    }

    // Returns the sample at which the noise starts anew after a rest, and the filters with it. Without one
    // it lies behind the segment.
    size_t makeNoise(const SegmentBuffer& voice, size_t voiceCount, int count, int64_t rest, SegmentBuffer& carrier) {
        size_t restart = controlInterval;
        for (size_t i = 0; i < static_cast<size_t>(count); ++i) {
            const float loudest = std::max(std::fabs(voice[0][i]), std::fabs(voice[voiceCount - 1][i]));
            if (loudest >= silenceLevel) {
                if (quiet >= rest) {
                    noisePosition = 0;
                    restart = i;
                }
                quiet = 0;
            } else {
                ++quiet;
            }
            carrier[0][i] = static_cast<float>(randomValue(noisePosition++) * std::numbers::sqrt3);  // An RMS of 1.
        }
        return restart;
    }

    // 1 while there is a carrier. Without one the consonants have to be silent too.
    float carrierPresence(const SegmentBuffer& carrier, size_t channels, size_t at) {
        if (!hasSidechain) return 1;
        const float loudest = std::max(std::fabs(carrier[0][at]), std::fabs(carrier[channels - 1][at]));
        presence = std::max(loudest, presence * presenceKeep);
        return std::min(1.0f, presence * 1000);  // Full from -60 dBFS up.
    }

    const Setting& bands;
    const Setting& lowFrequency;
    const Setting& highFrequency;
    const Setting& width;
    const Setting& formant;
    const Setting& attack;
    const Setting& release;
    const Setting& sibilance;

    double sampleRate = 48000;
    bool hasSidechain = false;
    size_t groups = 4;
    MovingBands voiceBands, carrierBands;
    SmoothingTime attackTime, releaseTime;
    SvfCoefficients highPass;
    std::array<VoiceChannel, 2> voices;
    std::array<std::array<BandFilters, maxGroups>, 2> carriers;
    float presence = 0, presenceKeep = 0;
    uint64_t noisePosition = 0;  // In the sequence of random numbers.
    int64_t quiet = longRest;    // Samples since the voice was last above silence.
};

}  // namespace

std::unique_ptr<Block> makeVocoder(const Settings& settings) { return std::make_unique<Vocoder>(settings); }

}  // namespace react2ap
