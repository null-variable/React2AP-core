#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

#include "blocks/registry.h"
#include "dsp/decibels.h"
#include "dsp/sum_window.h"
#include "dsp/true_peak.h"
#include "engine/stream.h"
#include "platform/handoff.h"

namespace react2ap {
namespace {

class Meter final : public Block, public StreamSource {
public:
    explicit Meter(const Settings& settings) : truePeak(settings["truePeak"]), rmsWindow(settings["rmsWindow"]) {}

    void prepare(const PrepareInfo& info) override {
        sampleRate = info.sampleRate;
        channels = info.outputChannels;
        window.prepare(rmsWindow.value() * sampleRate / 1000);
        reset();
    }

    void reset() override {
        pending = {};
        for (auto& detector : detectors) detector.reset();
        measuring = false;
    }

    void process(const ProcessArgs& args) override {
        if (!isActive()) {
            measuring = false;
            return;
        }
        if (!measuring) reset();
        measuring = true;
        const bool interpolates = truePeak.value() != 0;
        for (size_t c = 0; c < static_cast<size_t>(channels); ++c) {
            const float* in = args.inputs[0].channels[c];
            float peak = pending.peak[c];
            double squares = 0;
            for (int i = 0; i < args.frames; ++i) {
                peak = std::max(peak, interpolates ? detectors[c].next(in[i]) : std::fabs(in[i]));
                squares += static_cast<double>(in[i] * in[i]);
            }
            pending.peak[c] = peak;
            pending.squares.values[c] += squares;
        }
        pending.squares.frames += args.frames;
        if (box.post(pending)) pending = {};
    }

    bool passesInput() const override { return true; }
    StreamSource* stream() override { return this; }

private:
    struct Measured {
        std::array<float, 2> peak{};
        Sums<2> squares;
    };

    void restart() override {
        Measured old;
        box.take(old);
        window.clear();
    }

    News read(StreamData& out) override {
        Measured measured;
        if (!box.take(measured)) return News::none;
        show(measured, out);
        return News::ready;
    }

    bool readSilence(double seconds, StreamData& out) override {
        Measured nothing;
        nothing.squares.frames = static_cast<int64_t>(seconds * sampleRate);
        show(nothing, out);
        return true;
    }

    void show(const Measured& measured, StreamData& out) {
        window.add(measured.squares);
        const auto total = window.total();
        const double frames = static_cast<double>(std::max<int64_t>(total.frames, 1));
        MeterData data;
        data.channels = channels;
        for (size_t c = 0; c < static_cast<size_t>(channels); ++c) {
            data.peak[c] = std::max(silentDecibels, toDecibels(measured.peak[c]));
            data.rms[c] = std::max(silentDecibels, toDecibels(static_cast<float>(std::sqrt(total.values[c] / frames))));
        }
        out = data;
    }

    const Setting& truePeak;
    const Setting& rmsWindow;
    double sampleRate = 48000;
    int channels = 1;

    // Audio thread.
    std::array<TruePeakDetector, 2> detectors;
    Measured pending;
    bool measuring = false;

    Mailbox<Measured> box;
    SumWindow<2> window;  // Message thread.
};

}  // namespace

std::unique_ptr<Block> makeMeter(const Settings& settings) { return std::make_unique<Meter>(settings); }

}  // namespace react2ap
