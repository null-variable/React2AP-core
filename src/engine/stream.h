// Analysis data on its way from a block to the screen. The audio thread only collects, and only while
// someone is subscribed. The message thread works out the results, once for each screen frame.
#pragma once

#include <array>
#include <atomic>
#include <variant>
#include <vector>

namespace react2ap {

// Stands for silence, because JSON has no infinity.
inline constexpr float silentDecibels = -200;

struct SpectrumData {
    std::vector<float> decibels;  // size / 2 bins from 0 Hz. A sine at full scale reaches 0 dB.
};

struct MeterData {
    int channels = 1;
    std::array<float, 2> peak{}, rms{};  // In dBFS. The peak is the highest since the last frame.
};

// From the dynamics blocks: the strongest reduction since the last frame, in dB. 0 is none.
struct ReductionData {
    int channels = 1;
    std::array<float, 2> decibels{};
};

struct LoudnessData {
    float momentary = silentDecibels, shortTerm = silentDecibels, integrated = silentDecibels;  // In LUFS.
};

struct WaveformData {
    std::vector<std::vector<float>> channels;  // Samples, or a minimum and a maximum for each stretch.
};

struct CorrelationData {
    float value = 0;            // -1 to 1. 0 when there is nothing to compare.
    std::vector<float> points;  // x and y in turn. Mono is a vertical line, left leans to the left.
};

// The latest value of a modulation source: 0 to 1, or -1 to 1.
struct ModData {
    float value = 0;
};

using StreamData =
    std::variant<SpectrumData, MeterData, ReductionData, LoudnessData, WaveformData, CorrelationData, ModData>;

class StreamSource {
public:
    virtual ~StreamSource() = default;

    // ---- Message thread

    // Also needed after each activation, which starts the positions anew.
    void setActive(bool on) {
        if (on) restart();
        quietSeconds = 0;
        active.store(on, std::memory_order_relaxed);
    }

    // `seconds` have passed since the last call. False when `out` has not changed.
    bool update(double seconds, StreamData& out) {
        const auto news = read(out);
        if (news != News::none) {
            quietSeconds = 0;
            return news == News::ready;
        }
        quietSeconds += seconds;
        return quietSeconds > patience && readSilence(seconds, out);
    }

protected:
    enum class News { none, collecting, ready };

    // Audio thread.
    bool isActive() const { return active.load(std::memory_order_relaxed); }

private:
    // Blocks and hosts stop working in silence. Longer than any usual buffer, so that waiting for the
    // next one does not count.
    static constexpr double patience = 0.25;

    // Forgets what came in before the subscription.
    virtual void restart() = 0;
    virtual News read(StreamData& out) = 0;
    // Nothing has come in for a while. Goes on as if `seconds` of silence had.
    virtual bool readSilence(double seconds, StreamData& out) = 0;

    std::atomic<bool> active{false};
    double quietSeconds = 0;
};

}  // namespace react2ap
