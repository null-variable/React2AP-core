#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

#include "blocks/registry.h"
#include "blocks/reverb/tank.h"
#include "dsp/crossfade.h"
#include "dsp/cut_filters.h"
#include "dsp/delay_line.h"
#include "dsp/glide.h"

namespace react2ap {
namespace {

constexpr double algorithmFadeMilliseconds = 200;
constexpr double predelayFadeMilliseconds = 50;

using Pair = ReverbTank::Pair;

class Reverb final : public Block {
public:
    explicit Reverb(const Settings& settings)
        : algorithm(settings["algorithm"]),
          size(settings["size"]),
          decay(settings["decay"]),
          predelay(settings["predelay"]),
          damping(settings["damping"]),
          lowDecay(settings["lowDecay"]),
          diffusion(settings["diffusion"]),
          modulation(settings["modulation"]),
          width(settings["width"]),
          cuts(settings["lowCut"], settings["highCut"]),
          freeze(settings["freeze"]),
          mix(settings["mix"]) {}

    void prepare(const PrepareInfo& info) override {
        sampleRate = info.sampleRate;
        line.prepare(static_cast<int>(std::ceil(predelay.maximum * sampleRate / 1000)) + 2, 1);
        for (auto& tank : tanks) tank.prepare(sampleRate);
        algorithmFade.prepare(sampleRate, algorithmFadeMilliseconds);
        predelayFade.prepare(sampleRate, predelayFadeMilliseconds);
        freezeFade.prepare(sampleRate);
        cuts.prepare(sampleRate);
        reset();
    }

    void reset() override {
        line.reset();
        cuts.reset();
        algorithmFade.snap(algorithm.value());
        predelayFade.snap(predelaySamples(0));
        freezeFade.snap(freeze.value());
        sounding = false;
        clock = 0;
        newest = 0;
        tanks[newest].reset(static_cast<size_t>(algorithm.value()), valuesAtEnd(0), clock);
    }

    void process(const ProcessArgs& args) override {
        const auto& input = args.inputs[0];
        const auto& output = args.output();
        const auto second = static_cast<size_t>(input.channelCount - 1);
        forEachSegment(args.phase, args.frames, [&](int segment, int first, int count, int phase) {
            if (phase == 0) startSegment(segment);
            cuts.setSegment(segment, phase);
            const Glide side(width.segmentStart(segment) / 100, width.segmentEnd(segment) / 100);
            const Glide wet(mix.segmentStart(segment) / 100, mix.segmentEnd(segment) / 100);

            for (int i = 0; i < count; ++i) {
                const int at = phase + i;
                const Pair in{input.channels[0][first + i], input.channels[second][first + i]};
                sounding = sounding || std::max(std::fabs(in[0]), std::fabs(in[1])) >= silenceLevel;

                line.push(in);
                const Pair late = readPredelay(i);
                Pair ringing = tanks[newest].process(late, at);
                if (algorithmFade.active()) {
                    const Pair old = tanks[1 - newest].process(late, at);
                    for (size_t c = 0; c < 2; ++c)
                        ringing[c] = old[c] + (ringing[c] - old[c]) * algorithmFade.progress(i);
                }

                const float middle = (ringing[0] + ringing[1]) * 0.5f;
                const float difference = (ringing[0] - ringing[1]) * 0.5f * side(at);
                const Pair wide{middle + difference, middle - difference};
                const float amount = wet(at);
                for (size_t c = 0; c < 2; ++c)
                    output.channels[c][first + i] = in[c] * (1 - amount) + cuts.run(c, wide[c], at, i) * amount;
            }
            algorithmFade.advance(count);
            predelayFade.advance(count);
            freezeFade.advance(count);
            cuts.advance(count);
        });
    }

    int64_t tailSamples() const override {
        if (freeze.value() != 0 || freezeFade.target() != 0 || freezeFade.active()) return infiniteTail;
        int64_t longest = tanks[newest].tailSamples();
        if (algorithmFade.active()) longest = std::max(longest, tanks[1 - newest].tailSamples());
        const double late = std::max({predelayFade.source(), predelayFade.target(), predelaySamples(0)});
        return longest + static_cast<int64_t>(late) + cuts.lowCutTail();
    }

private:
    double predelaySamples(int segment) const {
        return std::round(predelay.segmentStart(segment) * sampleRate / 1000);
    }

    // The newest sample has age 1, so there is no delay at 0 ms.
    Pair readPredelay(int ahead) const {
        const int age = 1 + static_cast<int>(predelayFade.target());
        Pair out{line.at(0, age), line.at(1, age)};
        if (predelayFade.active()) {
            const int oldAge = 1 + static_cast<int>(predelayFade.source());
            for (size_t c = 0; c < 2; ++c) {
                const float old = line.at(c, oldAge);
                out[c] = old + (out[c] - old) * predelayFade.progress(ahead);
            }
        }
        return out;
    }

    ReverbValues valuesAtEnd(int segment) const {
        const double frozen = freezeFade.source() + (freezeFade.target() - freezeFade.source()) *
                                                        static_cast<double>(freezeFade.progress(controlInterval));
        return {size.segmentEnd(segment),    decay.segmentEnd(segment),     lowDecay.segmentEnd(segment),
                damping.segmentEnd(segment), diffusion.segmentEnd(segment), modulation.segmentEnd(segment),
                frozen};
    }

    // Everything here only changes at grid points, so that the output does not depend on the buffer size.
    void startSegment(int segment) {
        // Fades, glides and the modulation start with the first sound. The first call may come earlier,
        // depending on the buffer size.
        if (!sounding) {
            algorithmFade.snap(algorithm.value());
            predelayFade.snap(predelaySamples(segment));
            freezeFade.snap(freeze.value());
            tanks[newest].settle(static_cast<size_t>(algorithm.value()), valuesAtEnd(segment), clock);
            return;
        }
        predelayFade.request(predelaySamples(segment));
        freezeFade.request(freeze.value());
        clock += controlInterval;

        const auto values = valuesAtEnd(segment);
        const bool fading = algorithmFade.active();
        algorithmFade.request(algorithm.value());
        if (!fading && algorithmFade.active()) {
            newest = 1 - newest;
            tanks[newest].reset(static_cast<size_t>(algorithm.value()), values, clock);
        } else {
            tanks[newest].startSegment(values, clock);
        }
        if (algorithmFade.active()) tanks[1 - newest].startSegment(values, clock);
    }

    const Setting& algorithm;
    const Setting& size;
    const Setting& decay;
    const Setting& predelay;
    const Setting& damping;
    const Setting& lowDecay;
    const Setting& diffusion;
    const Setting& modulation;
    const Setting& width;
    CutFilters cuts;
    const Setting& freeze;
    const Setting& mix;
    double sampleRate = 48000;
    DelayLine line;  // For the predelay.
    std::array<ReverbTank, 2> tanks;  // The second only runs while the algorithm changes.
    size_t newest = 0;
    Crossfade algorithmFade, predelayFade, freezeFade;
    bool sounding = false;
    int64_t clock = 0;
};

}  // namespace

std::unique_ptr<Block> makeReverb(const Settings& settings) { return std::make_unique<Reverb>(settings); }

}  // namespace react2ap
