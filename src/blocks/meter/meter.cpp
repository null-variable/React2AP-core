#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

#include "blocks/registry.h"
#include "dsp/decibels.h"
#include "dsp/sliding_sums.h"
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
        recent.prepare(rmsWindow.value() * sampleRate / 1000);
        reset();
    }

    void reset() override {
        recent.reset();
        restartMeasuring();
    }

    void process(const ProcessArgs& args) override {
        if (args.heard) listen(args);
        if (!isActive()) {
            measuring = false;
            return;
        }
        if (!measuring) restartMeasuring();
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

    // The louder channel's RMS level, from 0 at -60 dBFS to 1 at 0 dBFS.
    double modValue(const ModPoint&) override {
        const auto& squares = recent.total();
        const double mean = std::max({squares[0], squares[1], 0.0}) / recent.frames();
        return std::clamp(static_cast<double>(toDecibels(static_cast<float>(std::sqrt(mean)))) / 60 + 1, 0.0, 1.0);
    }

    bool passesInput() const override { return true; }
    StreamSource* stream() override { return this; }

private:
    struct Measured {
        std::array<float, 2> peak{};
        Sums<2> squares;
    };

    void restartMeasuring() {
        pending = {};
        for (auto& detector : detectors) detector.reset();
        measuring = false;
    }

    void listen(const ProcessArgs& args) {
        const auto add = [&](SlidingSums<2>::Values& sums, int first, int frames) {
            for (size_t c = 0; c < static_cast<size_t>(channels); ++c) {
                const float* in = args.inputs[0].channels[c] + first;
                double squares = 0;
                for (int i = 0; i < frames; ++i) squares += static_cast<double>(in[i] * in[i]);
                sums[c] += squares;
            }
        };
        recent.listen(args, add, [&] { return modValue({}); });
    }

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
    SlidingSums<2> recent;  // For the modulation value.

    Mailbox<Measured> box;
    SumWindow<2> window;  // Message thread.
};

}  // namespace

std::unique_ptr<Block> makeMeter(const Settings& settings) { return std::make_unique<Meter>(settings); }

}  // namespace react2ap
