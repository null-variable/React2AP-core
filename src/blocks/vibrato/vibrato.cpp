#include <algorithm>
#include <cmath>
#include <numbers>

#include "blocks/inner_lfo.h"
#include "blocks/registry.h"
#include "dsp/delay_line.h"
#include "dsp/waves.h"

namespace react2ap {
namespace {

constexpr double shortestSeconds = 0.0001;
constexpr double widestSeconds = 0.025;

class Vibrato final : public Block {
public:
    explicit Vibrato(const Settings& settings) : lfo(settings["rate"]), rate(settings["rate"]), depth(settings["depth"]) {}

    void prepare(const PrepareInfo& info) override {
        sampleRate = info.sampleRate;
        line.prepare(static_cast<int>(std::ceil((2 * widestSeconds + shortestSeconds) * sampleRate)) + 4, 1);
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
            lfo.update(delays, args, segment, first, count, phase, [&](size_t, double periods, int point) {
                return (width(point) * (1 + sineWave(fraction(periods))) + shortestSeconds) * sampleRate;
            });
            for (int i = 0; i < count; ++i) {
                line.push({input.channels[0][first + i], input.channels[1][first + i]});
                // The newest sample has age 1.
                const double age = delays(0, phase + i) + 1;
                for (size_t c = 0; c < static_cast<size_t>(output.channelCount); ++c)
                    output.channels[c][first + i] = line.interpolated(c, age);
            }
        });
    }

    int64_t tailSamples() const override {
        return static_cast<int64_t>(std::ceil((2 * width(0) + shortestSeconds) * sampleRate)) + 2;
    }

private:
    // How far the delay moves to one side, in seconds. The pitch follows how fast it moves.
    double width(int point) const {
        const double speed = std::exp2(depth.segmentStart(point) / 1200) - 1;
        return std::min(widestSeconds, speed / (2 * std::numbers::pi * rate.segmentStart(point)));
    }

    InnerLfo lfo;
    const Setting& rate;
    const Setting& depth;
    double sampleRate = 48000;
    DelayLine line;
    MovingValues<1> delays;  // In samples.
};

}  // namespace

std::unique_ptr<Block> makeVibrato(const Settings& settings) { return std::make_unique<Vibrato>(settings); }

}  // namespace react2ap
