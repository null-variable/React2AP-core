#include <algorithm>
#include <array>
#include <cmath>

#include "blocks/registry.h"
#include "dsp/crossfade.h"
#include "dsp/fast_tanh.h"
#include "dsp/glide.h"
#include "dsp/one_pole.h"

namespace react2ap {
namespace {

constexpr double tapeCutoff = 12000;
constexpr double dcCutoff = 10;

using Samples = std::array<float, controlInterval>;

enum class Curve { tanh, tape, tube, hardClip, fold };

// Without the offset that the bias itself adds, so that silence stays silent.
template <typename F>
void applyCurve(F&& f, const Samples& input, const Samples& bias, Samples& output, int count) {
    for (size_t i = 0; i < static_cast<size_t>(count); ++i) output[i] = f(input[i] + bias[i]) - f(bias[i]);
}

void applyCurve(Curve curve, const Samples& input, const Samples& bias, Samples& output, int count) {
    switch (curve) {
        case Curve::tanh: return applyCurve(fastTanh, input, bias, output, count);
        case Curve::tape:
            return applyCurve([](float x) { return x / (1 + std::fabs(x)); }, input, bias, output, count);
        case Curve::tube:
            return applyCurve([](float x) { return x >= 0 ? fastTanh(x) : x / (1 - 0.5f * x); }, input, bias, output,
                              count);
        case Curve::hardClip:
            return applyCurve([](float x) { return std::clamp(x, -1.0f, 1.0f); }, input, bias, output, count);
        case Curve::fold:  // A triangle wave with a period of 4.
            return applyCurve(
                [](float x) {
                    const float t = (x + 1) * 0.25f;
                    return 1 - std::fabs(4 * (t - std::floor(t)) - 2);
                },
                input, bias, output, count);
    }
}

class Saturator final : public Block {
public:
    explicit Saturator(const Settings& settings)
        : drive(settings["drive"]),
          curve(settings["curve"]),
          bias(settings["bias"]),
          output(settings["output"]),
          compensate(settings["compensate"]) {}

    void prepare(const PrepareInfo& info) override {
        sampleRate = info.sampleRate;
        tapeCoefficient = OnePole::coefficient(tapeCutoff, sampleRate);
        dcCoefficient = OnePole::coefficient(dcCutoff, sampleRate);
        for (auto* fade : {&curveFade, &dcFade, &compensateFade}) fade->prepare(sampleRate);
        reset();
    }

    void reset() override {
        curveFade.snap(curve.value());
        dcFade.snap(bias.value() != 0);
        compensateFade.snap(compensate.value());
        tapeFilters = {};
        dcFilters = {};
    }

    void process(const ProcessArgs& args) override {
        const auto channels = static_cast<size_t>(args.output().channelCount);
        forEachSegment(args.phase, args.frames, [&](int segment, int first, int count, int phase) {
            if (phase == 0) startSegment(segment);

            const Glide driveGain = driveGlide.glide(drive, segment), outputGain = outputGlide.glide(output, segment);
            const Glide offset(bias.segmentStart(segment) / 100, bias.segmentEnd(segment) / 100);
            Samples gains, offsets, levels;
            for (int i = 0; i < count; ++i) {
                const auto at = static_cast<size_t>(i);
                gains[at] = driveGain(phase + i);
                offsets[at] = offset(phase + i);
                const float share = compensateFade.next(compensate.value());
                levels[at] = outputGain(phase + i) * (1 + (1 / gains[at] - 1) * share);
            }

            const bool blocksDc = dcFade.active() || dcFade.target() != 0;
            for (size_t c = 0; c < channels; ++c) {
                const float* in = args.inputs[0].channels[c] + first;
                float* out = args.output().channels[c] + first;
                Samples driven, shaped;
                for (size_t i = 0; i < static_cast<size_t>(count); ++i) driven[i] = in[i] * gains[i];
                shape(c, curveFade.target(), driven, offsets, shaped, count);
                if (curveFade.active()) {
                    Samples old;
                    shape(c, curveFade.source(), driven, offsets, old, count);
                    for (int i = 0; i < count; ++i) {
                        const auto at = static_cast<size_t>(i);
                        shaped[at] = old[at] + (shaped[at] - old[at]) * curveFade.progress(i);
                    }
                }
                if (blocksDc)
                    for (int i = 0; i < count; ++i) {
                        const auto from = static_cast<float>(dcFade.source()), to = static_cast<float>(dcFade.target());
                        float& sample = shaped[static_cast<size_t>(i)];
                        sample -= dcFilters[c].lowpass(sample, dcCoefficient) * (from + (to - from) * dcFade.progress(i));
                    }
                for (size_t i = 0; i < static_cast<size_t>(count); ++i) out[i] = shaped[i] * levels[i];
            }
            curveFade.advance(count);
            dcFade.advance(count);
        });
    }

    // Only the filters ring.
    int64_t tailSamples() const override {
        if (dcFade.active() || dcFade.target() != 0) return OnePole::decaySamples(dcCutoff, sampleRate, 160);
        return isTape(curveFade.target()) ? OnePole::decaySamples(tapeCutoff, sampleRate, 160) : 0;
    }

private:
    static bool isTape(double index) { return static_cast<Curve>(static_cast<int>(index)) == Curve::tape; }

    // Fades only start at grid points, so that the output does not depend on the buffer size.
    void startSegment(int segment) {
        if (!curveFade.active() && curveFade.target() != curve.value()) {
            curveFade.request(curve.value());
            if (isTape(curveFade.target())) tapeFilters = {};
        }
        const bool biased = bias.segmentStart(segment) != 0 || bias.segmentEnd(segment) != 0;
        if (!dcFade.active() && biased != (dcFade.target() != 0)) {
            if (biased) dcFilters = {};
            dcFade.request(biased);
        }
    }

    void shape(size_t channel, double index, const Samples& input, const Samples& offsets, Samples& result, int count) {
        applyCurve(static_cast<Curve>(static_cast<int>(index)), input, offsets, result, count);
        if (!isTape(index)) return;
        for (size_t i = 0; i < static_cast<size_t>(count); ++i)
            result[i] = tapeFilters[channel].lowpass(result[i], tapeCoefficient);
    }

    const Setting& drive;
    const Setting& curve;
    const Setting& bias;
    const Setting& output;
    const Setting& compensate;
    GainGlide driveGlide, outputGlide;
    Crossfade curveFade, dcFade, compensateFade;
    std::array<OnePole, 2> tapeFilters, dcFilters;
    double sampleRate = 48000;
    float tapeCoefficient = 0, dcCoefficient = 0;
};

}  // namespace

std::unique_ptr<Block> makeSaturator(const Settings& settings) { return std::make_unique<Saturator>(settings); }

}  // namespace react2ap
