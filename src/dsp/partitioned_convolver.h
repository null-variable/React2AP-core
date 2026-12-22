// Convolution with long impulse responses. Partitions double in size along the response, and the
// large ones are computed ahead of time on the real-time pool.
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

#include "dsp/aligned_buffer.h"
#include "dsp/fft.h"
#include "platform/realtime_pool.h"

namespace react2ap {

// Two channels in and out. Everything is allocated on creation, which is slow for long responses.
class PartitionedConvolver {
public:
    static constexpr int smallest = 64, largest = 16384;

    // One response for both channels or one for each, equally long and not empty. A latency of 0 runs
    // the first taps directly. Otherwise it is a power of two from `smallest` to `largest` / 2, and
    // the size of the first partitions.
    PartitionedConvolver(std::span<const std::vector<float>> responses, int latency) : lag(latency) {
        const int length = static_cast<int>(responses[0].size());
        first = lag == 0 ? smallest : lag;
        int size = first;
        // In samples after the input. Output that is due after `size` samples has to be computed at
        // once. After twice as many there is time for `size` samples in between.
        int due = first;
        while (due - lag < length) {
            const int rest = (length - (due - lag) + size - 1) / size;
            const int count = size == largest ? rest : std::min(rest, size == first ? 3 : 2);
            stages.push_back(std::make_unique<Stage>(*this, responses, size, due - lag, count, size == first));
            due += count * size;
            if (size < largest) size *= 2;
        }
        if (lag == 0)
            for (size_t c = 0; c < 2; ++c) {
                const auto& taps = responses[std::min(c, responses.size() - 1)];
                std::copy_n(taps.begin(), std::min(length, smallest), direct[c].begin());
            }
        int biggest = first;
        for (const auto& stage : stages) biggest = std::max(biggest, stage->size);
        mask = static_cast<int64_t>(biggest) * 4 - 1;
        for (auto& channel : ring) channel.assign(static_cast<size_t>(mask + 1), 0.0f);
    }

    int latencySamples() const { return lag; }

    // Audio thread. Leaves old samples in place where nothing reads them any more, to stay fast.
    void reset() {
        for (auto& stage : stages) stage->reset();
        for (auto& channel : recent) channel.fill(0);
        position = 0;
    }

    // Input and output may be the same memory.
    void process(const std::array<const float*, 2>& input, const std::array<float*, 2>& output, int frames) {
        for (int done = 0; done < frames;) {
            const int at = static_cast<int>(position % first);
            const int count = std::min(frames - done, first - at);
            // Both inputs first, because either may share memory with either output.
            for (size_t c = 0; c < 2; ++c) {
                std::copy_n(input[c] + done, count, ring[c].begin() + (position & mask));
                if (lag == 0) std::copy_n(input[c] + done, count, recent[c].begin() + smallest + at);
            }
            for (size_t c = 0; c < 2; ++c) {
                float* out = output[c] + done;
                std::fill_n(out, count, 0.0f);
                if (lag == 0) runDirect(c, at, out, count);
                for (const auto& stage : stages) stage->addTo(out, c, position, count);
            }
            done += count;
            position += count;
            if (position % first != 0) continue;
            for (auto& channel : recent) std::copy_n(channel.begin() + smallest, smallest, channel.begin());
            for (auto& stage : stages)
                if (position % stage->size == 0) stage->advance(position);
        }
    }

private:
    // Larger partitions go to the pool.
    static constexpr int largestOnAudioThread = 512;

    struct Stage {
        Stage(const PartitionedConvolver& convolver, std::span<const std::vector<float>> responses, int partition,
              int firstTap, int partitions, bool isImmediate)
            : owner(convolver), size(partition), count(partitions), immediate(isImmediate), fft(partition * 2) {
            const auto block = static_cast<size_t>(size) * 2;
            time.assign(block, 0.0f);
            sum.assign(block, 0.0f);
            kernels.resize(responses.size());
            const float scale = 1.0f / static_cast<float>(block);
            for (size_t r = 0; r < responses.size(); ++r) {
                kernels[r].assign(static_cast<size_t>(count) * block, 0.0f);
                const int length = static_cast<int>(responses[r].size());
                for (int p = 0; p < count; ++p) {
                    const int from = firstTap + p * size;
                    std::fill(time.begin(), time.end(), 0.0f);
                    for (int i = 0; i < std::min(size, length - from); ++i)
                        time[static_cast<size_t>(i)] = responses[r][static_cast<size_t>(from + i)] * scale;
                    fft.forward(time.data(), kernels[r].data() + static_cast<size_t>(p) * block);
                }
            }
            for (size_t c = 0; c < 2; ++c) {
                history[c].assign(static_cast<size_t>(count) * block, 0.0f);
                for (auto& result : results) result[c].assign(static_cast<size_t>(size), 0.0f);
            }
            if (!immediate && size > largestOnAudioThread) job = std::make_unique<RealtimeJob>([this] { compute(); });
        }

        void reset() {
            if (job) job->finish();
            newest = filled = 0;
            for (auto& result : results)
                for (auto& channel : result) std::fill(channel.begin(), channel.end(), 0.0f);
        }

        void addTo(float* out, size_t channel, int64_t at, int frames) const {
            const float* from = results[playing][channel].data() + at % size;
            for (int i = 0; i < frames; ++i) out[i] += from[i];
        }

        // Called whenever `size` more samples have come in.
        void advance(int64_t now) {
            if (job) job->finish();
            end = now;
            if (immediate) {
                compute();
                playing = 1 - playing;
                return;
            }
            playing = 1 - playing;  // What was computed since the last call is due now.
            if (job) job->start();
            else compute();
        }

        // Fills the result that is not playing from the input before `end`. The pool may still be at it
        // while the next `size` samples come in, which go to another part of the ring.
        void compute() {
            const auto block = static_cast<size_t>(size) * 2;
            newest = newest + 1 >= count ? 0 : newest + 1;
            const bool isFirst = filled == 0;
            filled = std::min(filled + 1, count);
            for (size_t c = 0; c < 2; ++c) {
                const float* incoming = owner.ring[c].data();
                if (isFirst) std::fill_n(time.begin(), size, 0.0f);
                else std::copy_n(incoming + ((end - 2 * size) & owner.mask), size, time.begin());
                std::copy_n(incoming + ((end - size) & owner.mask), size, time.begin() + size);
                fft.forward(time.data(), history[c].data() + static_cast<size_t>(newest) * block);

                std::fill(sum.begin(), sum.end(), 0.0f);
                const float* kernel = kernels[std::min(c, kernels.size() - 1)].data();
                for (int p = 0; p < filled; ++p) {
                    const int slot = newest >= p ? newest - p : newest - p + count;
                    fft.multiplyAdd(history[c].data() + static_cast<size_t>(slot) * block,
                                    kernel + static_cast<size_t>(p) * block, sum.data());
                }
                fft.inverse(sum.data(), time.data());
                std::copy_n(time.begin() + size, size, results[1 - playing][c].begin());
            }
        }

        const PartitionedConvolver& owner;
        const int size, count;
        const bool immediate;
        RealFft fft;
        AlignedBuffer time, sum;
        std::vector<AlignedBuffer> kernels;    // For each response, the spectra of its partitions.
        std::array<AlignedBuffer, 2> history;  // Spectra of the last `count` blocks of input, as a ring.
        int newest = 0;
        int filled = 0;  // Blocks in the history since the last reset.
        std::array<std::array<AlignedBuffer, 2>, 2> results;
        size_t playing = 0;
        int64_t end = 0;
        std::unique_ptr<RealtimeJob> job;  // Last, so that it ends before what it uses.
    };

    void runDirect(size_t channel, int at, float* out, int count) const {
        const float* in = recent[channel].data() + smallest + at;
        for (int t = 0; t < smallest; ++t) {
            const float tap = direct[channel][static_cast<size_t>(t)];
            const float* from = in - t;
            for (int i = 0; i < count; ++i) out[i] += tap * from[i];
        }
    }

    int lag;
    int first = smallest;
    int64_t position = 0;  // Samples since the last reset.
    int64_t mask = 0;
    std::array<std::vector<float>, 2> ring;  // The latest input, four of the largest partitions long.
    std::array<std::array<float, smallest>, 2> direct{};
    std::array<std::array<float, 2 * smallest>, 2> recent{};  // The last 64 samples, then the ones coming in.
    std::vector<std::unique_ptr<Stage>> stages;
};

}  // namespace react2ap
