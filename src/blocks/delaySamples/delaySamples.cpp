#include "blocks/registry.h"
#include "dsp/crossfade.h"
#include "dsp/delay_line.h"

namespace react2ap {
namespace {

class DelaySamples final : public Block {
public:
    explicit DelaySamples(const Settings& settings) : samples(settings["samples"]), report(settings["report"]) {}

    void prepare(const PrepareInfo& info) override {
        line.prepare(static_cast<int>(samples.maximum), info.maxFrames);
        fade.prepare(info.sampleRate);
        reset();
    }

    void reset() override {
        line.reset();
        fade.snap(samples.value());
    }

    void process(const ProcessArgs& args) override {
        line.write(args.inputs[0].channels, args.frames);
        for (int done = 0; done < args.frames;) {
            fade.request(samples.value());
            const bool fading = fade.active();
            const int left = args.frames - done;
            const int count = fading ? std::min(left, fade.remaining()) : left;
            const int target = static_cast<int>(fade.target());
            const int source = static_cast<int>(fade.source());
            for (size_t c = 0; c < static_cast<size_t>(args.output().channelCount); ++c) {
                float* out = args.output().channels[c] + done;
                if (!fading) {
                    line.read(c, target + left, out, count);
                    continue;
                }
                for (int i = 0; i < count; ++i) {
                    const float from = line.at(c, source + left - i);
                    const float to = line.at(c, target + left - i);
                    out[i] = from + (to - from) * fade.progress(i);
                }
            }
            fade.advance(count);
            done += count;
        }
    }

    int latencySamples() const override { return report.value() != 0 ? static_cast<int>(samples.value()) : 0; }

    int64_t tailSamples() const override {
        if (report.value() != 0) return 0;
        // During a fade the old position is still heard.
        return static_cast<int64_t>(std::max({samples.value(), fade.source(), fade.target()}));
    }

private:
    const Setting& samples;
    const Setting& report;
    DelayLine line;
    Crossfade fade;
};

}  // namespace

std::unique_ptr<Block> makeDelaySamples(const Settings& settings) { return std::make_unique<DelaySamples>(settings); }

}  // namespace react2ap
