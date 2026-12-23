#include <algorithm>
#include <cmath>

#include "blocks/inner_lfo.h"
#include "blocks/registry.h"
#include "dsp/delay_line.h"
#include "dsp/glide.h"
#include "dsp/waves.h"

namespace react2ap {
namespace {

constexpr size_t maxVoices = 4;
constexpr double shortestMilliseconds = 0.1;

class Chorus final : public Block {
public:
    explicit Chorus(const Settings& settings)
        : lfo(settings["rate"]),
          depth(settings["depth"]),
          delay(settings["delay"]),
          voices(settings["voices"]),
          spread(settings["spread"]),
          mix(settings["mix"]) {}

    void prepare(const PrepareInfo& info) override {
        sampleRate = info.sampleRate;
        line.prepare(static_cast<int>(std::ceil(toSamples(delay.maximum + depth.maximum))) + 4, 1);
        lfo.prepare(sampleRate);
    }

    void reset() override {
        line.reset();
        lfo.reset();
    }

    void process(const ProcessArgs& args) override {
        const auto& input = args.inputs[0];
        const auto& output = args.output();
        const auto count = static_cast<size_t>(voices.value());
        const auto level = static_cast<float>(1 / std::sqrt(voices.value()));
        forEachSegment(args.phase, args.frames, [&](int segment, int first, int frames, int phase) {
            // The voices of the left channel come first.
            lfo.update(delays, args, segment, first, frames, phase, [&](size_t index, double periods, int point) {
                const size_t voice = index % maxVoices;
                if (voice >= count) return 0.0;
                const double apart = static_cast<double>(voice) / static_cast<double>(count) +
                                     (index >= maxVoices ? spread.segmentStart(point) / 360 : 0);
                const double moved = delay.segmentStart(point) + depth.segmentStart(point) * sineWave(fraction(periods + apart));
                return toSamples(std::max(shortestMilliseconds, moved));
            });
            const Glide wet(mix.segmentStart(segment) / 100, mix.segmentEnd(segment) / 100);
            for (int i = 0; i < frames; ++i) {
                const int at = phase + i;
                const std::array<float, 2> in{input.channels[0][first + i], input.channels[1][first + i]};
                line.push(in);
                for (size_t c = 0; c < 2; ++c) {
                    float sum = 0;
                    // The newest sample has age 1.
                    for (size_t v = 0; v < count; ++v) sum += line.interpolated(c, delays(c * maxVoices + v, at) + 1);
                    output.channels[c][first + i] = in[c] + (sum * level - in[c]) * wet(at);
                }
            }
        });
    }

    int64_t tailSamples() const override {
        return static_cast<int64_t>(std::ceil(toSamples(delay.value() + depth.value()))) + 2;
    }

private:
    double toSamples(double milliseconds) const { return milliseconds * sampleRate / 1000; }

    InnerLfo lfo;
    const Setting& depth;
    const Setting& delay;
    const Setting& voices;
    const Setting& spread;
    const Setting& mix;
    double sampleRate = 48000;
    DelayLine line;
    MovingValues<2 * maxVoices> delays;  // In samples.
};

}  // namespace

std::unique_ptr<Block> makeChorus(const Settings& settings) { return std::make_unique<Chorus>(settings); }

}  // namespace react2ap
