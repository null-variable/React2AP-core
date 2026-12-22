#include <algorithm>
#include <array>
#include <cmath>
#include <memory>
#include <numbers>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "blocks/registry.h"
#include "dsp/adaptive_fir.h"
#include "dsp/crossfade.h"
#include "dsp/filter.h"
#include "dsp/svf.h"
#include "engine/signal_path.h"

namespace react2ap {
namespace {

constexpr size_t maxSplits = 5;

struct Splits {
    std::array<double, maxSplits> frequencies{};
    size_t count = 0;
    int slope = 0;  // Option index: 12, 24 or 48 dB per octave.

    bool operator==(const Splits&) const = default;
};

using Bands = std::array<SegmentBuffer, maxSplits + 1>;

// Linkwitz-Riley filters. Each split sends its low part to a band and its high part to the next
// split. All-passes give the lower bands the phase of the later splits, so that the sum stays flat.
class SplitTree {
public:
    void start(int newSlope) {
        slope = newSlope;
        designed = false;
        for (auto& split : states) split = {};
    }

    int currentSlope() const { return slope; }
    double decaySamples() const { return decay; }

    void moveTo(const Splits& wanted, double sampleRate) {
        if (designed && wanted.frequencies == frequencies) return;
        frequencies = wanted.frequencies;
        coefficients = design(wanted, sampleRate);
        designed = true;
        decay = 0;
        for (size_t n = 0; n < wanted.count; ++n) {
            const double g = std::tan(std::numbers::pi * std::min(wanted.frequencies[n] / sampleRate, 0.49));
            for (const double k : dampings()) {
                const double radius = std::sqrt((1 - g * k + g * g) / (1 + g * k + g * g));
                // Twice, because every pole is double.
                if (radius > 0) decay += 2 * std::log(1e8) / -std::log(radius);
            }
        }
    }

    void process(const SegmentBuffer& input, Bands& bands, size_t channels, const Splits& start, const Splits& end,
                 int phase, int count, double sampleRate) {
        moveTo(start, sampleRate);
        const bool moving = !(start.frequencies == end.frequencies);
        const auto next = moving ? design(end, sampleRate) : coefficients;
        SegmentBuffer rest = input;
        for (size_t n = 0; n < start.count; ++n)
            for (int i = 0; i < count; ++i) {
                auto c = coefficients[n];
                if (moving) {
                    const float t = static_cast<float>(phase + i) / static_cast<float>(controlInterval);
                    for (size_t s = 0; s < c.size(); ++s) c[s] = SvfCoefficients::blend(c[s], next[n][s], t);
                }
                const auto at = static_cast<size_t>(i);
                for (size_t channel = 0; channel < channels; ++channel) {
                    split(states[n][channel], c, rest[channel][at], bands[n][channel][at]);
                    for (size_t b = 0; b < n; ++b) allpass(states[n][channel].lower[b], c, bands[b][channel][at]);
                }
            }
        bands[start.count] = rest;
        if (moving && phase + count == controlInterval) moveTo(end, sampleRate);
    }

private:
    using Sections = std::array<SvfCoefficients, 2>;

    struct State {
        std::array<Svf, 4> low, high;                             // `high` starts at its second filter.
        std::array<std::array<Svf, 2>, maxSplits - 1> lower;  // All-passes of the bands below.
    };

    // 1/Q of each different section. 12 dB is one filter with two equal real poles.
    std::span<const double> dampings() const {
        static constexpr double all[] = {2, std::numbers::sqrt2, 1.8477590650225735, 0.7653668647301796};
        if (slope == 2) return {all + 2, 2};
        return {all + slope, 1};
    }

    std::array<Sections, maxSplits> design(const Splits& splits, double sampleRate) const {
        std::array<Sections, maxSplits> out;
        const auto k = dampings();
        for (size_t n = 0; n < splits.count; ++n)
            for (size_t s = 0; s < k.size(); ++s)
                out[n][s] = SvfCoefficients::make(splits.frequencies[n], k[s], sampleRate);
        return out;
    }

    // Leaves the high part in `sample`.
    void split(State& state, const Sections& c, float& sample, float& low) const {
        const auto first = state.low[0].process(sample, c[0]);
        low = first.low;
        if (slope == 0) {
            sample = -first.high;  // The two halves of 12 dB are in opposite phase.
            return;
        }
        float high = first.high;
        const size_t stages = slope == 1 ? 2 : 4;
        for (size_t s = 1; s < stages; ++s) {
            const auto& section = c[slope == 1 ? 0 : s % 2];
            low = state.low[s].process(low, section).low;
            high = state.high[s].process(high, section).high;
        }
        sample = high;
    }

    // What the low and high parts of a split add up to.
    void allpass(std::array<Svf, 2>& state, const Sections& c, float& sample) const {
        if (slope == 0) {
            const auto out = state[0].process(sample, c[0]);
            sample = out.low - out.high;
            return;
        }
        for (size_t s = 0; s < static_cast<size_t>(slope); ++s)
            sample -= 2 * c[s].k * state[s].process(sample, c[s]).band;
    }

    int slope = 0;
    bool designed = false;
    std::array<double, maxSplits> frequencies{};
    std::array<Sections, maxSplits> coefficients;  // For `frequencies`.
    double decay = 0;
    std::array<std::array<State, 2>, maxSplits> states;
};

// One low-pass for each split, with the magnitude of the Linkwitz-Riley filter.
class LowpassDesigner {
public:
    LowpassDesigner(const FirLayout& layout, double rate)
        : sampleRate(rate), loader(layout), response(loader.responseSize()) {}

    void design(const Splits& splits, std::span<FirKernels> out) {
        const double order = 2 << splits.slope;
        for (size_t n = 0; n < out.size(); ++n) {
            const double step = sampleRate / 2 / static_cast<double>(response.size() - 1) / splits.frequencies[n];
            for (size_t i = 0; i < response.size(); ++i)
                response[i] = 1 / (1 + std::pow(static_cast<double>(i) * step, order));
            loader.load(response, 0, out[n]);
            out[n].route = {{{0, FirKernels::none}, {FirKernels::none, 0}}};
        }
    }

private:
    double sampleRate;
    LinearPhaseLoader loader;
    std::vector<double> response;
};

class Crossover final : public Block {
public:
    explicit Crossover(const Settings& settings) : slope(settings["slope"]), phase(settings["phase"]) {
        const int bandCount = static_cast<int>(settings["bands"].value());
        for (int n = 1; n < bandCount; ++n) frequencies.push_back(&settings["split" + std::to_string(n)]);
    }

    void prepare(const PrepareInfo& info) override {
        sampleRate = info.sampleRate;
        channels = static_cast<size_t>(info.outputChannels);
        fade.prepare(sampleRate);
        linear.reset();
        if (phase.value() != 0) {
            const int length = 2 * static_cast<int>(std::lround(2048 * sampleRate / 48000));
            linear = std::make_unique<Fir>(length, info.outputChannels, sampleRate, static_cast<int>(frequencies.size()),
                                           1, at(0, false));
            dry.prepare(linear->latency(), info.outputChannels, controlInterval);
        }
        reset();
    }

    void reset() override {
        if (linear) {
            linear->reset();
            dry.reset();
            return;
        }
        const auto splits = at(0, false);
        current.start(splits.slope);
        current.moveTo(splits, sampleRate);
        fade.snap(0);
    }

    void process(const ProcessArgs& args) override {
        forEachSegment(args.phase, args.frames, [&](int segment, int first, int count, int segmentPhase) {
            SegmentBuffer input;
            for (size_t c = 0; c < channels; ++c) std::copy_n(args.inputs[0].channels[c] + first, count, input[c].begin());
            Bands bands;
            const auto start = at(segment, false);
            if (linear) {
                if (segmentPhase == 0) linear->update(start, args.offline);
                splitLinear(input, bands, count);
            } else {
                splitMinimum(input, bands, start, at(segment, true), segmentPhase, count);
            }
            for (size_t b = 0; b < args.outputs.size(); ++b)
                for (size_t c = 0; c < channels; ++c)
                    std::copy_n(bands[b][c].begin(), count, args.outputs[b].channels[c] + first);
        });
    }

    int latencySamples() const override { return linear ? linear->latency() : 0; }

    int64_t tailSamples() const override {
        if (linear) return linear->latency();  // The second half of the FIR.
        const double samples = fade.active() ? std::max(current.decaySamples(), previous.decaySamples())
                                             : current.decaySamples();
        return static_cast<int64_t>(std::ceil(samples));
    }

private:
    using Fir = AdaptiveFir<LowpassDesigner, Splits>;

    Splits at(int segment, bool atEnd) const {
        Splits out;
        out.slope = static_cast<int>(slope.value());
        for (const auto* s : frequencies) {
            double frequency = atEnd ? s->segmentEnd(segment) : s->segmentStart(segment);
            if (out.count > 0) frequency = std::max(frequency, out.frequencies[out.count - 1] * 1.05);
            out.frequencies[out.count++] = frequency;
        }
        return out;
    }

    void splitMinimum(const SegmentBuffer& input, Bands& bands, const Splits& start, const Splits& end,
                      int segmentPhase, int count) {
        if (segmentPhase == 0 && !fade.active() && start.slope != current.currentSlope()) {
            std::swap(previous, current);
            current.start(start.slope);
            fade.request(1 - fade.target());
        }
        current.process(input, bands, channels, start, end, segmentPhase, count, sampleRate);
        if (!fade.active()) return;
        Bands old;
        previous.process(input, old, channels, start, end, segmentPhase, count, sampleRate);
        for (size_t b = 0; b <= start.count; ++b)
            for (size_t c = 0; c < channels; ++c)
                for (int i = 0; i < count; ++i) {
                    const auto s = static_cast<size_t>(i);
                    bands[b][c][s] = old[b][c][s] + (bands[b][c][s] - old[b][c][s]) * fade.progress(i);
                }
        fade.advance(count);
    }

    // Every band is the difference of two neighbouring low-passes, so they add up to the input.
    void splitLinear(const SegmentBuffer& input, Bands& bands, int count) {
        const std::array<const float*, 2> in{input[0].data(), input[1].data()};
        const size_t splits = frequencies.size();
        for (size_t n = 0; n < splits; ++n) linear->process(n, in, {bands[n][0].data(), bands[n][1].data()}, count);
        const auto delayed = dry.run({in, static_cast<int>(channels), false}, count);
        for (size_t c = 0; c < channels; ++c)
            for (size_t i = 0; i < static_cast<size_t>(count); ++i) {
                bands[splits][c][i] = delayed.channels[c][i] - bands[splits - 1][c][i];
                for (size_t n = splits - 1; n > 0; --n) bands[n][c][i] -= bands[n - 1][c][i];
            }
    }

    const Setting& slope;
    const Setting& phase;
    std::vector<const Setting*> frequencies;
    double sampleRate = 48000;
    size_t channels = 1;
    SplitTree current, previous;
    Crossfade fade;
    std::unique_ptr<Fir> linear;  // Null in minimum phase.
    AlignmentDelay dry;           // Only in linear phase.
};

}  // namespace

std::unique_ptr<Block> makeCrossover(const Settings& settings) { return std::make_unique<Crossover>(settings); }

}  // namespace react2ap
