// Loudness as in ITU-R BS.1770-4 and EBU R 128.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

#include "blocks/loudness/measure.h"
#include "blocks/registry.h"
#include "engine/stream.h"
#include "platform/handoff.h"

namespace react2ap {
namespace {

constexpr double resetMark = -1;  // Goes through the same ring as the powers, so the order stays right.

class Loudness final : public Block, public StreamSource {
public:
    explicit Loudness(const Settings& settings) : resetSetting(settings["reset"]) {}

    void prepare(const PrepareInfo& info) override {
        channels = static_cast<size_t>(info.outputChannels);
        stepFrames = static_cast<int>(std::lround(info.sampleRate * stepSeconds));
        filters.fill(KWeighting(info.sampleRate));
        steps.prepare(8192, static_cast<size_t>(info.maxFrames / stepFrames + 2));
        integrated.prepare();
        position = 0;
        wasReset = resetSetting.value() != 0;
        reset();
    }

    void reset() override {
        for (auto& filter : filters) filter.reset();
        sum = 0;
        frames = 0;
        measuring = false;
    }

    void process(const ProcessArgs& args) override {
        checkReset();
        if (!isActive()) {
            measuring = false;
            return;
        }
        if (!measuring) reset();
        measuring = true;
        for (int done = 0; done < args.frames;) {
            const int part = std::min(args.frames - done, stepFrames - frames);
            for (size_t c = 0; c < channels; ++c) {
                const float* in = args.inputs[0].channels[c] + done;
                for (int i = 0; i < part; ++i) {
                    const double weighted = filters[c].next(static_cast<double>(in[i]));
                    sum += weighted * weighted;
                }
            }
            done += part;
            frames += part;
            if (frames < stepFrames) break;
            const double power = sum / stepFrames;
            steps.write(1, [&](size_t) { return power; });
            sum = 0;
            frames = 0;
        }
    }

    // A reset has to work in silence too.
    void sleep(bool) override { checkReset(); }

    bool passesInput() const override { return true; }
    StreamSource* stream() override { return this; }

private:
    void checkReset() {
        const bool wanted = resetSetting.value() != 0;
        if (wanted && !wasReset) steps.write(1, [](size_t) { return resetMark; });
        wasReset = wanted;
    }

    // Keeps the integrated loudness, which goes on when the screen comes back.
    void restart() override {
        const uint64_t end = steps.written();
        for (position = std::max(position, steps.oldest()); position < end; ++position)
            if (steps.at(position) == resetMark) integrated.clear();
        recent.fill(0);
        momentary = shortTerm = 0;
        filled = 0;
        silentSeconds = 0;
    }

    News read(StreamData& out) override {
        const uint64_t end = steps.written();
        if (position == end) return News::none;
        for (position = std::max(position, steps.oldest()); position < end; ++position) {
            const double power = steps.at(position);
            if (!steps.stillHolds(position)) continue;
            if (power == resetMark) {
                integrated.clear();
                filled = 0;
            } else {
                add(power);
            }
        }
        silentSeconds = 0;
        show(out);
        return News::ready;
    }

    bool readSilence(double seconds, StreamData& out) override {
        silentSeconds += seconds;
        if (silentSeconds < stepSeconds) return false;
        for (; silentSeconds >= stepSeconds; silentSeconds -= stepSeconds) add(0);
        show(out);
        return true;
    }

    void add(double power) {
        std::copy_backward(recent.begin(), recent.end() - 1, recent.end());
        recent[0] = power;
        momentary = std::max(momentary, mean(momentarySteps));
        shortTerm = std::max(shortTerm, mean(shortTermSteps));
        // Only stretches that lie completely after the last reset count.
        if (++filled < momentarySteps) return;
        integrated.add(mean(momentarySteps));
        filled -= gateSteps;
    }

    double mean(size_t count) const {
        double total = 0;
        for (size_t i = 0; i < count; ++i) total += recent[i];
        return total / static_cast<double>(count);
    }

    // The highest values since the last frame, because a frame can be longer than a step.
    void show(StreamData& out) {
        out = LoudnessData{static_cast<float>(toLufs(std::max(momentary, mean(momentarySteps)))),
                           static_cast<float>(toLufs(std::max(shortTerm, mean(shortTermSteps)))),
                           static_cast<float>(integrated.value())};
        momentary = shortTerm = 0;
    }

    const Setting& resetSetting;
    size_t channels = 1;

    // Audio thread.
    std::array<KWeighting, 2> filters{KWeighting(48000), KWeighting(48000)};
    int stepFrames = 4800;
    int frames = 0;  // Of the current step.
    double sum = 0;
    bool measuring = false;
    bool wasReset = false;

    Ring<double> steps;  // The power of each step, all channels together.

    // Message thread.
    uint64_t position = 0;
    std::array<double, shortTermSteps> recent{};  // Newest first.
    double momentary = 0, shortTerm = 0;  // The highest powers since the last frame.
    size_t filled = 0;  // Steps towards the next value for the integrated loudness.
    double silentSeconds = 0;
    IntegratedLoudness integrated;
};

}  // namespace

std::unique_ptr<Block> makeLoudness(const Settings& settings) { return std::make_unique<Loudness>(settings); }

}  // namespace react2ap
