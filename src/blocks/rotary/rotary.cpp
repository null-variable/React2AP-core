#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>

#include "blocks/inner_lfo.h"
#include "blocks/registry.h"
#include "dsp/delay_line.h"
#include "dsp/glide.h"
#include "dsp/one_pole.h"
#include "dsp/svf.h"
#include "dsp/waves.h"

namespace react2ap {
namespace {

constexpr double splitHz = 800;
constexpr double shadowHz = 3000;    // Above this the horn gets darker while it points away.
constexpr double darkest = 0.3;      // What is left of the treble then.
constexpr double micsApart = 0.25;   // In turns.
constexpr double speedOfSound = 343;  // In m/s.

struct Rotor {
    std::array<double, 3> speeds;  // In Hz: stop, slow, fast.
    double seconds;                // From slow to fast.
    double radius;                 // In metres.
    double nearDepth, farDepth;    // How much of the level the rotation takes away at either distance.
};

constexpr std::array<Rotor, 2> rotors{{
    {{0, 0.8, 6.7}, 1, 0.18, 0.8, 0.3},  // Horn.
    {{0, 0.7, 5.7}, 4, 0.12, 0.5, 0.15},  // Drum.
}};

// A Linkwitz-Riley split with 24 dB per octave.
class Split {
public:
    void prepare(double sampleRate) {
        coefficients = SvfCoefficients::make(splitHz, std::numbers::sqrt2, sampleRate);
        reset();
    }

    void reset() {
        for (auto* filter : {&first, &low, &high}) filter->reset();
    }

    // The high part comes first, like the rotors.
    std::array<float, 2> process(float input) {
        const auto half = first.process(input, coefficients);
        return {high.process(half.high, coefficients).high, low.process(half.low, coefficients).low};
    }

private:
    SvfCoefficients coefficients;
    Svf first, low, high;
};

class Rotary final : public Block {
public:
    explicit Rotary(const Settings& settings)
        : speed(settings["speed"]),
          acceleration(settings["acceleration"]),
          balance(settings["balance"]),
          distance(settings["distance"]),
          mix(settings["mix"]) {}

    void prepare(const PrepareInfo& info) override {
        sampleRate = info.sampleRate;
        split.prepare(sampleRate);
        shadowCoefficient = OnePole::coefficient(shadowHz, sampleRate);
        line.prepare(static_cast<int>(std::ceil(longestDelay())) + 3, 1);
        reset();
    }

    void reset() override {
        split.reset();
        line.reset();
        shadows = {};
        sounding = started = false;
    }

    void process(const ProcessArgs& args) override {
        const auto& input = args.inputs[0];
        const auto& output = args.output();
        forEachSegment(args.phase, args.frames, [&](int segment, int first, int count, int phase) {
            if (phase == 0 || !started) turn(segment);
            if (!sounding) sounding = hasSound(input, first, count);

            const Glide side(balance.segmentStart(segment) / 100, balance.segmentEnd(segment) / 100);
            const Glide wet(mix.segmentStart(segment) / 100, mix.segmentEnd(segment) / 100);
            for (int i = 0; i < count; ++i) {
                const int at = phase + i;
                const std::array<float, 2> in{input.channels[0][first + i], input.channels[1][first + i]};
                // The cabinet has one amplifier. The two microphones make the sound stereo.
                line.push(split.process((in[0] + in[1]) * 0.5f));
                const float horn = std::min(1.0f, 1 + side(at)), drum = std::min(1.0f, 1 - side(at));
                for (size_t mic = 0; mic < 2; ++mic) {
                    const float x = line.interpolated(0, delays(mic, at));
                    const float dark = shadows[mic].lowpass(x, shadowCoefficient);
                    const float treble = (x - dark) * static_cast<float>(brightness(mic, at));
                    const float sum = (dark + treble) * static_cast<float>(gains(mic, at)) * horn +
                                      line.interpolated(1, delays(2 + mic, at)) * static_cast<float>(gains(2 + mic, at)) * drum;
                    output.channels[mic][first + i] = in[mic] + (sum - in[mic]) * wet(at);
                }
            }
        });
    }

    int64_t tailSamples() const override {
        // Every pole of the split is double.
        const double g = std::tan(std::numbers::pi * splitHz / sampleRate);
        const double radius = std::sqrt((1 - g * std::numbers::sqrt2 + g * g) / (1 + g * std::numbers::sqrt2 + g * g));
        return static_cast<int64_t>(std::ceil(2 * std::log(1e8) / -std::log(radius) + longestDelay())) +
               OnePole::decaySamples(shadowHz, sampleRate, 120);
    }

private:
    double delayOf(const Rotor& rotor, double facing) const {
        return DelayLine::minInterpolatedDelay + rotor.radius * (1 - facing) / speedOfSound * sampleRate;
    }

    double longestDelay() const { return std::max(delayOf(rotors[0], -1), delayOf(rotors[1], -1)); }

    // Moves the rotors on to the next grid point. They start with the first sound, because the first call
    // may come earlier, depending on the buffer size.
    void turn(int segment) {
        const auto wanted = static_cast<size_t>(speed.value());
        const double interval = controlInterval / sampleRate;
        if (sounding) {
            for (auto* values : {&delays, &gains}) values->from = values->to;
            brightness.from = brightness.to;
        } else {
            angles = {};
            for (size_t r = 0; r < rotors.size(); ++r) speeds[r] = rotors[r].speeds[wanted];
            place(segment, false);
        }
        for (size_t r = 0; r < rotors.size(); ++r) {
            const auto& rotor = rotors[r];
            const double step = (rotor.speeds[2] - rotor.speeds[1]) / rotor.seconds *
                                acceleration.segmentStart(segment) / 100 * interval;
            speeds[r] += std::clamp(rotor.speeds[wanted] - speeds[r], -step, step);
            angles[r] = fraction(angles[r] + speeds[r] * interval);
        }
        place(segment + 1, true);
        started = true;
    }

    // What the microphones hear at a grid point.
    void place(int point, bool atEnd) {
        const double far = distance.segmentStart(point) / 100;
        for (size_t r = 0; r < rotors.size(); ++r)
            for (size_t mic = 0; mic < 2; ++mic) {
                const auto& rotor = rotors[r];
                // 1 while the rotor points at the microphone and -1 while it points away.
                const double facing = sineWave(fraction(angles[r] + 0.25 + micsApart * static_cast<double>(mic)));
                const double depth = rotor.nearDepth + (rotor.farDepth - rotor.nearDepth) * far;
                const size_t index = 2 * r + mic;
                (atEnd ? delays.to : delays.from)[index] = delayOf(rotor, facing);
                (atEnd ? gains.to : gains.from)[index] = 1 - depth * (1 - facing) / 2;
                if (r == 0) (atEnd ? brightness.to : brightness.from)[mic] = 1 - (1 - darkest) * (1 - facing) / 2;
            }
    }

    const Setting& speed;
    const Setting& acceleration;
    const Setting& balance;
    const Setting& distance;
    const Setting& mix;
    double sampleRate = 48000;
    Split split;
    DelayLine line;  // The horn and the drum take the place of the two channels.
    float shadowCoefficient = 0;
    std::array<OnePole, 2> shadows;  // For each microphone.
    std::array<double, 2> angles{}, speeds{};  // In turns and in Hz, for each rotor.
    MovingValues<4> delays, gains;  // Horn left, horn right, drum left, drum right.
    MovingValues<2> brightness;     // Of the horn.
    bool sounding = false;
    bool started = false;
};

}  // namespace

std::unique_ptr<Block> makeRotary(const Settings& settings) { return std::make_unique<Rotary>(settings); }

}  // namespace react2ap
