#include <array>
#include <numbers>

#include "blocks/registry.h"
#include "dsp/crossfade.h"
#include "dsp/decibels.h"
#include "dsp/noise_filter.h"
#include "dsp/random_value.h"

namespace react2ap {
namespace {

class Noise final : public Block {
public:
    explicit Noise(const Settings& settings)
        : color(settings["color"]), level(settings["level"]), stereo(settings["stereo"]),
          seed(static_cast<uint64_t>(settings["seed"].value())) {}

    void prepare(const PrepareInfo& info) override {
        voice = info.voice;
        for (auto& filter : pink) filter.prepare(false, info.sampleRate);
        for (auto& filter : brown) filter.prepare(true, info.sampleRate);
        colorFade.prepare(info.sampleRate);
        stereoFade.prepare(info.sampleRate);
        reset();
    }

    void reset() override {
        for (auto& filter : pink) filter.reset();
        for (auto& filter : brown) filter.reset();
        colorFade.snap(color.value());
        stereoFade.snap(stereo.value());
        // Each start of a voice has its own sequence.
        position = (seed << 40) + (voice ? voice->order * 0xd6e8feb86659fd93u : 0);
    }

    void process(const ProcessArgs& args) override {
        const auto& out = args.output();
        forEachSegment(args.phase, args.frames, [&](int segment, int first, int count, int phase) {
            // Only at grid points, so that the result does not depend on the buffer size.
            if (phase == 0) {
                colorFade.request(color.value());
                stereoFade.request(stereo.value());
            }
            std::array<Sound, 2> sound;
            const bool hasRight = stereoFade.active() || stereoFade.target() != 0;
            for (size_t c = 0; c < (hasRight ? 2 : 1); ++c) render(c, sound[c], count);
            if (!hasRight) {
                sound[1] = sound[0];
            } else if (stereoFade.active()) {
                for (int i = 0; i < count; ++i) {
                    const auto at = static_cast<size_t>(i);
                    const float progress = stereoFade.progress(i);
                    const float width = stereoFade.target() != 0 ? progress : 1 - progress;
                    sound[1][at] = sound[0][at] + (sound[1][at] - sound[0][at]) * width;
                }
            }

            const float gain = toGain(level.segmentStart(segment));
            const float change = level.moving ? (toGain(level.segmentEnd(segment)) - gain) / static_cast<float>(controlInterval) : 0;
            for (size_t c = 0; c < 2; ++c)
                for (int i = 0; i < count; ++i)
                    out.channels[c][first + i] = sound[c][static_cast<size_t>(i)] * (gain + change * static_cast<float>(phase + i));

            position += static_cast<uint64_t>(count);
            colorFade.advance(count);
            stereoFade.advance(count);
        });
    }

    int64_t tailSamples() const override { return infiniteTail; }

private:
    using Sound = std::array<float, controlInterval>;

    void render(size_t channel, Sound& sound, int count) {
        Sound white;
        const uint64_t from = position + (static_cast<uint64_t>(channel) << 39);
        for (int i = 0; i < count; ++i)
            white[static_cast<size_t>(i)] =
                static_cast<float>(randomValue(from + static_cast<uint64_t>(i)) * std::numbers::sqrt3);  // An RMS of 1.
        shape(colorFade.target(), channel, white, sound, count);
        if (!colorFade.active()) return;
        Sound old;
        shape(colorFade.source(), channel, white, old, count);
        for (int i = 0; i < count; ++i) {
            const auto at = static_cast<size_t>(i);
            sound[at] = old[at] + (sound[at] - old[at]) * colorFade.progress(i);
        }
    }

    // The colors are in the order of the catalog: white, pink, brown.
    void shape(double wanted, size_t channel, const Sound& white, Sound& sound, int count) {
        if (wanted == 0) {
            sound = white;
            return;
        }
        auto& filter = wanted == 1 ? pink[channel] : brown[channel];
        for (size_t i = 0; i < static_cast<size_t>(count); ++i) sound[i] = filter.next(white[i]);
    }

    const Setting& color;
    const Setting& level;
    const Setting& stereo;
    const uint64_t seed;

    const Voice* voice = nullptr;
    uint64_t position = 0;  // In the sequence of random numbers.
    std::array<NoiseFilter, 2> pink, brown;
    Crossfade colorFade, stereoFade;
};

}  // namespace

std::unique_ptr<Block> makeNoise(const Settings& settings) { return std::make_unique<Noise>(settings); }

}  // namespace react2ap
