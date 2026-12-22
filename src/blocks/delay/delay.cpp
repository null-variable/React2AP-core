#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <numbers>

#include "blocks/registry.h"
#include "dsp/crossfade.h"
#include "dsp/cut_filters.h"
#include "dsp/delay_line.h"
#include "dsp/fast_tanh.h"
#include "dsp/glide.h"
#include "dsp/soft_limit.h"

namespace react2ap {
namespace {

constexpr double minDelay = DelayLine::minInterpolatedDelay;
constexpr double timeFadeMilliseconds = 50;
constexpr double pitchSeconds = 0.2;
constexpr double wowMilliseconds = 5, flutterMilliseconds = 0.5;
constexpr double flutterHz = 6;

enum class Mode { stereo, pingPong, mono };
enum class Smoothing { interpolate, crossfade, pitch };

using Pair = std::array<float, 2>;

// Where one channel reads, in samples. Follows the wanted time in the chosen way.
class ReadPosition {
public:
    void prepare(double rate) {
        fade.prepare(rate, timeFadeMilliseconds);
        approach = 1 - std::exp(-controlInterval / (pitchSeconds * rate));
    }

    void snap(double wanted, Smoothing smoothing) {
        fade.snap(wanted);
        position = wanted;
        step = 0;
        current = smoothing;
    }

    // Call at every grid point. A running fade finishes the way it started.
    void startSegment(double wanted, Smoothing smoothing) {
        position += step;
        step = 0;
        if (fade.active()) return;
        if (smoothing == Smoothing::pitch) {
            if (current != Smoothing::pitch) position = fade.target();
            const double distance = wanted - position;
            // Between half and double speed, like a tape machine.
            step = std::fabs(distance) < 0.01
                       ? distance
                       : std::clamp(distance * approach, -1.0 * controlInterval, 0.5 * controlInterval);
        } else {
            if (current == Smoothing::pitch) fade.snap(position);
            fade.request(wanted);
        }
        current = smoothing;
    }

    void advance(int samples) { fade.advance(samples); }

    // `phase` counts from the last grid point, `ahead` from the last call of advance.
    template <typename Read>
    float read(Read&& tap, int phase, int ahead) const {
        if (current == Smoothing::pitch) return tap(position + step * phase / controlInterval);
        if (!fade.active()) return tap(fade.target());
        const float progress = fade.progress(ahead);
        if (current == Smoothing::interpolate)
            return tap(fade.source() + (fade.target() - fade.source()) * static_cast<double>(progress));
        const float old = tap(fade.source());
        return old + (tap(fade.target()) - old) * progress;
    }

    double longest() const {
        return current == Smoothing::pitch ? position + std::max(0.0, step) : std::max(fade.source(), fade.target());
    }

private:
    Crossfade fade;
    double position = minDelay, step = 0;  // Only for pitch.
    double approach = 1;
    Smoothing current = Smoothing::crossfade;
};

// Tape speed variations from -1 to 1. They start at 0.
struct Wobble {
    double wow = 0, flutter = 0;

    static Wobble at(int64_t sample, double sampleRate) {
        const double seconds = static_cast<double>(sample) / sampleRate;
        // A new random target every second makes a movement of about 0.5 Hz.
        const auto index = static_cast<uint32_t>(seconds);
        const double t = seconds - index;
        const double from = target(index), to = target(index + 1);
        return {from + (to - from) * t * t * (3 - 2 * t), std::sin(2 * std::numbers::pi * flutterHz * seconds)};
    }

private:
    static double target(uint32_t index) {
        if (index == 0) return 0;
        uint32_t x = index * 0x9E3779B9u;
        x = (x ^ (x >> 16)) * 0x85EBCA6Bu;
        x = (x ^ (x >> 13)) * 0xC2B2AE35u;
        return static_cast<double>(x ^ (x >> 16)) / 2147483648.0 - 1;
    }
};

// What goes into the two lines.
Pair route(Mode mode, const Pair& input, const Pair& echo) {
    const float middle = (input[0] + input[1]) * 0.5f;
    switch (mode) {
        case Mode::stereo: break;
        case Mode::pingPong: return {middle + echo[1], echo[0]};
        case Mode::mono: {
            const float both = middle + (echo[0] + echo[1]) * 0.5f;
            return {both, both};
        }
    }
    return {input[0] + echo[0], input[1] + echo[1]};
}

class Delay final : public Block {
public:
    explicit Delay(const Settings& settings)
        : time(settings["time"]),
          timeRight(settings["timeRight"]),
          link(settings["link"]),
          feedback(settings["feedback"]),
          mode(settings["mode"]),
          cuts(settings["lowCut"], settings["highCut"]),
          saturation(settings["saturation"]),
          limit(settings["limit"]),
          wow(settings["wow"]),
          flutter(settings["flutter"]),
          smoothing(settings["smoothing"]),
          mix(settings["mix"]) {}

    void prepare(const PrepareInfo& info) override {
        sampleRate = info.sampleRate;
        maxDelay = std::max(minDelay, std::ceil(toSamples(std::max(time.maximum, timeRight.maximum))));
        maxRead = maxDelay + std::ceil(toSamples(wowMilliseconds + flutterMilliseconds));
        line.prepare(static_cast<int>(maxRead) + 2, 1);
        for (auto& position : positions) position.prepare(sampleRate);
        for (auto* fade : {&modeFade, &limitFade}) fade->prepare(sampleRate);
        cuts.prepare(sampleRate);
        reset();
    }

    void reset() override {
        line.reset();
        for (size_t c = 0; c < 2; ++c) positions[c].snap(wantedDelay(c, 0), wantedSmoothing());
        modeFade.snap(mode.value());
        limitFade.snap(limit.value());
        cuts.reset();
        sounding = false;
        clock = 0;
        wobbleStart = wobbleEnd = {};
    }

    void process(const ProcessArgs& args) override {
        const auto& input = args.inputs[0];
        const auto& output = args.output();
        const auto second = static_cast<size_t>(input.channelCount - 1);
        forEachSegment(args.phase, args.frames, [&](int segment, int first, int count, int phase) {
            if (phase == 0) startSegment(segment);
            cuts.setSegment(segment, phase);

            const Glide amount(feedback.segmentStart(segment) / 100, feedback.segmentEnd(segment) / 100);
            const Glide wet(mix.segmentStart(segment) / 100, mix.segmentEnd(segment) / 100);
            const Glide drive(saturation.segmentStart(segment) / 100, saturation.segmentEnd(segment) / 100);
            const double offsetStart = wobbleSamples(wobbleStart, wow.segmentStart(segment), flutter.segmentStart(segment));
            const double offsetChange =
                wobbleSamples(wobbleEnd, wow.segmentEnd(segment), flutter.segmentEnd(segment)) - offsetStart;
            const bool saturates = drive.start != 0 || drive.change != 0;

            for (int i = 0; i < count; ++i) {
                const int at = phase + i;
                const Pair in{input.channels[0][first + i], input.channels[second][first + i]};
                sounding = sounding || std::max(std::fabs(in[0]), std::fabs(in[1])) >= silenceLevel;

                const double offset = offsetStart + offsetChange * at / controlInterval;
                const float limited = limitFade.next(limit.value());
                Pair echo;
                for (size_t c = 0; c < 2; ++c) {
                    float x = positions[c].read(
                        [&](double delay) {
                            return line.interpolated(c, offset == 0 ? delay : std::clamp(delay + offset, minDelay, maxRead));
                        },
                        at, i);
                    x = cuts.run(c, x, at, i);
                    if (saturates) x += drive(at) * (fastTanh(x) - x);
                    echo[c] = x + limited * (softLimit(x) - x);
                }

                const float gain = amount(at);
                const Pair returned{echo[0] * gain, echo[1] * gain};
                Pair written = route(toMode(modeFade.target()), in, returned);
                if (modeFade.active()) {
                    const Pair old = route(toMode(modeFade.source()), in, returned);
                    for (size_t c = 0; c < 2; ++c) written[c] = old[c] + (written[c] - old[c]) * modeFade.progress(i);
                }
                line.push(written);
                for (size_t c = 0; c < 2; ++c) output.channels[c][first + i] = in[c] + (echo[c] - in[c]) * wet(at);
            }
            modeFade.advance(count);
            cuts.advance(count);
            for (auto& position : positions) position.advance(count);
        });
    }

    // The first echo is as loud as the input, and every further one is quieter by `feedback`.
    int64_t tailSamples() const override {
        const double amount = feedback.value() / 100;
        if (amount >= 1) return infiniteTail;
        const double longest = std::max({positions[0].longest(), positions[1].longest(), wantedDelay(0, 0), wantedDelay(1, 0)});
        // The filter and the tape movement lengthen every round trip.
        const double trip = longest + toSamples(wowMilliseconds * wow.value() + flutterMilliseconds * flutter.value()) / 100 +
                            cuts.delaySamples() + 2;
        const double trips = amount > 0 ? 1 + std::log(1e-6) / std::log(amount) : 1;
        return static_cast<int64_t>(std::ceil(trip * trips)) + cuts.lowCutTail();
    }

private:
    static Mode toMode(double index) { return static_cast<Mode>(static_cast<int>(index)); }
    Smoothing wantedSmoothing() const { return static_cast<Smoothing>(static_cast<int>(smoothing.value())); }
    double toSamples(double milliseconds) const { return milliseconds * sampleRate / 1000; }

    double wantedDelay(size_t channel, int segment) const {
        const bool own = channel == 1 && link.value() == 0 && toMode(mode.value()) != Mode::mono;
        return std::clamp(toSamples((own ? timeRight : time).segmentStart(segment)), minDelay, maxDelay);
    }

    double wobbleSamples(const Wobble& wobble, double wowDepth, double flutterDepth) const {
        return toSamples(wobble.wow * wowDepth * wowMilliseconds + wobble.flutter * flutterDepth * flutterMilliseconds) / 100;
    }

    // Everything here only changes at grid points, so that the output does not depend on the buffer size.
    void startSegment(int segment) {
        for (size_t c = 0; c < 2; ++c) positions[c].startSegment(wantedDelay(c, segment), wantedSmoothing());
        modeFade.request(mode.value());

        // The tape starts with the first sound. The first call may come earlier, depending on the buffer size.
        if (!sounding) return;
        clock += controlInterval;
        wobbleStart = wobbleEnd;
        if (wow.maximum > 0 || flutter.maximum > 0) wobbleEnd = Wobble::at(clock, sampleRate);
    }

    const Setting& time;
    const Setting& timeRight;
    const Setting& link;
    const Setting& feedback;
    const Setting& mode;
    CutFilters cuts;
    const Setting& saturation;
    const Setting& limit;
    const Setting& wow;
    const Setting& flutter;
    const Setting& smoothing;
    const Setting& mix;
    double sampleRate = 48000;
    double maxDelay = minDelay, maxRead = minDelay;
    DelayLine line;
    std::array<ReadPosition, 2> positions;
    Crossfade modeFade, limitFade;
    bool sounding = false;
    int64_t clock = 0;
    Wobble wobbleStart, wobbleEnd;  // At both ends of the current segment.
};

}  // namespace

std::unique_ptr<Block> makeDelay(const Settings& settings) { return std::make_unique<Delay>(settings); }

}  // namespace react2ap
