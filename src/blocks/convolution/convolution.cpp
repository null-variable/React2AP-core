#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <memory>

#include "blocks/registry.h"
#include "dsp/aligned_buffer.h"
#include "dsp/crossfade.h"
#include "dsp/cut_filters.h"
#include "dsp/delay_line.h"
#include "dsp/glide.h"
#include "dsp/one_pole.h"
#include "dsp/partitioned_convolver.h"
#include "platform/background.h"
#include "resources/impulse.h"
#include "resources/resource_slot.h"

namespace react2ap {
namespace {

constexpr double fadeMilliseconds = 50;
constexpr double rebuildSeconds = 0.1;
constexpr std::array<int, 3> latencies{0, 256, 1024};  // In the option order of `latency`.

class Convolution final : public Block {
public:
    explicit Convolution(const Settings& settings)
        : impulse(settings["ir"]),
          latency(settings["latency"]),
          predelay(settings["predelay"]),
          start(settings["start"]),
          length(settings["length"]),
          stretch(settings["stretch"]),
          normalize(settings["normalize"]),
          highCut(settings["highCut"]),
          mix(settings["mix"]),
          cuts(settings["lowCut"], settings["highCut"]) {}

    void prepare(const PrepareInfo& info) override {
        task.reset();  // Waits for a build that is still running.
        sampleRate = info.sampleRate;
        lag = latencies[static_cast<size_t>(latency.value())];
        interval = static_cast<int>(std::ceil(sampleRate * rebuildSeconds));
        predelayLine.prepare(static_cast<int>(std::ceil(predelay.maximum * sampleRate / 1000)) + 2, 1);
        dryLine.prepare(lag, info.maxFrames);
        for (auto* buffers : {&delayed, &wet, &old, &dry})
            for (auto& channel : *buffers) channel.assign(static_cast<size_t>(info.maxFrames), 0.0f);
        fade.prepare(sampleRate, fadeMilliseconds);
        predelayFade.prepare(sampleRate, fadeMilliseconds);
        cuts.prepare(sampleRate);

        building = false;
        requested = wantedAt(0);
        filters[1 - current] = {};
        build(filters[current]);
        task = std::make_unique<BackgroundTask>([this] { build(filters[1 - current]); });
        reset();
    }

    void reset() override {
        if (auto& convolver = filters[current].convolver) convolver->reset();
        predelayLine.reset();
        dryLine.reset();
        cuts.reset();
        fade.snap(0);
        warming = 0;
        predelayFade.snap(predelaySamples(0));
        sounding = false;
    }

    void process(const ProcessArgs& args) override {
        const auto& input = args.inputs[0];
        dryLine.write(input.channels, args.frames);
        for (size_t c = 0; c < 2; ++c) dryLine.read(c, lag + args.frames, dry[c].data(), args.frames);

        int convolved = 0;
        const auto convolveUpTo = [&](int end) {
            convolve(convolved, end - convolved);
            convolved = end;
        };
        forEachSegment(args.phase, args.frames, [&](int segment, int first, int count, int phase) {
            if (!sounding && hasSound(input, first, count)) {
                convolveUpTo(first);
                settle(segment, args.offline);
                sounding = true;
            } else if (sounding && phase == 0) {
                if (building || isReplacing()) convolveUpTo(first);
                follow(segment, args.offline);
            }
            for (int i = 0; i < count; ++i) {
                const auto at = static_cast<size_t>(first + i);
                predelayLine.push({input.channels[0][at], input.channels[1][at]});
                for (size_t c = 0; c < 2; ++c) delayed[c][at] = readPredelay(c, i);
            }
            predelayFade.advance(count);
        });
        convolveUpTo(args.frames);

        const auto& output = args.output();
        forEachSegment(args.phase, args.frames, [&](int segment, int first, int count, int phase) {
            cuts.setSegment(segment, phase);
            const Glide amount(mix.segmentStart(segment) / 100, mix.segmentEnd(segment) / 100);
            for (int i = 0; i < count; ++i) {
                const auto at = static_cast<size_t>(first + i);
                const float share = amount(phase + i);
                for (size_t c = 0; c < 2; ++c)
                    output.channels[c][at] = dry[c][at] * (1 - share) + cuts.run(c, wet[c][at], phase + i, i) * share;
            }
            cuts.advance(count);
        });
    }

    int latencySamples() const override { return lag; }

    int64_t tailSamples() const override {
        int64_t longest = filters[current].length;
        if (isReplacing()) longest = std::max(longest, filters[1 - current].length);
        const double late = std::max({predelayFade.source(), predelayFade.target(), predelaySamples(0)});
        return longest + static_cast<int64_t>(late) + cuts.lowCutTail() +
               OnePole::decaySamples(highCut.value(), sampleRate, 120);
    }

private:
    using Buffers = std::array<AlignedBuffer, 2>;

    struct Filter {
        std::unique_ptr<PartitionedConvolver> convolver;  // Null without an impulse response.
        int64_t length = 0;
    };

    struct Wanted {
        uint32_t version = 0;
        ImpulseShape shape;

        bool operator==(const Wanted&) const = default;
    };

    Wanted wantedAt(int segment) const {
        return {impulse.resource->impulse.version(),
                {start.segmentStart(segment), length.segmentStart(segment), stretch.segmentStart(segment),
                 normalize.value() != 0}};
    }

    double predelaySamples(int segment) const {
        return std::round(predelay.segmentStart(segment) * sampleRate / 1000);
    }

    static bool hasSound(const AudioView& input, int first, int count) {
        for (const auto* channel : input.channels)
            for (int i = first; i < first + count; ++i)
                if (std::fabs(channel[i]) >= silenceLevel) return true;
        return false;
    }

    // Slow. Also frees the filter that was there, so that the audio thread never has to.
    void build(Filter& filter) {
        filter = {};
        const auto source = impulse.resource->impulse.get();
        if (!source) return;
        const auto taps = shapeImpulse(*source, requested.shape, sampleRate);
        filter.convolver = std::make_unique<PartitionedConvolver>(taps, lag);
        filter.length = static_cast<int64_t>(taps[0].size());
    }

    void request(const Wanted& wanted) {
        requested = wanted;
        building = true;
        elapsed = 0;
        task->start();
    }

    // Whether the new filter can be used. Rendering waits for it.
    bool isBuilt(bool offline) const {
        if (offline) task->wait();
        return task->done();
    }

    bool isReplacing() const { return warming > 0 || fade.active(); }

    void takeOver() {
        current = 1 - current;
        building = false;
    }

    // Just before the first sound: nothing can click, so changes made during silence apply at once.
    void settle(int segment, bool offline) {
        predelayFade.snap(predelaySamples(segment));
        if (building && isBuilt(offline)) takeOver();
        const auto wanted = wantedAt(segment);
        if (building || wanted == requested) return;
        request(wanted);
        if (offline && isBuilt(true)) takeOver();
    }

    // At every grid point. A new filter takes over a fixed time after the change that asked for it, or
    // later if it is not ready while playing, so that every render sounds the same.
    void follow(int segment, bool offline) {
        predelayFade.request(predelaySamples(segment));
        if (building) {
            elapsed += controlInterval;
            if (elapsed < interval || !isBuilt(offline)) return;
            takeOver();
            fade.snap(0);
            warming = lag;
            if (warming == 0) fade.request(1);
            return;
        }
        if (warming > 0) {
            warming -= controlInterval;
            if (warming == 0) fade.request(1);
        }
        if (isReplacing()) return;  // The old filter is still in use.
        if (const auto wanted = wantedAt(segment); !(wanted == requested)) request(wanted);
    }

    float readPredelay(size_t channel, int ahead) const {
        // The newest sample has age 1.
        const float now = predelayLine.at(channel, 1 + static_cast<int>(predelayFade.target()));
        if (!predelayFade.active()) return now;
        const float before = predelayLine.at(channel, 1 + static_cast<int>(predelayFade.source()));
        return before + (now - before) * predelayFade.progress(ahead);
    }

    void convolve(int first, int count) {
        if (count == 0) return;
        run(filters[current], wet, first, count);
        if (!isReplacing()) return;
        run(filters[1 - current], old, first, count);
        if (warming > 0) {
            for (size_t c = 0; c < 2; ++c) std::copy_n(old[c].begin() + first, count, wet[c].begin() + first);
            return;
        }
        for (size_t c = 0; c < 2; ++c)
            for (int i = 0; i < count; ++i) {
                const auto at = static_cast<size_t>(first + i);
                wet[c][at] = old[c][at] + (wet[c][at] - old[c][at]) * fade.progress(i);
            }
        fade.advance(count);
    }

    void run(Filter& filter, Buffers& out, int first, int count) {
        if (filter.convolver)
            filter.convolver->process({delayed[0].data() + first, delayed[1].data() + first},
                                      {out[0].data() + first, out[1].data() + first}, count);
        else
            for (auto& channel : out) std::fill_n(channel.begin() + first, count, 0.0f);
    }

    const Setting& impulse;
    const Setting& latency;
    const Setting& predelay;
    const Setting& start;
    const Setting& length;
    const Setting& stretch;
    const Setting& normalize;
    const Setting& highCut;
    const Setting& mix;
    CutFilters cuts;
    double sampleRate = 48000;
    int lag = 0;
    DelayLine predelayLine, dryLine;
    Buffers delayed, wet, old, dry;
    Crossfade fade;  // From the other filter to the current one.
    int warming = 0;  // Samples until the current filter gives output, which its latency holds back at first.
    Crossfade predelayFade;
    bool sounding = false;  // Whether there was any input since the last reset.

    std::array<Filter, 2> filters;  // The other one belongs to the background thread while `building`.
    size_t current = 0;
    Wanted requested;
    bool building = false;
    int interval = 0;
    int elapsed = 0;  // Samples since the build was asked for.
    std::unique_ptr<BackgroundTask> task;  // Last, so that it ends before what it uses.
};

}  // namespace

std::unique_ptr<Block> makeConvolution(const Settings& settings) { return std::make_unique<Convolution>(settings); }

}  // namespace react2ap
