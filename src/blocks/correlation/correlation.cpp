#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <utility>

#include "blocks/registry.h"
#include "dsp/sliding_sums.h"
#include "dsp/sum_window.h"
#include "engine/stream.h"
#include "platform/handoff.h"

namespace react2ap {
namespace {

class Correlation final : public Block, public StreamSource {
public:
    explicit Correlation(const Settings& settings)
        : windowSetting(settings["window"]), points(settings["points"]) {}

    void prepare(const PrepareInfo& info) override {
        sampleRate = info.sampleRate;
        pointCount = static_cast<size_t>(points.value());
        window.prepare(windowSetting.value() * sampleRate / 1000);
        recent.prepare(windowSetting.value() * sampleRate / 1000);
        samples.prepare(2 * pointCount, 2 * static_cast<size_t>(info.maxFrames));
        reset();
    }

    void reset() override {
        recent.reset();
        pending = {};
    }

    void process(const ProcessArgs& args) override {
        const auto& in = args.inputs[0].channels;
        const auto add = [&](std::array<double, 3>& sums, int first, int frames) {
            double left = 0, right = 0, both = 0;
            for (int i = first; i < first + frames; ++i) {
                const float l = in[0][i], r = in[1][i];
                left += static_cast<double>(l * l);
                right += static_cast<double>(r * r);
                both += static_cast<double>(l * r);
            }
            sums[0] += left;
            sums[1] += right;
            sums[2] += both;
        };
        if (args.heard) recent.listen(args, add, [&] { return modValue({}); });
        if (!isActive()) {
            pending = {};
            return;
        }
        add(pending.values, 0, args.frames);
        pending.frames += args.frames;
        if (pointCount > 0)
            samples.write(2 * static_cast<size_t>(args.frames), [&](size_t i) { return in[i % 2][i / 2]; });
        if (box.post(pending)) pending = {};
    }

    double modValue(const ModPoint&) override { return correlationOf(recent.total()); }
    bool passesInput() const override { return true; }
    StreamSource* stream() override { return this; }

private:
    // 0 for silence. Rounding can leave a sum of squares slightly below 0.
    static double correlationOf(const std::array<double, 3>& sums) {
        const double size = std::sqrt(std::max(0.0, sums[0]) * std::max(0.0, sums[1]));
        return size > 1e-12 ? std::clamp(sums[2] / size, -1.0, 1.0) : 0.0;
    }

    void restart() override {
        Sums<3> old;
        box.take(old);
        window.clear();
        first = samples.written();
    }

    News read(StreamData& out) override {
        Sums<3> sums;
        if (!box.take(sums)) return News::none;
        CorrelationData data;
        data.points.assign(2 * pointCount, 0.0f);
        const uint64_t end = samples.written();
        const uint64_t count = std::min<uint64_t>(end - first, 2 * pointCount);
        for (uint64_t i = 0; i < count; i += 2) {
            const float l = samples.at(end - count + i), r = samples.at(end - count + i + 1);
            const size_t to = 2 * pointCount - count + i;
            data.points[to] = (r - l) / 2;
            data.points[to + 1] = (l + r) / 2;
        }
        if (!samples.stillHolds(end - count)) std::fill(data.points.begin(), data.points.end(), 0.0f);
        show(sums, std::move(data), out);
        return News::ready;
    }

    bool readSilence(double seconds, StreamData& out) override {
        Sums<3> nothing;
        nothing.frames = static_cast<int64_t>(seconds * sampleRate);
        CorrelationData data;
        data.points.assign(2 * pointCount, 0.0f);
        show(nothing, std::move(data), out);
        return true;
    }

    void show(const Sums<3>& sums, CorrelationData data, StreamData& out) {
        window.add(sums);
        data.value = static_cast<float>(correlationOf(window.total().values));
        out = std::move(data);
    }

    const Setting& windowSetting;
    const Setting& points;
    double sampleRate = 48000;
    size_t pointCount = 0;

    Sums<3> pending;  // Audio thread. Squares of left and right, then their product.
    SlidingSums<3> recent;  // For the modulation value.
    Mailbox<Sums<3>> box;
    Ring<float> samples;  // Left and right in turn.

    // Message thread.
    SumWindow<3> window;
    uint64_t first = 0;
};

}  // namespace

std::unique_ptr<Block> makeCorrelation(const Settings& settings) { return std::make_unique<Correlation>(settings); }

}  // namespace react2ap
