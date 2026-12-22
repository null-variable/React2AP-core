#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

#include "blocks/registry.h"
#include "dsp/glide.h"

namespace react2ap {
namespace {

constexpr double allBits = 24;

class Bitcrusher final : public Block {
public:
    explicit Bitcrusher(const Settings& settings)
        : bits(settings["bits"]), rate(settings["rate"]), dither(settings["dither"]), mix(settings["mix"]) {}

    void prepare(const PrepareInfo& info) override {
        sampleRate = info.sampleRate;
        reset();
    }

    void reset() override {
        started = false;
        position = 1;
        held = {};
        random = 1;
    }

    // The last sample is held until the next one is taken.
    int64_t tailSamples() const override {
        const double wanted = rate.value();
        return wanted < sampleRate ? static_cast<int64_t>(std::ceil(sampleRate / wanted)) : 0;
    }

    void process(const ProcessArgs& args) override {
        const auto channels = static_cast<size_t>(args.output().channelCount);
        const bool dithers = dither.value() != 0;
        forEachSegment(args.phase, args.frames, [&](int segment, int first, int count, int phase) {
            const bool quantizes =
                dithers || bits.segmentStart(segment) < allBits || bits.segmentEnd(segment) < allBits;
            const bool holds = rate.segmentStart(segment) < sampleRate || rate.segmentEnd(segment) < sampleRate;
            if (!quantizes && !holds) {
                position = 1;
                for (size_t c = 0; c < channels; ++c) {
                    const float* in = args.inputs[0].channels[c] + first;
                    float* out = args.output().channels[c] + first;
                    if (in != out) std::copy_n(in, count, out);
                }
                return;
            }

            // 2^bits steps cover -1 to 1. One of them lies at 0, so silence stays silent.
            const Glide stepSize(std::exp2(1 - bits.segmentStart(segment)), std::exp2(1 - bits.segmentEnd(segment)));
            const Glide advance(std::min(1.0, rate.segmentStart(segment) / sampleRate),
                                std::min(1.0, rate.segmentEnd(segment) / sampleRate));
            const Glide wet(mix.segmentStart(segment) / 100, mix.segmentEnd(segment) / 100);
            for (int i = 0; i < count; ++i) {
                for (size_t c = 0; c < channels; ++c)
                    started = started || std::fabs(args.inputs[0].channels[c][first + i]) >= silenceLevel;
                if (!started) {
                    for (size_t c = 0; c < channels; ++c)
                        args.output().channels[c][first + i] = args.inputs[0].channels[c][first + i];
                    continue;
                }
                const float step = stepSize(phase + i), share = wet(phase + i);
                const auto moved = static_cast<double>(advance(phase + i));
                const bool takes = position >= 1 || moved >= 1;
                if (takes) position = std::max(0.0, position - 1);
                position += moved;
                for (size_t c = 0; c < channels; ++c) {
                    const float input = args.inputs[0].channels[c][first + i];
                    if (takes) {
                        const float noise = dithers ? uniform() - uniform() : 0.0f;
                        // Dither on silence would be a noise that never ends.
                        const bool silent = std::fabs(input) < silenceLevel;
                        held[c] = !quantizes ? input : silent ? 0.0f : std::round(input / step + noise) * step;
                    }
                    args.output().channels[c][first + i] = input + (held[c] - input) * share;
                }
            }
        });
    }

private:
    // From 0 to 1. The difference of two has the triangular distribution that dither needs.
    float uniform() {
        random = random * 1664525u + 1013904223u;
        return static_cast<float>(random >> 8) / 16777216.0f;
    }

    const Setting& bits;
    const Setting& rate;
    const Setting& dither;
    const Setting& mix;
    double sampleRate = 48000;
    // Holding starts with the first sound. The first call may come earlier, depending on the buffer size.
    bool started = false;
    double position = 1;  // Takes the next sample once this reaches 1.
    std::array<float, 2> held{};
    uint32_t random = 1;
};

}  // namespace

std::unique_ptr<Block> makeBitcrusher(const Settings& settings) { return std::make_unique<Bitcrusher>(settings); }

}  // namespace react2ap
