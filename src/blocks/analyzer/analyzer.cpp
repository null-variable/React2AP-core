#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <memory>
#include <numbers>
#include <utility>
#include <vector>

#include "blocks/registry.h"
#include "dsp/aligned_buffer.h"
#include "dsp/decibels.h"
#include "dsp/fft.h"
#include "engine/stream.h"
#include "platform/handoff.h"

namespace react2ap {
namespace {

// The cosine terms of each window, in the option order of `window`.
constexpr std::array<std::array<double, 5>, 3> windowTerms{{
    {0.5, 0.5, 0, 0, 0},
    {0.35875, 0.48829, 0.14128, 0.01168, 0},
    {0.21557895, 0.41663158, 0.277263158, 0.083578947, 0.006947368},
}};
constexpr std::array<int, 3> overlaps{0, 50, 75};
constexpr double slopeCenter = 1000;  // In Hz. The slope leaves this frequency as it is.

class Analyzer final : public Block, public StreamSource {
public:
    explicit Analyzer(const Settings& settings)
        : fftSize(settings["fftSize"]),
          windowType(settings["window"]),
          overlap(settings["overlap"]),
          channel(settings["channel"]),
          average(settings["average"]),
          slope(settings["slope"]) {}

    void prepare(const PrepareInfo& info) override {
        sampleRate = info.sampleRate;
        size = size_t{512} << static_cast<int>(fftSize.value());
        hop = size * static_cast<size_t>(100 - overlaps[static_cast<size_t>(overlap.value())]) / 100;
        samples.prepare(size, static_cast<size_t>(info.maxFrames));
        fft = std::make_unique<RealFft>(static_cast<int>(size));
        time = AlignedBuffer(size);
        bins = AlignedBuffer(size);

        const auto& terms = windowTerms[static_cast<size_t>(windowType.value())];
        window.resize(size);
        double sum = 0;
        for (size_t i = 0; i < size; ++i) {
            const double angle = 2 * std::numbers::pi * static_cast<double>(i) / static_cast<double>(size);
            double value = 0;
            for (size_t k = 0; k < terms.size(); ++k)
                value += (k % 2 == 0 ? 1 : -1) * terms[k] * std::cos(static_cast<double>(k) * angle);
            window[i] = static_cast<float>(value);
            sum += value;
        }
        // Half of a sine's level is at the negative frequency.
        for (auto& value : window) value *= static_cast<float>(2 / sum);
    }

    void reset() override {}

    void process(const ProcessArgs& args) override {
        if (!isActive()) return;
        const auto& in = args.inputs[0].channels;
        const auto count = static_cast<size_t>(args.frames);
        switch (static_cast<int>(channel.value())) {
            case 0: return samples.write(count, [&](size_t i) { return (in[0][i] + in[1][i]) * 0.5f; });
            case 1: return samples.write(count, [&](size_t i) { return (in[0][i] - in[1][i]) * 0.5f; });
            case 2: return samples.write(count, [&](size_t i) { return in[0][i]; });
            default: return samples.write(count, [&](size_t i) { return in[1][i]; });
        }
    }

    bool passesInput() const override { return true; }
    StreamSource* stream() override { return this; }

private:
    void restart() override {
        first = seen = last = samples.written();
        levels.clear();
    }

    News read(StreamData& out) override {
        const uint64_t end = samples.written();
        if (end == seen) return News::none;
        seen = end;
        if (end - last < hop) return News::collecting;

        const auto count = static_cast<size_t>(std::min<uint64_t>(end - first, size));
        std::fill_n(time.data(), size, 0.0f);
        for (size_t i = size - count; i < size; ++i) time.data()[i] = samples.at(end - size + i) * window[i];
        if (!samples.stillHolds(end - count)) return News::collecting;
        fft->forwardOrdered(time.data(), bins.data());

        const double seconds = static_cast<double>(end - last) / sampleRate;
        last = end;
        const float* values = bins.data();
        follow(seconds, [&](size_t k) {
            // The second value is the level at Nyquist, which is not shown.
            const float level = k == 0 ? std::fabs(values[0]) / 2 : std::hypot(values[2 * k], values[2 * k + 1]);
            return std::max(silentDecibels, toDecibels(level));
        });
        show(out);
        return News::ready;
    }

    bool readSilence(double seconds, StreamData& out) override {
        first = last = seen;  // What came before is over.
        follow(seconds, [](size_t) { return silentDecibels; });
        show(out);
        return true;
    }

    template <typename F>
    void follow(double seconds, F&& levelAt) {
        const bool fresh = levels.empty();
        levels.resize(size / 2);
        const double milliseconds = average.value();
        const float keep =
            fresh || milliseconds <= 0 ? 0.0f : static_cast<float>(std::exp(-seconds * 1000 / milliseconds));
        for (size_t k = 0; k < levels.size(); ++k) {
            const float level = levelAt(k);
            levels[k] = level + (levels[k] - level) * keep;
        }
    }

    void show(StreamData& out) const {
        SpectrumData data{levels};
        if (slope.value() > 0)
            for (size_t k = 0; k < levels.size(); ++k) {
                if (levels[k] <= silentDecibels) continue;
                const double hz = static_cast<double>(std::max<size_t>(k, 1)) * sampleRate / static_cast<double>(size);
                data.decibels[k] = std::max(
                    silentDecibels, levels[k] + static_cast<float>(slope.value() * std::log2(hz / slopeCenter)));
            }
        out = std::move(data);
    }

    const Setting& fftSize;
    const Setting& windowType;
    const Setting& overlap;
    const Setting& channel;
    const Setting& average;
    const Setting& slope;
    double sampleRate = 48000;
    size_t size = 2048, hop = 1024;
    Ring<float> samples;

    // Message thread.
    std::unique_ptr<RealFft> fft;
    AlignedBuffer time, bins;
    std::vector<float> window;
    std::vector<float> levels;  // Averaged, without the slope. Empty before the first spectrum.
    uint64_t first = 0;         // Where the sound to show starts.
    uint64_t seen = 0;          // What had been written at the last look.
    uint64_t last = 0;          // Where the last spectrum ended.
};

}  // namespace

std::unique_ptr<Block> makeAnalyzer(const Settings& settings) { return std::make_unique<Analyzer>(settings); }

}  // namespace react2ap
