#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>

#include "blocks/inner_lfo.h"
#include "blocks/registry.h"
#include "dsp/crossfade.h"
#include "dsp/glide.h"
#include "dsp/one_pole.h"
#include "dsp/waves.h"

namespace react2ap {
namespace {

constexpr std::array<int, 5> stageCounts{2, 4, 6, 8, 12};
constexpr size_t maxStages = 12;

class Phaser final : public Block {
public:
    explicit Phaser(const Settings& settings)
        : lfo(settings["rate"]),
          frequency(settings["frequency"]),
          depth(settings["depth"]),
          stages(settings["stages"]),
          feedback(settings["feedback"]),
          spread(settings["spread"]),
          mix(settings["mix"]) {}

    void prepare(const PrepareInfo& info) override {
        sampleRate = info.sampleRate;
        lfo.prepare(sampleRate);
        fade.prepare(sampleRate);
        reset();
    }

    void reset() override {
        lfo.reset();
        fade.snap(wantedStages());
        channels = {};
    }

    void process(const ProcessArgs& args) override {
        const auto& input = args.inputs[0];
        const auto& output = args.output();
        forEachSegment(args.phase, args.frames, [&](int segment, int first, int count, int phase) {
            if (phase == 0) changeStages();
            lfo.update(coefficients, args, segment, first, count, phase, [&](size_t c, double periods, int point) {
                const double x = fraction(periods + (c == 1 ? spread.segmentStart(point) / 360 : 0));
                const double hz = frequency.segmentStart(point) * std::exp2(depth.segmentStart(point) * sineWave(x));
                return static_cast<double>(OnePole::coefficient(hz, sampleRate));
            });
            const Glide amount(feedback.segmentStart(segment) / 100, feedback.segmentEnd(segment) / 100);
            const Glide wet(mix.segmentStart(segment) / 100, mix.segmentEnd(segment) / 100);
            const auto from = static_cast<size_t>(fade.source()), to = static_cast<size_t>(fade.target());
            const bool fading = fade.active();
            for (int i = 0; i < count; ++i) {
                const int at = phase + i;
                for (size_t c = 0; c < 2; ++c) {
                    auto& channel = channels[c];
                    const float in = input.channels[c][first + i];
                    channel.tune(static_cast<float>(coefficients(c, at)));
                    float x = channel.run(in + channel.returned * amount(at), 0, fading ? std::min(from, to) : to);
                    if (fading) {
                        const float further = channel.run(x, std::min(from, to), std::max(from, to));
                        const float progress = fade.progress(i);
                        x += (further - x) * (to > from ? progress : 1 - progress);
                    }
                    channel.returned = x;
                    output.channels[c][first + i] = in + (x - in) * wet(at);
                }
            }
            fade.advance(count);
        });
    }

    // From the slowest pole of the loop, which lies at the lowest or the highest frequency of the sweep.
    int64_t tailSamples() const override {
        const auto tangent = [&](double octaves) {
            return std::tan(std::numbers::pi * std::min(frequency.value() * std::exp2(octaves) / sampleRate, 0.49));
        };
        // Without feedback the poles of all stages meet, which takes about as long as a little feedback.
        const double amount = std::max(std::fabs(feedback.value()) / 100, 0.05);
        const double growth = std::pow(amount, -1 / std::max(fade.source(), fade.target()));
        const double slowest = std::min(tangent(-depth.value()), 1 / tangent(depth.value()));
        const double rate = 2 * std::atanh(std::min(slowest, 1.0) * (growth - 1) / (growth + 1));
        // The loop is one sample longer than its all-passes.
        const double trips = std::log(1e-6) / std::log(amount);
        return static_cast<int64_t>(std::ceil(std::log(1e8) / rate + trips)) + 1;
    }

private:
    struct Channel {
        std::array<OnePole, maxStages> stages;
        float coefficient = 0.5f, weight = 1;
        float returned = 0;

        // An all-pass gives back exactly the energy it has stored, which is its state squared divided by
        // the weight. Keeping that while the frequency moves stops the sweep from feeding the loop.
        void tune(float wanted) {
            if (wanted == coefficient) return;
            const float next = wanted / (1 - wanted);
            const float factor = std::sqrt(next / weight);
            for (auto& stage : stages) stage.state *= factor;
            coefficient = wanted;
            weight = next;
        }

        float run(float x, size_t first, size_t last) {
            for (size_t s = first; s < last; ++s) x = 2 * stages[s].lowpass(x, coefficient) - x;
            return x;
        }
    };

    int wantedStages() const { return stageCounts[static_cast<size_t>(stages.value())]; }

    // Only at grid points, so that the output does not depend on the buffer size.
    void changeStages() {
        const int wanted = wantedStages();
        if (fade.active() || fade.target() == wanted) return;
        for (auto& channel : channels)
            for (auto s = static_cast<size_t>(fade.target()); s < static_cast<size_t>(wanted); ++s) channel.stages[s] = {};
        fade.request(wanted);
    }

    InnerLfo lfo;
    const Setting& frequency;
    const Setting& depth;
    const Setting& stages;
    const Setting& feedback;
    const Setting& spread;
    const Setting& mix;
    double sampleRate = 48000;
    MovingValues<2> coefficients;
    Crossfade fade;  // Between numbers of stages.
    std::array<Channel, 2> channels;
};

}  // namespace

std::unique_ptr<Block> makePhaser(const Settings& settings) { return std::make_unique<Phaser>(settings); }

}  // namespace react2ap
