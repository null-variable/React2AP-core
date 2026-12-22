#include <cmath>
#include <numbers>

#include "blocks/registry.h"
#include "dsp/crossfade.h"
#include "dsp/svf.h"

namespace react2ap {
namespace {

// Works on the difference it makes to mid and side, so neutral settings return the input exactly.
class Stereo final : public Block {
public:
    explicit Stereo(const Settings& settings)
        : width(settings["width"]),
          swap(settings["swap"]),
          mono(settings["mono"]),
          bassMono(settings["bassMono"]),
          bassFrequency(settings["bassMonoFrequency"]),
          convert(settings["convert"]) {}

    void prepare(const PrepareInfo& info) override {
        sampleRate = info.sampleRate;
        for (auto* fade : {&swapFade, &monoFade, &bassFade}) fade->prepare(sampleRate);
        reset();
    }

    void reset() override {
        swapFade.snap(swap.value());
        monoFade.snap(mono.value());
        bassFade.snap(bassMono.value());
        resetFilters();
        cachedFrequency = bassFrequency.value();
        cachedCoefficients = coefficients(cachedFrequency);
    }

    void process(const ProcessArgs& args) override {
        if (!bassFrequency.moving && bassFrequency.value() != cachedFrequency) {
            cachedFrequency = bassFrequency.value();
            cachedCoefficients = coefficients(cachedFrequency);
        }
        const auto& in = args.inputs[0].channels;
        const auto& out = args.output().channels;
        const int conversion = static_cast<int>(convert.value());  // none, lrToMs, msToLr

        forEachSegment(args.phase, args.frames, [&](int segment, int first, int count, int phase) {
            const bool moving = bassFrequency.moving;
            const auto start = moving ? coefficients(bassFrequency.segmentStart(segment)) : cachedCoefficients;
            const auto end = moving ? coefficients(bassFrequency.segmentEnd(segment)) : cachedCoefficients;
            const float widthStart = static_cast<float>(width.segmentStart(segment) / 100);
            const float widthChange = static_cast<float>(width.segmentEnd(segment) / 100) - widthStart;

            for (int i = first; i < first + count; ++i) {
                const float t = static_cast<float>(phase + i - first) / static_cast<float>(controlInterval);
                const float swapped = swapFade.next(swap.value());
                const float inLeft = in[0][i], inRight = in[1][i];
                float left = inLeft + (inRight - inLeft) * swapped;
                float right = inRight + (inLeft - inRight) * swapped;

                const float mid = (left + right) * 0.5f;
                const float side = (left - right) * 0.5f;
                float newMid = mid;
                float newSide = side;

                if (bassFade.target() == 0 && !bassFade.active()) resetFilters();
                const float bass = bassFade.next(bassMono.value());
                if (bass > 0 || bassFade.active()) {
                    const auto c = moving ? SvfCoefficients::blend(start, end, t) : cachedCoefficients;
                    // The all-pass gives mid the phase that the crossover gives the side's high band.
                    const float midOut = mid - 2 * c.k * midFilter.process(mid, c).band;
                    const float sideOut = sideFilter2.process(sideFilter1.process(side, c).high, c).high;
                    newMid += (midOut - mid) * bass;
                    newSide += (sideOut - side) * bass;
                }
                newSide *= (widthStart + widthChange * t) * (1 - monoFade.next(mono.value()));

                left += (newMid - mid) + (newSide - side);
                right += (newMid - mid) - (newSide - side);
                if (conversion != 0) {
                    const float scale = conversion == 1 ? 0.5f : 1.0f;
                    const float sum = (left + right) * scale;
                    right = (left - right) * scale;
                    left = sum;
                }
                out[0][i] = left;
                out[1][i] = right;
            }
        });
    }

    int64_t tailSamples() const override {
        if (bassMono.value() == 0 && bassFade.target() == 0) return 0;
        // Decay of the filter's poles by 120 dB, plus a half more because the side filter doubles them.
        const double decayPerSecond = 2 * std::numbers::pi * bassFrequency.value() / std::numbers::sqrt2;
        return static_cast<int64_t>(std::ceil(1.5 * std::log(1e6) * sampleRate / decayPerSecond));
    }

private:
    SvfCoefficients coefficients(double hz) const {
        return SvfCoefficients::make(hz, std::numbers::sqrt2, sampleRate);
    }

    void resetFilters() {
        midFilter.reset();
        sideFilter1.reset();
        sideFilter2.reset();
    }

    const Setting& width;
    const Setting& swap;
    const Setting& mono;
    const Setting& bassMono;
    const Setting& bassFrequency;
    const Setting& convert;
    double sampleRate = 48000;
    Crossfade swapFade, monoFade, bassFade;
    Svf midFilter, sideFilter1, sideFilter2;
    double cachedFrequency = 0;
    SvfCoefficients cachedCoefficients;
};

}  // namespace

std::unique_ptr<Block> makeStereo(const Settings& settings) { return std::make_unique<Stereo>(settings); }

}  // namespace react2ap
