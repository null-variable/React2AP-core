// Long FIR filters by uniformly partitioned FFT convolution. The first partition runs directly on
// the samples, so the convolution itself adds no latency.
#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <utility>

#include "dsp/crossfade.h"
#include "dsp/fft.h"

namespace react2ap {

struct FirLayout {
    int length;
    int partition;  // Also the number of taps that run directly.
    int count;      // Partitions after the direct one.

    explicit FirLayout(int taps)
        : length(taps),
          partition(static_cast<int>(std::bit_ceil(static_cast<unsigned>(std::clamp(taps / 64, 128, 512))))),
          count(std::max(0, (taps - 1) / partition)) {}
};

// Up to four filters between two inputs and two outputs.
struct FirKernels {
    static constexpr int none = -1;

    std::array<std::array<int, 2>, 2> route{{{none, none}, {none, none}}};  // [output][input]
    std::array<AlignedBuffer, 4> heads;
    std::array<AlignedBuffer, 4> spectra;

    void allocate(const FirLayout& layout, int filters) {
        for (size_t i = 0; i < static_cast<size_t>(filters); ++i) {
            heads[i].assign(static_cast<size_t>(layout.partition), 0.0f);
            spectra[i].assign(static_cast<size_t>(layout.count * layout.partition * 2), 0.0f);
        }
    }

    // `fft` has the size of two partitions, and `scratch` room for as many floats.
    void load(size_t filter, const float* taps, const FirLayout& layout, RealFft& fft, AlignedBuffer& scratch) {
        std::copy_n(taps, std::min(layout.partition, layout.length), heads[filter].begin());
        const float scale = 1.0f / static_cast<float>(fft.size());
        for (int p = 0; p < layout.count; ++p) {
            const int first = (p + 1) * layout.partition;
            const int size = std::min(layout.partition, layout.length - first);
            std::fill(scratch.begin(), scratch.end(), 0.0f);
            for (int i = 0; i < size; ++i) scratch[static_cast<size_t>(i)] = taps[first + i] * scale;
            fft.forward(scratch.data(), spectra[filter].data() + p * fft.size());
        }
    }
};

class FirConvolver {
public:
    FirConvolver(const FirLayout& firLayout, int channelCount, double sampleRate, const FirKernels& kernels)
        : layout(firLayout), channels(static_cast<size_t>(channelCount)), fft(layout.partition * 2) {
        const auto block = static_cast<size_t>(layout.partition);
        for (size_t c = 0; c < channels; ++c) {
            recent[c].assign(block * 2, 0.0f);
            history[c].assign(static_cast<size_t>(layout.count) * block * 2, 0.0f);
            for (auto* voice : {&current, &previous}) voice->rest[c].assign(block, 0.0f);
            wet[c].assign(block, 0.0f);
        }
        old.assign(block, 0.0f);
        sum.assign(block * 2, 0.0f);
        time.assign(block * 2, 0.0f);
        current.kernels = &kernels;
        fade.prepare(sampleRate, 20);
    }

    void reset() {
        position = newest = 0;
        for (size_t c = 0; c < channels; ++c) {
            std::fill(recent[c].begin(), recent[c].end(), 0.0f);
            std::fill(history[c].begin(), history[c].end(), 0.0f);
            std::fill(current.rest[c].begin(), current.rest[c].end(), 0.0f);
        }
        fade.snap(0);
    }

    bool isFading() const { return fade.active(); }

    // Fades to other kernels over 20 ms. Only while not fading. Both must stay valid until the end.
    void fadeTo(const FirKernels& kernels) {
        std::swap(previous, current);
        current.kernels = &kernels;
        convolveRest(current);
        fade.request(1 - fade.target());
    }

    // Input and output may be the same memory.
    void process(const std::array<const float*, 2>& input, const std::array<float*, 2>& output, int frames) {
        for (int done = 0; done < frames;) {
            const int count = std::min(frames - done, layout.partition - position);
            for (size_t c = 0; c < channels; ++c)
                std::copy_n(input[c] + done, count, recent[c].begin() + layout.partition + position);
            for (size_t c = 0; c < channels; ++c) {
                convolve(current, c, wet[c].data(), count);
                if (fade.active()) {
                    convolve(previous, c, old.data(), count);
                    for (int i = 0; i < count; ++i) {
                        const auto at = static_cast<size_t>(i);
                        wet[c][at] = old[at] + (wet[c][at] - old[at]) * fade.progress(i);
                    }
                }
                std::copy_n(wet[c].begin(), count, output[c] + done);
            }
            fade.advance(count);
            done += count;
            position += count;
            if (position == layout.partition) finishPartition();
        }
    }

private:
    struct Voice {
        const FirKernels* kernels = nullptr;
        std::array<AlignedBuffer, 2> rest;  // What all but the direct taps add to this partition.
    };

    void convolve(const Voice& voice, size_t outputChannel, float* out, int count) const {
        std::copy_n(voice.rest[outputChannel].begin() + position, count, out);
        for (size_t c = 0; c < channels; ++c) {
            const int filter = voice.kernels->route[outputChannel][c];
            if (filter == FirKernels::none) continue;
            const float* taps = voice.kernels->heads[static_cast<size_t>(filter)].data();
            const float* in = recent[c].data() + layout.partition + position;
            for (int t = 0; t < layout.partition; ++t) {
                const float tap = taps[t];
                const float* from = in - t;
                for (int i = 0; i < count; ++i) out[i] += tap * from[i];
            }
        }
    }

    void finishPartition() {
        position = 0;
        if (layout.count > 0) {
            newest = (newest + 1) % layout.count;
            for (size_t c = 0; c < channels; ++c)
                fft.forward(recent[c].data(), history[c].data() + newest * fft.size());
        }
        for (size_t c = 0; c < channels; ++c)
            std::copy_n(recent[c].begin() + layout.partition, layout.partition, recent[c].begin());
        convolveRest(current);
        if (fade.active()) convolveRest(previous);
    }

    void convolveRest(Voice& voice) {
        for (size_t out = 0; out < channels; ++out) {
            std::fill(sum.begin(), sum.end(), 0.0f);
            for (size_t in = 0; in < channels; ++in) {
                const int filter = voice.kernels->route[out][in];
                if (filter == FirKernels::none) continue;
                const float* spectra = voice.kernels->spectra[static_cast<size_t>(filter)].data();
                for (int p = 0; p < layout.count; ++p) {
                    const int slot = newest >= p ? newest - p : newest - p + layout.count;
                    fft.multiplyAdd(history[in].data() + slot * fft.size(), spectra + p * fft.size(), sum.data());
                }
            }
            fft.inverse(sum.data(), time.data());
            std::copy_n(time.begin() + layout.partition, layout.partition, voice.rest[out].begin());
        }
    }

    FirLayout layout;
    size_t channels;
    RealFft fft;
    std::array<AlignedBuffer, 2> recent;   // The last partition of input, then the one coming in.
    std::array<AlignedBuffer, 2> history;  // Spectra of the last `count` partitions, as a ring.
    std::array<AlignedBuffer, 2> wet;
    AlignedBuffer old, sum, time;
    int position = 0;
    int newest = 0;
    Voice current, previous;
    Crossfade fade;
};

}  // namespace react2ap
