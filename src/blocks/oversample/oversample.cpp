#include <algorithm>
#include <array>
#include <cmath>

#include "blocks/registry.h"
#include "dsp/halfband.h"
#include "engine/signal_path.h"

namespace react2ap {
namespace {

// The part of the original sample rate that passes unchanged.
constexpr double passband = 0.45;

class Oversample final : public Block {
public:
    explicit Oversample(const Settings& settings) : factorIndex(settings["factor"]), filter(settings["filter"]) {}

    void prepare(const PrepareInfo& info) override {
        subgraph = info.subgraph;
        channels = static_cast<size_t>(info.outputChannels);
        stageCount = static_cast<size_t>(factorIndex.value());
        factor = 1 << stageCount;
        subgraph->prepare(info.sampleRate * factor, info.maxFrames * factor, info.outputChannels, 0);

        double delay = subgraph->latencySamples();  // In samples of the subgraph.
        ringing = 0;
        for (size_t s = 0; s < stageCount; ++s) {
            const int frames = info.maxFrames << s;
            stages[s].prepare(filter.value() != 0, passband / (2 << s), frames);
            buffers[s].prepare(info.outputChannels, 2 * frames);
            delay += stages[s].delay() * (factor >> (s + 1));
            ringing += stages[s].decay() / (1 << s);
        }
        // Fills the delay up to whole samples of the original rate, so that parallel paths line up.
        latency = static_cast<int>(std::ceil(delay / factor - 1e-9));
        padding.prepare(static_cast<int>(std::lround(latency * factor - delay)), info.outputChannels,
                        info.maxFrames * factor);
        reset();
    }

    void reset() override {
        subgraph->reset();
        for (size_t s = 0; s < stageCount; ++s) stages[s].reset();
        padding.reset();
    }

    void process(const ProcessArgs& args) override {
        AudioView view = args.inputs[0];
        for (size_t s = 0; s < stageCount; ++s) {
            const auto out = buffers[s].output();
            for (size_t c = 0; c < channels; ++c) stages[s].up(c, view.channels[c], out.channels[c], args.frames << s);
            view = buffers[s].view();
        }
        const int innerFrames = args.frames * factor;
        view = padding.run(subgraph->process(view, args.start * factor, innerFrames), innerFrames);
        if (stageCount == 0) {
            for (size_t c = 0; c < channels; ++c) std::copy_n(view.channels[c], args.frames, args.output().channels[c]);
            return;
        }
        for (size_t s = stageCount; s-- > 0;) {
            const auto out = s == 0 ? args.output() : buffers[s - 1].output();
            for (size_t c = 0; c < channels; ++c)
                stages[s].down(c, view.channels[c], out.channels[c], args.frames << s);
            if (s > 0) view = buffers[s - 1].view();
        }
    }

    int latencySamples() const override { return latency; }

    int64_t tailSamples() const override {
        const auto inner = subgraph->tailSamples();
        if (inner == infiniteTail) return infiniteTail;
        return (inner + factor - 1) / factor + static_cast<int64_t>(std::ceil(ringing));
    }

private:
    const Setting& factorIndex;  // The factor is 2 to the power of this.
    const Setting& filter;
    SubgraphRunner* subgraph = nullptr;
    size_t channels = 1;
    size_t stageCount = 0;
    int factor = 1;
    int latency = 0;
    double ringing = 0;
    std::array<Halfband, 4> stages;
    std::array<StereoBuffer, 4> buffers;  // The output of each stage on the way up, reused going down.
    AlignmentDelay padding;
};

}  // namespace

std::unique_ptr<Block> makeOversample(const Settings& settings) { return std::make_unique<Oversample>(settings); }

}  // namespace react2ap
