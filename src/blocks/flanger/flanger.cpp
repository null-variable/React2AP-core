#include <algorithm>
#include <cmath>

#include "blocks/inner_lfo.h"
#include "blocks/registry.h"
#include "dsp/delay_line.h"
#include "dsp/glide.h"
#include "dsp/waves.h"

namespace react2ap {
namespace {

class Flanger final : public Block {
public:
    explicit Flanger(const Settings& settings)
        : lfo(settings["rate"]),
          delay(settings["delay"]),
          depth(settings["depth"]),
          feedback(settings["feedback"]),
          spread(settings["spread"]),
          mix(settings["mix"]) {}

    void prepare(const PrepareInfo& info) override {
        sampleRate = info.sampleRate;
        line.prepare(static_cast<int>(std::ceil(toSamples(delay.maximum + depth.maximum))) + 3, 1);
        lfo.prepare(sampleRate);
    }

    void reset() override {
        line.reset();
        lfo.reset();
    }

    void process(const ProcessArgs& args) override {
        const auto& input = args.inputs[0];
        const auto& output = args.output();
        forEachSegment(args.phase, args.frames, [&](int segment, int first, int count, int phase) {
            lfo.update(delays, args, segment, first, count, phase, [&](size_t c, double periods, int point) {
                const double x = fraction(periods + (c == 1 ? spread.segmentStart(point) / 360 : 0));
                const double moved = delay.segmentStart(point) + depth.segmentStart(point) * (1 + sineWave(x)) / 2;
                return std::max(DelayLine::minInterpolatedDelay, toSamples(moved));
            });
            const Glide amount(feedback.segmentStart(segment) / 100, feedback.segmentEnd(segment) / 100);
            const Glide wet(mix.segmentStart(segment) / 100, mix.segmentEnd(segment) / 100);
            for (int i = 0; i < count; ++i) {
                const int at = phase + i;
                const std::array<float, 2> in{input.channels[0][first + i], input.channels[1][first + i]};
                std::array<float, 2> written;
                for (size_t c = 0; c < 2; ++c) {
                    const float echo = line.interpolated(c, delays(c, at));
                    written[c] = in[c] + echo * amount(at);
                    output.channels[c][first + i] = in[c] + (echo - in[c]) * wet(at);
                }
                line.push(written);
            }
        });
    }

    // The first echo is as loud as the input, and every further one is quieter by `feedback`.
    int64_t tailSamples() const override {
        const double trip = toSamples(delay.value() + depth.value()) + 2;
        const double amount = std::fabs(feedback.value()) / 100;
        const double trips = amount > 0 ? 1 + std::log(1e-6) / std::log(amount) : 1;
        return static_cast<int64_t>(std::ceil(trip * trips));
    }

private:
    double toSamples(double milliseconds) const { return milliseconds * sampleRate / 1000; }

    InnerLfo lfo;
    const Setting& delay;
    const Setting& depth;
    const Setting& feedback;
    const Setting& spread;
    const Setting& mix;
    double sampleRate = 48000;
    DelayLine line;
    MovingValues<2> delays;  // In samples.
};

}  // namespace

std::unique_ptr<Block> makeFlanger(const Settings& settings) { return std::make_unique<Flanger>(settings); }

}  // namespace react2ap
