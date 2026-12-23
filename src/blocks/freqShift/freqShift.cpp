#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>

#include "blocks/carrier.h"
#include "blocks/registry.h"
#include "dsp/glide.h"
#include "dsp/hilbert.h"

namespace react2ap {
namespace {

constexpr double lowestHz = 40;
constexpr double edgeHz = 20;

// Takes 0 Hz and half the sample rate out of the feedback. The two copies of the signal are not 90
// degrees apart there, so the shifter is up to 3 dB louder and the loop would grow.
class EdgeCut {
public:
    void prepare(double sampleRate) {
        const double t = std::tan(2 * std::numbers::pi * edgeHz / sampleRate);
        pole = (1 - t) / (1 + t);
        longestDelay = 1 / t;
        reset();
    }

    void reset() { inputs = outputs = {}; }

    double process(double input) {
        const double out = (1 + pole) / 2 * (input - inputs[1]) + pole * outputs[1];
        inputs = {input, inputs[0]};
        outputs = {out, outputs[0]};
        return out;
    }

    double delay() const { return longestDelay; }

private:
    double pole = 0, longestDelay = 0;
    std::array<double, 2> inputs{}, outputs{};  // The newest first.
};

class FreqShift final : public Block {
public:
    explicit FreqShift(const Settings& settings)
        : shift(settings["shift"]), feedback(settings["feedback"]), mix(settings["mix"]) {}

    void prepare(const PrepareInfo& info) override {
        carrier.prepare(info.sampleRate);
        for (auto& channel : channels) {
            channel.hilbert.prepare(info.sampleRate, lowestHz);
            channel.cut.prepare(info.sampleRate);
        }
        reset();
    }

    void reset() override {
        carrier.reset();
        for (auto& channel : channels) {
            channel.hilbert.reset();
            channel.cut.reset();
            channel.returned = 0;
        }
    }

    void process(const ProcessArgs& args) override {
        const auto& input = args.inputs[0];
        const auto& output = args.output();
        forEachSegment(args.phase, args.frames, [&](int segment, int first, int count, int phase) {
            const Glide hertz(shift, segment);
            const Glide amount(feedback.segmentStart(segment) / 100, feedback.segmentEnd(segment) / 100);
            const Glide wet(mix.segmentStart(segment) / 100, mix.segmentEnd(segment) / 100);
            for (int i = 0; i < count; ++i) {
                const int at = phase + i;
                const double angle = 2 * std::numbers::pi *
                                     carrier.next(input.channels[0][first + i], input.channels[1][first + i],
                                                  static_cast<double>(hertz(at)));
                const double cosine = std::cos(angle), sine = std::sin(angle);
                for (size_t c = 0; c < static_cast<size_t>(output.channelCount); ++c) {
                    auto& channel = channels[c];
                    const float in = input.channels[c][first + i];
                    const double back = channel.returned * static_cast<double>(amount(at));
                    const auto parts = channel.hilbert.process(static_cast<double>(in) + back);
                    const double shifted = parts.real * cosine - parts.imaginary * sine;
                    channel.returned = channel.cut.process(shifted);
                    output.channels[c][first + i] = in + (static_cast<float>(shifted) - in) * wet(at);
                }
            }
        });
    }

    int64_t tailSamples() const override {
        const auto& channel = channels[0];
        const double amount = feedback.value() / 100;
        const double trips = amount > 0 ? 1 + std::log(1e-6) / std::log(amount) : 0;
        return static_cast<int64_t>(
            std::ceil(channel.hilbert.decay() + trips * (channel.hilbert.delay() + channel.cut.delay() + 1)));
    }

private:
    struct Channel {
        Hilbert hilbert;
        EdgeCut cut;
        double returned = 0;
    };

    const Setting& shift;
    const Setting& feedback;
    const Setting& mix;
    Carrier carrier;
    std::array<Channel, 2> channels;
};

}  // namespace

std::unique_ptr<Block> makeFreqShift(const Settings& settings) { return std::make_unique<FreqShift>(settings); }

}  // namespace react2ap
