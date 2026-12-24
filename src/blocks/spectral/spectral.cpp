#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numbers>
#include <optional>
#include <vector>

#include "blocks/registry.h"
#include "dsp/aligned_buffer.h"
#include "dsp/crossfade.h"
#include "dsp/fft.h"

namespace react2ap {
namespace {

constexpr size_t overlap = 4;
constexpr double freezeFadeMilliseconds = 100;
constexpr double thresholdOff = -120;
constexpr double thresholdWidth = 6;  // In dB.
constexpr float sustained = 0.9f;     // A bin below this share of what the blur holds is ending.

struct Spectrum {
    std::vector<float> re, im;

    void prepare(size_t bins) {
        re.resize(bins);
        im.resize(bins);
    }
    void fill(float real) {
        std::fill(re.begin(), re.end(), real);
        std::fill(im.begin(), im.end(), 0.0f);
    }
    float power(size_t k) const { return re[k] * re[k] + im[k] * im[k]; }
};

// The settings at one window position.
struct FrameSettings {
    double threshold = thresholdOff, reduction = 0, blur = 0;
    bool freeze = false;
};

// One window after the other, each a quarter of its length after the last. They lie at fixed distances from
// the activation, so that the output does not depend on when the engine calls the block.
class Spectral final : public Block {
public:
    explicit Spectral(const Settings& settings)
        : fftSize(settings["fftSize"]),
          threshold(settings["threshold"]),
          reduction(settings["reduction"]),
          blur(settings["blur"]),
          freeze(settings["freeze"]) {}

    void prepare(const PrepareInfo& info) override {
        sampleRate = info.sampleRate;
        channelCount = static_cast<size_t>(info.outputChannels);
        const size_t faster = sampleRate >= 176400 ? 4 : sampleRate >= 88200 ? 2 : 1;
        size = (size_t{1024} << static_cast<int>(fftSize.value())) * faster;
        hop = size / overlap;
        binCount = size / 2 + 1;

        fft.emplace(static_cast<int>(size));
        time.assign(size, 0.0f);
        packed.assign(size, 0.0f);
        window.resize(size);
        for (size_t i = 0; i < size; ++i)  // The square root of a Hann window.
            window[i] = static_cast<float>(std::sin(std::numbers::pi * static_cast<double>(i) / static_cast<double>(size)));
        for (auto& channel : channels) {
            for (auto* ring : {&channel.input, &channel.output}) ring->resize(size);
            for (auto* spectrum : {&channel.heard, &channel.before, &channel.phase, &channel.result, &channel.frozen})
                spectrum->prepare(binCount);
            channel.magnitude.resize(binCount);
        }
        for (auto* spectrum : {&turn, &heldTurn, &frozenTurn, &frozenPhase}) spectrum->prepare(binCount);
        gains.resize(binCount);
        powers.resize(binCount);
        freezeFade.prepare(sampleRate, freezeFadeMilliseconds);
        reset();
    }

    void reset() override {
        clear();
        freezeFade.snap(freeze.value());
    }

    void process(const ProcessArgs& args) override {
        const auto& in = args.inputs[0];
        const auto& out = args.output();
        forEachSegment(args.phase, args.frames, [&](int segment, int first, int count, int phase) {
            const auto from = static_cast<uint64_t>(args.position + first);
            if (phase == 0 && from % hop == 0 && sounding) runFrame(segment, from);
            for (int i = first; i < first + count; ++i) {
                const std::array<float, 2> x{in.channels[0][i], in.channels[1][i]};
                if (std::max(std::fabs(x[0]), std::fabs(x[1])) >= silenceLevel) {
                    if (!sounding) freezeFade.snap(freeze.value());
                    sounding = true;
                    quiet = 0;
                } else {
                    ++quiet;
                }
                const size_t at = static_cast<size_t>(args.position + i) & (size - 1);
                for (size_t c = 0; c < channelCount; ++c) {
                    if (!sounding) {
                        out.channels[c][i] = 0;
                        continue;
                    }
                    channels[c].input[at] = x[c];
                    out.channels[c][i] = channels[c].output[at];
                    channels[c].output[at] = 0;
                }
            }
        });
    }

    int latencySamples() const override { return static_cast<int>(size); }

    // The last window with sound, then the blur. 18 time constants are 156 dB, with room for many bins that
    // add up.
    int64_t tailSamples() const override {
        if (holdsFreeze()) return infiniteTail;
        double longest = blur.value();
        for (const auto& settings : history) longest = std::max(longest, settings.blur);
        return static_cast<int64_t>(size) + static_cast<int64_t>(std::ceil(18 * longest * sampleRate / 1000));
    }

private:
    struct Channel {
        std::vector<float> input, output;  // Rings of one window, indexed by the samples since activation.
        Spectrum heard, before;            // Of this window and the last one.
        Spectrum phase;                    // Of length 1.
        std::vector<float> magnitude;      // After the blur.
        Spectrum result, frozen;
    };

    bool holdsFreeze() const {
        return freeze.value() != 0 || freezeFade.target() != 0 || freezeFade.active() ||
               std::any_of(history.begin(), history.end(), [](const FrameSettings& s) { return s.freeze; });
    }

    void clear() {
        for (auto& channel : channels) {
            for (auto* values : {&channel.input, &channel.output, &channel.magnitude}) std::fill(values->begin(), values->end(), 0.0f);
            for (auto* spectrum : {&channel.before, &channel.result, &channel.frozen}) spectrum->fill(0);
            channel.phase.fill(1);
        }
        // How far the middle of each bin turns from one window to the next: a quarter for every bin.
        constexpr std::array<float, 4> quarters{1, 0, -1, 0};
        for (size_t k = 0; k < binCount; ++k) {
            turn.re[k] = quarters[k % 4];
            turn.im[k] = quarters[(k + 3) % 4];
        }
        heldTurn.fill(1);
        frozenTurn.fill(1);
        frozenPhase.fill(1);
        history = {};
        sounding = false;
        started = false;
        quiet = 0;
        emptyFrames = 0;
    }

    // The window ends right before the sample `end`, and its result begins there.
    void runFrame(int segment, uint64_t end) {
        // The middle of the window counts, which lies two windows back.
        const FrameSettings now{threshold.segmentStart(segment), reduction.segmentStart(segment), blur.segmentStart(segment),
                                freeze.value() != 0};
        if (started) history = {now, history[0], history[1]};
        else history.fill(now);
        started = true;
        const auto& settings = history[overlap / 2];

        const bool hasInput = quiet < static_cast<int64_t>(size);
        analyze(end, hasInput);
        findGains(settings);
        followTurns();
        if (settings.blur > 0) lockTurns(heldTurn);
        const double total = shape(settings.blur);

        const bool wasFading = freezeFade.active();
        freezeFade.request(settings.freeze ? 1 : 0);
        if (!wasFading && freezeFade.active() && freezeFade.target() != 0) captureFreeze();
        const bool plays = freezeFade.active() || freezeFade.target() != 0;
        if (plays) addFrozen();
        freezeFade.advance(static_cast<int>(hop));

        // Below silence, relative to the bin of a sine at full scale.
        const double silent = static_cast<double>(silenceLevel) * fullScale();
        if (hasInput || plays || total > silent * silent) {
            emptyFrames = 0;
            synthesize(end);
        } else if (++emptyFrames == static_cast<int>(overlap)) {
            clear();  // The last window that was not empty has been played.
        }
    }

    double fullScale() const { return static_cast<double>(size) / std::numbers::pi; }

    void analyze(uint64_t end, bool hasInput) {
        for (size_t c = 0; c < channelCount; ++c) {
            auto& heard = channels[c].heard;
            if (!hasInput) {
                heard.fill(0);
                continue;
            }
            for (size_t i = 0; i < size; ++i) time[i] = channels[c].input[(end + i) & (size - 1)] * window[i];
            fft->forwardOrdered(time.data(), packed.data());
            for (size_t k = 1; k + 1 < binCount; ++k) {
                heard.re[k] = packed[2 * k];
                heard.im[k] = packed[2 * k + 1];
            }
            heard.re[0] = packed[0];
            heard.re[binCount - 1] = packed[1];
            heard.im[0] = heard.im[binCount - 1] = 0;
        }
    }

    // The louder channel decides for both, which keeps the stereo image.
    void findGains(const FrameSettings& settings) {
        if (settings.threshold <= thresholdOff || settings.reduction <= 0) {
            std::fill(gains.begin(), gains.end(), 1.0f);
            return;
        }
        const double reference = 20 * std::log10(fullScale());
        const double lowest = settings.threshold - thresholdWidth / 2;
        const auto powerOf = [&](double decibels) { return static_cast<float>(std::pow(10.0, (decibels + reference) / 10)); };
        const float low = powerOf(lowest), high = powerOf(lowest + thresholdWidth);
        const auto reduced = static_cast<float>(std::pow(10.0, -settings.reduction / 20));
        for (size_t k = 0; k < binCount; ++k) {
            float power = channels[0].heard.power(k);
            if (channelCount == 2) power = std::max(power, channels[1].heard.power(k));
            if (power >= high) {
                gains[k] = 1;
            } else if (power <= low) {
                gains[k] = reduced;
            } else {
                const double t = (10 * std::log10(static_cast<double>(power)) - reference - lowest) / thresholdWidth;
                gains[k] = static_cast<float>(std::pow(10.0, -settings.reduction * (1 - t * t * (3 - 2 * t)) / 20));
            }
        }
    }

    // How far each bin turns from window to window, the same for both channels. Sound that is ending no
    // longer counts, because a window that is only partly filled turns differently.
    void followTurns() {
        for (size_t k = 0; k < binCount; ++k) {
            float re = 0, im = 0, power = 0, held = 0;
            for (size_t c = 0; c < channelCount; ++c) {
                const auto& heard = channels[c].heard;
                const auto& before = channels[c].before;
                re += heard.re[k] * before.re[k] + heard.im[k] * before.im[k];
                im += heard.im[k] * before.re[k] - heard.re[k] * before.im[k];
                power += heard.power(k);
                held += channels[c].magnitude[k] * channels[c].magnitude[k];
            }
            powers[k] = held;
            const float length = std::sqrt(re * re + im * im);
            if (length > 0 && power >= sustained * sustained * held) {
                turn.re[k] = re / length;
                turn.im[k] = im / length;
            }
        }
    }

    // Applies the gains and the blur. Returns the power of the result.
    double shape(double blurMilliseconds) {
        const float keep = blurMilliseconds > 0 ? static_cast<float>(std::exp(-1000.0 * static_cast<double>(hop) / (blurMilliseconds * sampleRate))) : 0.0f;
        double total = 0;
        for (size_t c = 0; c < channelCount; ++c) {
            auto& channel = channels[c];
            auto& phase = channel.phase;
            for (size_t k = 0; k < binCount; ++k) {
                const float re = channel.heard.re[k], im = channel.heard.im[k];
                const float length = std::sqrt(re * re + im * im);
                const float wanted = length * gains[k];
                const float magnitude = wanted + (channel.magnitude[k] - wanted) * keep;
                if (length > 0 && wanted >= sustained * magnitude) {
                    phase.re[k] = re / length;
                    phase.im[k] = im / length;
                } else {  // What the blur still holds goes on at its own frequency.
                    const float turnedRe = phase.re[k] * heldTurn.re[k] - phase.im[k] * heldTurn.im[k];
                    const float turnedIm = phase.re[k] * heldTurn.im[k] + phase.im[k] * heldTurn.re[k];
                    const float correction = 1.5f - 0.5f * (turnedRe * turnedRe + turnedIm * turnedIm);  // Keeps the length at 1.
                    phase.re[k] = turnedRe * correction;
                    phase.im[k] = turnedIm * correction;
                }
                channel.magnitude[k] = magnitude;
                channel.result.re[k] = phase.re[k] * magnitude;
                channel.result.im[k] = phase.im[k] * magnitude;
                total += static_cast<double>(magnitude) * static_cast<double>(magnitude);
            }
            std::swap(channel.heard, channel.before);
        }
        return total;
    }

    void captureFreeze() {
        std::fill(powers.begin(), powers.end(), 0.0f);
        for (size_t c = 0; c < channelCount; ++c) {
            auto& channel = channels[c];
            std::copy(channel.result.re.begin(), channel.result.re.end(), channel.frozen.re.begin());
            std::copy(channel.result.im.begin(), channel.result.im.end(), channel.frozen.im.begin());
            for (size_t k = 0; k < binCount; ++k) powers[k] += channel.result.power(k);
        }
        frozenPhase.fill(1);
        lockTurns(frozenTurn);
    }

    // Every bin turns with the peak of `powers` it belongs to. On their own they would drift apart after a
    // while.
    void lockTurns(Spectrum& locked) {
        const auto isPeak = [&](size_t k) {
            for (size_t other = k < 2 ? 0 : k - 2; other <= std::min(k + 2, binCount - 1); ++other)
                if (powers[other] > powers[k] || (powers[other] == powers[k] && other < k)) return false;
            return true;
        };
        const auto assign = [&](size_t from, size_t to, size_t peak) {
            std::fill(locked.re.begin() + static_cast<std::ptrdiff_t>(from), locked.re.begin() + static_cast<std::ptrdiff_t>(to), turn.re[peak]);
            std::fill(locked.im.begin() + static_cast<std::ptrdiff_t>(from), locked.im.begin() + static_cast<std::ptrdiff_t>(to), turn.im[peak]);
        };
        size_t begin = 0;  // Of the bins without a peak yet.
        size_t last = binCount;
        for (size_t k = 0; k < binCount; ++k) {
            if (!isPeak(k)) continue;
            if (last < binCount) {  // The weakest bin between two peaks parts them.
                const auto first = powers.begin();
                const auto valley = static_cast<size_t>(std::min_element(first + static_cast<std::ptrdiff_t>(last), first + static_cast<std::ptrdiff_t>(k)) - first);
                assign(begin, valley, last);
                begin = valley;
            }
            last = k;
        }
        if (last < binCount) assign(begin, binCount, last);
    }

    void addFrozen() {
        const float progress = freezeFade.progress();
        const float share = freezeFade.target() != 0 ? progress : 1 - progress;
        for (size_t c = 0; c < channelCount; ++c) {
            auto& result = channels[c].result;
            const auto& frozen = channels[c].frozen;
            for (size_t k = 0; k < binCount; ++k) {
                const float re = frozen.re[k] * frozenPhase.re[k] - frozen.im[k] * frozenPhase.im[k];
                const float im = frozen.re[k] * frozenPhase.im[k] + frozen.im[k] * frozenPhase.re[k];
                result.re[k] += (re - result.re[k]) * share;
                result.im[k] += (im - result.im[k]) * share;
            }
        }
        for (size_t k = 0; k < binCount; ++k) {
            const float re = frozenPhase.re[k] * frozenTurn.re[k] - frozenPhase.im[k] * frozenTurn.im[k];
            const float im = frozenPhase.re[k] * frozenTurn.im[k] + frozenPhase.im[k] * frozenTurn.re[k];
            const float correction = 1.5f - 0.5f * (re * re + im * im);  // Keeps the length at 1.
            frozenPhase.re[k] = re * correction;
            frozenPhase.im[k] = im * correction;
        }
    }

    void synthesize(uint64_t end) {
        // The FFT multiplies by its size, and the squared windows add up to 2.
        const float scale = 0.5f / static_cast<float>(size);
        for (size_t c = 0; c < channelCount; ++c) {
            auto& channel = channels[c];
            packed[0] = channel.result.re[0];
            packed[1] = channel.result.re[binCount - 1];
            for (size_t k = 1; k + 1 < binCount; ++k) {
                packed[2 * k] = channel.result.re[k];
                packed[2 * k + 1] = channel.result.im[k];
            }
            fft->inverseOrdered(packed.data(), time.data());
            for (size_t i = 0; i < size; ++i) channel.output[(end + i) & (size - 1)] += time[i] * window[i] * scale;
        }
    }

    const Setting& fftSize;
    const Setting& threshold;
    const Setting& reduction;
    const Setting& blur;
    const Setting& freeze;

    double sampleRate = 48000;
    size_t channelCount = 1;
    size_t size = 2048, hop = 512, binCount = 1025;
    std::optional<RealFft> fft;
    AlignedBuffer time, packed;
    std::vector<float> window, gains, powers;
    std::array<Channel, 2> channels;
    Spectrum turn, heldTurn, frozenTurn, frozenPhase;  // Of length 1.
    Crossfade freezeFade;
    std::array<FrameSettings, overlap / 2 + 1> history;  // The newest first.
    bool sounding = false;  // Windows only run from the first sound on.
    bool started = false;   // Whether one has run.
    int64_t quiet = 0;      // Samples since the last one above silence.
    int emptyFrames = 0;
};

}  // namespace

std::unique_ptr<Block> makeSpectral(const Settings& settings) { return std::make_unique<Spectral>(settings); }

}  // namespace react2ap
