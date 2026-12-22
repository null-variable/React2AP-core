#include "blocks/registry.h"
#include "dsp/crossfade.h"

namespace react2ap {
namespace {

class Select final : public Block {
public:
    explicit Select(const Settings& settings)
        : inputs(settings["inputs"]), index(settings["index"]), fadeMs(settings["fadeMs"]) {}

    void prepare(const PrepareInfo& info) override {
        fade.prepare(info.sampleRate, fadeMs.value());
        reset();
    }

    void reset() override { fade.snap(wanted()); }

    void process(const ProcessArgs& args) override {
        for (int done = 0; done < args.frames;) {
            fade.request(wanted());
            const bool fading = fade.active();
            const int count = fading ? std::min(args.frames - done, fade.remaining()) : args.frames - done;
            const auto& to = args.inputs[static_cast<size_t>(fade.target())].channels;
            const auto& from = args.inputs[static_cast<size_t>(fade.source())].channels;
            for (size_t c = 0; c < static_cast<size_t>(args.output().channelCount); ++c) {
                float* out = args.output().channels[c] + done;
                const float* target = to[c] + done;
                if (!fading) {
                    if (out != target) std::copy_n(target, count, out);
                    continue;
                }
                const float* source = from[c] + done;
                for (int i = 0; i < count; ++i) out[i] = source[i] + (target[i] - source[i]) * fade.progress(i);
            }
            fade.advance(count);
            done += count;
        }
    }

    // A fade may end within the next call and start the one to index, so index always counts.
    bool usesInput(size_t port) const override {
        const auto number = static_cast<double>(port);
        return number == wanted() || number == fade.target() || (fade.active() && number == fade.source());
    }

    bool isSwitching() const override { return fade.active() || wanted() != fade.target(); }

private:
    double wanted() const { return std::clamp(index.value(), 0.0, inputs.value() - 1); }

    const Setting& inputs;
    const Setting& index;
    const Setting& fadeMs;
    Crossfade fade;
};

}  // namespace

std::unique_ptr<Block> makeSelect(const Settings& settings) { return std::make_unique<Select>(settings); }

}  // namespace react2ap
