#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <utility>
#include <vector>

#include "blocks/registry.h"
#include "engine/stream.h"
#include "platform/handoff.h"

namespace react2ap {
namespace {

enum class Trigger { none, rising, beat };  // In the option order of `trigger`.

// How far back to look for a place to start, in seconds: a period at 20 Hz, a beat at 20 BPM.
constexpr double risingSearch = 0.05, beatSearch = 3;

// The audio thread already shrinks long stretches to what the screen shows. An entry in the ring has
// one sample, or the minimum and maximum of several, for each channel. A mark follows that is 1 where
// the picture may start.
class Scope final : public Block, public StreamSource {
public:
    explicit Scope(const Settings& settings)
        : lengthSetting(settings["length"]), points(settings["points"]), triggerSetting(settings["trigger"]) {}

    void prepare(const PrepareInfo& info) override {
        channels = static_cast<size_t>(info.outputChannels);
        trigger = static_cast<Trigger>(static_cast<int>(triggerSetting.value()));
        const auto most = static_cast<int64_t>(points.value());
        samples = std::max<int64_t>(1, std::llround(lengthSetting.value() * info.sampleRate / 1000));
        values = samples > most ? 2 : 1;
        entries = samples > most ? most / 2 : samples;
        stride = channels * values + 1;

        const double seconds = trigger == Trigger::none ? 0 : trigger == Trigger::rising ? risingSearch : beatSearch;
        search = static_cast<int64_t>(seconds * info.sampleRate * static_cast<double>(entries) /
                                      static_cast<double>(samples));
        const size_t writeSize = static_cast<size_t>(info.maxFrames) * stride;
        fresh.assign(writeSize, 0.0f);
        ring.prepare(static_cast<size_t>(entries + search) * stride, writeSize);
        reset();
    }

    void reset() override {
        progress = 0;
        previous = 0;
        startEntry();
    }

    void process(const ProcessArgs& args) override {
        if (!isActive()) return;
        const auto& in = args.inputs[0].channels;
        size_t count = 0;
        for (int i = 0; i < args.frames; ++i) {
            for (size_t c = 0; c < channels; ++c) {
                low[c] = std::min(low[c], in[c][i]);
                high[c] = std::max(high[c], in[c][i]);
            }
            marked = marked || startsAt(args, i);
            progress += entries;
            if (progress < samples) continue;
            progress -= samples;
            for (size_t c = 0; c < channels; ++c) {
                fresh[count++] = low[c];
                if (values == 2) fresh[count++] = high[c];
            }
            fresh[count++] = marked ? 1.0f : 0.0f;
            startEntry();
        }
        if (count > 0) ring.write(count, [&](size_t i) { return fresh[i]; });
    }

    bool passesInput() const override { return true; }
    StreamSource* stream() override { return this; }

private:
    void startEntry() {
        low.fill(std::numeric_limits<float>::max());
        high.fill(std::numeric_limits<float>::lowest());
        marked = false;
    }

    bool startsAt(const ProcessArgs& args, int i) {
        if (trigger == Trigger::rising) {
            const float now = args.inputs[0].channels[0][i] + args.inputs[0].channels[1][i];
            return std::exchange(previous, now) <= 0 && now > 0;
        }
        if (trigger == Trigger::none || !args.beat) return false;
        const double now = *args.beat + args.beatsPerSample * i;
        return std::floor(now) > std::floor(now - args.beatsPerSample);
    }

    void restart() override { first = seen = ring.written(); }

    News read(StreamData& out) override {
        const uint64_t end = ring.written();
        if (end == seen) return News::none;
        seen = end;

        const auto available = static_cast<int64_t>((end - first) / stride);
        const int64_t shown = std::min(available, entries);
        const uint64_t from = end - static_cast<uint64_t>(shown + startOffset(end, available)) * stride;
        WaveformData data;
        // A picture that is not full yet starts with silence.
        data.channels.assign(channels, std::vector<float>(static_cast<size_t>(entries) * values, 0.0f));
        const size_t missing = static_cast<size_t>(entries - shown) * values;
        for (size_t c = 0; c < channels; ++c)
            for (size_t e = 0; e < static_cast<size_t>(shown); ++e)
                for (size_t v = 0; v < values; ++v)
                    data.channels[c][missing + e * values + v] = ring.at(from + e * stride + c * values + v);
        if (!ring.stillHolds(from)) return News::collecting;
        out = std::move(data);
        return News::ready;
    }

    // How many entries before the newest possible place the picture starts. 0 without a trigger.
    int64_t startOffset(uint64_t end, int64_t available) const {
        if (trigger == Trigger::none) return 0;
        const int64_t furthest = std::min(available - entries, search);
        for (int64_t offset = 0; offset <= furthest; ++offset) {
            const uint64_t entry = end - static_cast<uint64_t>(entries + offset) * stride;
            if (ring.at(entry + stride - 1) != 0) return offset;
        }
        return 0;
    }

    bool readSilence(double, StreamData& out) override {
        first = seen;  // What came before is over.
        WaveformData data;
        data.channels.assign(channels, std::vector<float>(static_cast<size_t>(entries) * values, 0.0f));
        out = std::move(data);
        return true;
    }

    const Setting& lengthSetting;
    const Setting& points;
    const Setting& triggerSetting;
    Trigger trigger = Trigger::rising;
    size_t channels = 1;
    size_t values = 1;     // For each channel of an entry.
    size_t stride = 2;     // Values in the ring for each entry.
    int64_t samples = 1;   // The length of the picture,
    int64_t entries = 1;   // and how many entries they make.
    int64_t search = 0;    // In entries.

    // Audio thread.
    std::vector<float> fresh;
    std::array<float, 2> low{}, high{};
    int64_t progress = 0;  // Grows by `entries` with each sample. An entry is full at `samples`.
    float previous = 0;
    bool marked = false;

    Ring<float> ring;

    // Message thread.
    uint64_t first = 0;  // Where the sound to show starts.
    uint64_t seen = 0;   // What had been written at the last look.
};

}  // namespace

std::unique_ptr<Block> makeScope(const Settings& settings) { return std::make_unique<Scope>(settings); }

}  // namespace react2ap
