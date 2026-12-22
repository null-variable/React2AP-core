#include <algorithm>
#include <array>
#include <cmath>

#include "blocks/registry.h"
#include "dsp/crossfade.h"
#include "dsp/filter_design.h"

namespace react2ap {
namespace {

constexpr size_t formantCount = 5;

struct Vowel {
    std::array<double, formantCount> frequency;  // Hz
    std::array<double, formantCount> gain;       // dB
};

// Formants of a tenor voice. Part of block version 1: changing a value needs a new version.
constexpr Vowel vowels[] = {
    {{650, 1080, 2650, 2900, 3250}, {0, -6, -7, -8, -22}},     // a
    {{400, 1700, 2600, 3200, 3580}, {0, -14, -12, -14, -20}},  // e
    {{290, 1870, 2800, 3250, 3540}, {0, -15, -18, -20, -30}},  // i
    {{400, 800, 2600, 2800, 3000}, {0, -10, -12, -12, -26}},   // o
    {{350, 600, 2700, 2900, 3300}, {0, -20, -17, -14, -26}},   // u
};

Vowel blend(const Vowel& a, const Vowel& b, double t) {
    Vowel out;
    for (size_t i = 0; i < formantCount; ++i) {
        out.frequency[i] = a.frequency[i] * std::pow(b.frequency[i] / a.frequency[i], t);
        out.gain[i] = a.gain[i] + (b.gain[i] - a.gain[i]) * t;
    }
    return out;
}

class FormantFilter final : public Block {
public:
    explicit FormantFilter(const Settings& settings)
        : vowelA(settings["vowelA"]),
          vowelB(settings["vowelB"]),
          morph(settings["morph"]),
          shift(settings["shift"]),
          q(settings["q"]) {}

    void prepare(const PrepareInfo& info) override {
        sampleRate = info.sampleRate;
        fadeA.prepare(sampleRate);
        fadeB.prepare(sampleRate);
        reset();
    }

    void reset() override {
        fadeA.snap(vowelA.value());
        fadeB.snap(vowelB.value());
        for (auto& formant : states)
            for (auto& state : formant) state.reset();
        end = design(0, false);
        start = end;
        fresh = true;
    }

    void process(const ProcessArgs& args) override {
        const auto channels = static_cast<size_t>(args.output().channelCount);
        forEachSegment(args.phase, args.frames, [&](int segment, int first, int count, int phase) {
            // A new vowel glides in: the formants move there instead of a second set fading in.
            if (phase == 0 || fresh) {
                fadeA.request(vowelA.value());
                fadeB.request(vowelB.value());
                const bool moving = fadeA.active() || fadeB.active() || morph.moving || shift.moving || q.moving;
                start = end;
                fadeA.advance(controlInterval);
                fadeB.advance(controlInterval);
                if (moving || !settled) end = design(segment, true);
                settled = !moving;
                fresh = false;
            }
            for (int i = first; i < first + count; ++i) {
                const float t = static_cast<float>(phase + i - first) / static_cast<float>(controlInterval);
                const std::array<float, 2> in{args.inputs[0].channels[0][i], args.inputs[0].channels[1][i]};
                std::array<float, 2> sum{};
                for (size_t f = 0; f < formantCount; ++f) {
                    const auto c = SectionCoefficients::blend(start.sections[f], end.sections[f], t);
                    for (size_t channel = 0; channel < channels; ++channel) {
                        const auto out = states[f][channel].process(in[channel], c.svf);
                        sum[channel] += c.low * out.low + c.band * out.band + c.high * out.high;
                    }
                }
                for (size_t channel = 0; channel < channels; ++channel) args.output().channels[channel][i] = sum[channel];
            }
        });
    }

    int64_t tailSamples() const override {
        return static_cast<int64_t>(std::ceil(std::max(start.decaySamples, end.decaySamples)));
    }

private:
    struct Design {
        std::array<SectionCoefficients, formantCount> sections;
        double decaySamples = 0;
    };

    static Vowel faded(const Crossfade& fade) {
        return blend(vowels[static_cast<size_t>(fade.source())], vowels[static_cast<size_t>(fade.target())],
                     static_cast<double>(fade.progress()));
    }

    Design design(int segment, bool atEnd) const {
        const auto at = [&](const Setting& s) { return atEnd ? s.segmentEnd(segment) : s.segmentStart(segment); };
        const auto vowel = blend(faded(fadeA), faded(fadeB), at(morph) / 100);
        const double ratio = std::pow(2.0, at(shift) / 12);
        Design out;
        for (size_t f = 0; f < formantCount; ++f) {
            const auto filter = designFilter({FilterType::bandpass}, {vowel.frequency[f] * ratio, at(q), 0}, sampleRate);
            const auto gain = static_cast<float>(std::pow(10.0, vowel.gain[f] / 20));
            auto& section = out.sections[f];
            section = filter.sections[0];
            section.low *= gain;
            section.band *= gain;
            section.high *= gain;
            out.decaySamples = std::max(out.decaySamples, filter.decaySamples);
        }
        return out;
    }

    const Setting& vowelA;
    const Setting& vowelB;
    const Setting& morph;
    const Setting& shift;
    const Setting& q;
    double sampleRate = 48000;
    Crossfade fadeA, fadeB;
    std::array<std::array<Svf, 2>, formantCount> states;
    Design start, end;  // At the grid points around the current sample.
    bool fresh = true;
    bool settled = false;  // True while `end` already belongs to resting settings.
};

}  // namespace

std::unique_ptr<Block> makeFormantFilter(const Settings& settings) { return std::make_unique<FormantFilter>(settings); }

}  // namespace react2ap
