#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>

#include "blocks/registry.h"
#include "dsp/crossfade.h"
#include "dsp/delay_line.h"

namespace react2ap {
namespace {

constexpr double minDelay = DelayLine::minInterpolatedDelay;

class Comb final : public Block {
public:
    explicit Comb(const Settings& settings)
        : delay(settings["delay"]),
          feedback(settings["feedback"]),
          mode(settings["mode"]),
          damping(settings["damping"]) {}

    void prepare(const PrepareInfo& info) override {
        sampleRate = info.sampleRate;
        maxDelay = std::max(minDelay, std::ceil(delay.maximum * sampleRate / 1000));
        line.prepare(static_cast<int>(maxDelay) + 2, 1);
        modeFade.prepare(sampleRate);
        reset();
    }

    void reset() override {
        line.reset();
        lowpass = {};
        modeFade.snap(mode.value());
    }

    void process(const ProcessArgs& args) override {
        const auto channels = static_cast<size_t>(args.output().channelCount);
        forEachSegment(args.phase, args.frames, [&](int segment, int first, int count, int phase) {
            const double delayStart = delaySamples(delay.segmentStart(segment));
            const double delayChange = delaySamples(delay.segmentEnd(segment)) - delayStart;
            const auto amountStart = static_cast<float>(feedback.segmentStart(segment) / 100);
            const auto amountChange = static_cast<float>(feedback.segmentEnd(segment) / 100) - amountStart;
            const auto poleStart = static_cast<float>(pole(damping.segmentStart(segment)));
            const auto poleChange = static_cast<float>(pole(damping.segmentEnd(segment))) - poleStart;

            for (int i = first; i < first + count; ++i) {
                const float t = static_cast<float>(phase + i - first) / static_cast<float>(controlInterval);
                const double wanted = delayStart + delayChange * static_cast<double>(t);
                const float amount = amountStart + amountChange * t;
                const float p = poleStart + poleChange * t;
                const float loop = 1 - modeFade.next(mode.value());  // 1 is feedback, 0 feedforward.

                std::array<float, 2> written{};
                for (size_t c = 0; c < channels; ++c) {
                    const float in = args.inputs[0].channels[c][i];
                    const float echo = line.interpolated(c, wanted);
                    lowpass[c] = echo + p * (lowpass[c] - echo);
                    written[c] = in + loop * amount * lowpass[c];
                    args.output().channels[c][i] = in + amount * (echo + loop * (lowpass[c] - echo));
                }
                line.push(written);
            }
        });
    }

    int64_t tailSamples() const override {
        const double samples = delaySamples(delay.value()) + 2;
        const double amount = std::fabs(feedback.value()) / 100;
        if (amount == 0) return 0;
        const bool feedsBack = mode.value() == 0 || modeFade.target() == 0 || modeFade.active();
        if (!feedsBack) return static_cast<int64_t>(std::ceil(samples));
        // The damping filter lengthens every round trip.
        const double p = pole(damping.value());
        const double rounds = std::max(1.0, std::log(1e-6) / std::log(amount));
        return static_cast<int64_t>(std::ceil((samples + p / (1 - p)) * rounds));
    }

private:
    double delaySamples(double milliseconds) const {
        return std::clamp(milliseconds * sampleRate / 1000, minDelay, maxDelay);
    }

    double pole(double hz) const {
        return hz >= 20000 ? 0 : std::exp(-2 * std::numbers::pi * hz / sampleRate);
    }

    const Setting& delay;
    const Setting& feedback;
    const Setting& mode;
    const Setting& damping;
    double sampleRate = 48000;
    double maxDelay = minDelay;
    DelayLine line;
    std::array<float, 2> lowpass{};
    Crossfade modeFade;
};

}  // namespace

std::unique_ptr<Block> makeComb(const Settings& settings) { return std::make_unique<Comb>(settings); }

}  // namespace react2ap
