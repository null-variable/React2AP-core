// Loudness as in ITU-R BS.1770-4 and EBU R 128.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <numbers>
#include <vector>

#include "blocks/registry.h"
#include "engine/stream.h"
#include "platform/handoff.h"

namespace react2ap {
namespace {

// Short enough that the momentary loudness of a 400 ms tone comes out right wherever the tone starts.
constexpr double stepSeconds = 0.01;
constexpr size_t momentarySteps = 40, shortTermSteps = 300;
constexpr size_t gateSteps = 10;  // The integrated loudness takes in a momentary value every 100 ms.
constexpr double resetMark = -1;  // Goes through the same ring as the powers, so the order stays right.

double toLufs(double power) {
    return power > 0 ? std::max<double>(silentDecibels, -0.691 + 10 * std::log10(power)) : silentDecibels;
}

// The two filters of the K weighting. The standard only lists coefficients for 48 kHz. These are the
// analog filters behind them, so that other sample rates get the same response.
class KWeighting {
public:
    explicit KWeighting(double sampleRate) {
        const double k = warp(1681.974450955533, sampleRate);
        const double q = 0.7071752369554196;
        const double high = std::pow(10, 3.999843853973347 / 20), band = std::pow(high, 0.4996667741545416);
        const double a0 = 1 + k / q + k * k;
        shelf = {(high + band * k / q + k * k) / a0, 2 * (k * k - high) / a0, (high - band * k / q + k * k) / a0,
                 2 * (k * k - 1) / a0, (1 - k / q + k * k) / a0};

        const auto divisor = [](double g) { return 1 + g / highpassQ + g * g; };
        const double g = warp(highpassFrequency, sampleRate), d = divisor(g);
        // The standard leaves out the division at 48 kHz, so its high-pass is slightly louder than 1.
        const double gain = divisor(warp(highpassFrequency, 48000)) / d;
        highpass = {gain, -2 * gain, gain, 2 * (g * g - 1) / d, (1 - g / highpassQ + g * g) / d};
    }

    void reset() { shelf.z1 = shelf.z2 = highpass.z1 = highpass.z2 = 0; }
    double next(double sample) { return highpass.next(shelf.next(sample)); }

private:
    static constexpr double highpassFrequency = 38.13547087602444, highpassQ = 0.5003270373238773;

    static double warp(double frequency, double sampleRate) { return std::tan(std::numbers::pi * frequency / sampleRate); }

    struct Section {
        double b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0;
        double z1 = 0, z2 = 0;

        double next(double x) {
            const double y = b0 * x + z1;
            z1 = b1 * x - a1 * y + z2;
            z2 = b2 * x - a2 * y;
            return y;
        }
    };

    Section shelf, highpass;
};

// The loudness of everything so far, without the quiet parts.
class IntegratedLoudness {
public:
    void prepare() {
        powers.reserve(maxPowers);
        clear();
    }

    void clear() {
        powers.clear();
        bins.fill({});
        usesBins = false;
        sum = 0;
        count = 0;
    }

    void add(double power) {
        if (toLufs(power) <= quietest) return;
        sum += power;
        ++count;
        if (!usesBins && powers.size() == maxPowers) {
            usesBins = true;
            for (const double old : powers) addToBin(old);
            powers.clear();
        }
        if (usesBins) addToBin(power);
        else powers.push_back(power);
    }

    double value() const {
        if (count == 0) return silentDecibels;
        const double gate = sum / static_cast<double>(count) / 10;  // 10 LU below the average.
        double loud = 0;
        int64_t loudCount = 0;
        for (const double power : powers)
            if (power > gate) {
                loud += power;
                ++loudCount;
            }
        for (const auto& bin : bins)
            if (bin.count > 0 && bin.sum / static_cast<double>(bin.count) > gate) {
                loud += bin.sum;
                loudCount += bin.count;
            }
        return toLufs(loud / static_cast<double>(loudCount));
    }

private:
    static constexpr double quietest = -70;     // In LUFS.
    static constexpr size_t maxPowers = 72000;  // Two hours.
    static constexpr size_t binCount = 1000;    // 0.1 LU each, up to 30 LUFS.

    struct Bin {
        double sum = 0;
        int64_t count = 0;
    };

    void addToBin(double power) {
        const double index = std::clamp((toLufs(power) - quietest) * 10, 0.0, static_cast<double>(binCount - 1));
        auto& bin = bins[static_cast<size_t>(index)];
        bin.sum += power;
        ++bin.count;
    }

    std::vector<double> powers;
    std::array<Bin, binCount> bins{};  // Take over once `powers` is full.
    bool usesBins = false;
    double sum = 0;
    int64_t count = 0;
};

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
