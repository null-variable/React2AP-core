// Linear-phase FIR filters that follow their settings. A background thread designs new kernels.
#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdlib>
#include <numbers>
#include <span>
#include <vector>

#include "dsp/fir_convolver.h"
#include "engine/block.h"
#include "platform/background.h"

namespace react2ap {

// Turns a magnitude response into a kernel centred on half its length. Allocates only when created.
class LinearPhaseLoader {
public:
    explicit LinearPhaseLoader(const FirLayout& firLayout)
        : layout(firLayout),
          transform(static_cast<int>(std::bit_ceil(static_cast<unsigned>(layout.length))) * 2),
          partitionFft(layout.partition * 2),
          bins(static_cast<size_t>(transform.size())),
          time(bins.size()),
          taps(static_cast<size_t>(layout.length)),
          scratch(static_cast<size_t>(partitionFft.size())) {}

    // Responses have this many values, evenly spaced from 0 Hz to Nyquist.
    size_t responseSize() const { return bins.size() / 2 + 1; }

    void load(std::span<const double> response, size_t filter, FirKernels& out) {
        const double scale = 1.0 / transform.size();
        std::fill(bins.begin(), bins.end(), 0.0f);
        bins[0] = static_cast<float>(response.front() * scale);
        bins[1] = static_cast<float>(response.back() * scale);
        for (size_t i = 1; i + 1 < response.size(); ++i) bins[2 * i] = static_cast<float>(response[i] * scale);
        transform.inverseOrdered(bins.data(), time.data());

        const int middle = layout.length / 2;
        for (int i = 0; i < layout.length; ++i) {
            const double window = 0.5 - 0.5 * std::cos(2 * std::numbers::pi * i / layout.length);
            taps[static_cast<size_t>(i)] =
                static_cast<float>(window * static_cast<double>(time[static_cast<size_t>(std::abs(i - middle))]));
        }
        out.load(filter, taps.data(), layout, partitionFft, scratch);
    }

private:
    FirLayout layout;
    RealFft transform;
    RealFft partitionFft;
    AlignedBuffer bins, time, taps, scratch;
};

// `Designer` is made from a FirLayout and a sample rate. Its design(const Wanted&, std::span<FirKernels>)
// fills one FirKernels for each convolver, without allocating.
template <typename Designer, typename Wanted>
class AdaptiveFir {
public:
    // `length` is even. `filters` is how many filters each convolver may use.
    AdaptiveFir(int length, int channels, double sampleRate, int convolverCount, int filters, const Wanted& first)
        : layout(length),
          designer(layout, sampleRate),
          interval(static_cast<int>(std::ceil(sampleRate / 30))),
          requested(first),
          task([this] { designer.design(requested, kernels[spare]); }) {
        for (auto& set : kernels) {
            set.resize(static_cast<size_t>(convolverCount));
            for (auto& k : set) k.allocate(layout, filters);
        }
        designer.design(first, kernels[current]);
        for (const auto& k : kernels[current]) convolvers.emplace_back(layout, channels, sampleRate, k);
    }

    int latency() const { return layout.length / 2; }

    // Keeps the current kernels, because new ones cannot be designed on the audio thread.
    void reset() {
        for (auto& convolver : convolvers) convolver.reset();
    }

    // Call at every grid point. New kernels take over a fixed time after the change that asked for
    // them, not when they happen to be ready, so that every render sounds the same.
    void update(const Wanted& wanted, bool offline) {
        if (building) {
            elapsed += controlInterval;
            if (elapsed < interval || convolvers.front().isFading()) return;
            if (!task.done()) {
                if (!offline) return;
                task.wait();
            }
            for (size_t i = 0; i < convolvers.size(); ++i) convolvers[i].fadeTo(kernels[spare][i]);
            const size_t unused = previous;
            previous = current;
            current = spare;
            spare = unused;
            building = false;
        }
        if (wanted == requested) return;
        requested = wanted;
        building = true;
        elapsed = 0;
        task.start();
    }

    void process(size_t convolver, const std::array<const float*, 2>& input, const std::array<float*, 2>& output,
                 int frames) {
        convolvers[convolver].process(input, output, frames);
    }

private:
    FirLayout layout;
    Designer designer;  // Belongs to the background thread while `building`.
    std::array<std::vector<FirKernels>, 3> kernels;
    size_t current = 0, previous = 1, spare = 2;
    std::vector<FirConvolver> convolvers;
    int interval;
    int elapsed = 0;
    bool building = false;
    Wanted requested;
    BackgroundTask task;  // Last, so that it ends before what it uses.
};

}  // namespace react2ap
