#include <algorithm>
#include <array>

#include "blocks/registry.h"
#include "dsp/crossfade.h"
#include "dsp/delay_line.h"
#include "dsp/soft_limit.h"

namespace react2ap {
namespace {

// The loop runs in steps of at most this many samples, and its delay is just as long.
constexpr int stepSamples = 32;

class Feedback final : public Block {
public:
    explicit Feedback(const Settings& settings) : amount(settings["amount"]), limit(settings["limit"]) {}

    void prepare(const PrepareInfo& info) override {
        subgraph = info.subgraph;
        channels = info.outputChannels;
        subgraph->prepare(info.sampleRate, stepSamples, channels, stepSamples);
        line.prepare(stepSamples, stepSamples);
        limitFade.prepare(info.sampleRate);
        reset();
    }

    void reset() override {
        subgraph->reset();
        line.reset();
        limitFade.snap(limit.value());
    }

    void process(const ProcessArgs& args) override {
        const auto channelCount = static_cast<size_t>(channels);
        for (int done = 0; done < args.frames;) {
            const int count = std::min(stepSamples, args.frames - done);
            std::array<std::array<float, stepSamples>, 2> loop;
            for (size_t c = 0; c < channelCount; ++c) line.read(c, stepSamples, loop[c].data(), count);

            const int sinceGrid = args.phase + done;
            forEachSegment(sinceGrid % controlInterval, count, [&](int segment, int first, int length, int phase) {
                const int at = sinceGrid / controlInterval + segment;
                const auto from = static_cast<float>(amount.segmentStart(at) / 100);
                const auto change = static_cast<float>(amount.segmentEnd(at) / 100) - from;
                for (int i = first; i < first + length; ++i) {
                    const float gain =
                        from + change * static_cast<float>(phase + i - first) / static_cast<float>(controlInterval);
                    const float limited = limitFade.next(limit.value());
                    for (size_t c = 0; c < channelCount; ++c) {
                        float& x = loop[c][static_cast<size_t>(i)];
                        x = args.inputs[0].channels[c][done + i] + gain * (x + limited * (softLimit(x) - x));
                    }
                }
            });

            const AudioView input{{loop[0].data(), loop[channelCount - 1].data()}, channels, false};
            line.write(subgraph->process(input, args.start + done, count).channels, count);
            // Delays inside are shorter by the delay of the loop. The output makes up for that.
            const int early = std::max(0, -subgraph->latencySamples());
            for (size_t c = 0; c < channelCount; ++c)
                line.read(c, early + count, args.output().channels[c] + done, count);
            done += count;
        }
    }

    int latencySamples() const override { return std::max(0, subgraph->latencySamples()); }
    int64_t tailSamples() const override { return infiniteTail; }

private:
    const Setting& amount;
    const Setting& limit;
    SubgraphRunner* subgraph = nullptr;
    int channels = 1;
    DelayLine line;  // What the subgraph has put out.
    Crossfade limitFade;
};

}  // namespace

std::unique_ptr<Block> makeFeedback(const Settings& settings) { return std::make_unique<Feedback>(settings); }

}  // namespace react2ap
