// Real FFT. Every buffer must be aligned like AlignedBuffer and hold `size` floats.
#pragma once

#include <memory>

#include "dsp/aligned_buffer.h"

struct PFFFT_Setup;

namespace react2ap {

// Has its own scratch memory, so each thread needs its own object. Their packed spectra are
// interchangeable when the size is the same.
class RealFft {
public:
    explicit RealFft(int size);  // A power of two, at least 32.

    int size() const { return length; }

    // Packed spectra have a private order and are only good for multiplyAdd and inverse.
    void forward(const float* time, float* packed);
    // Not normalised: a round trip multiplies by `size`.
    void inverse(const float* packed, float* time);
    void multiplyAdd(const float* packedA, const float* packedB, float* packedSum) const;

    // With bins in order: 0 Hz, Nyquist, then real and imaginary parts. Not normalised either.
    void forwardOrdered(const float* time, float* bins);
    void inverseOrdered(const float* bins, float* time);

private:
    struct Destroy {
        void operator()(PFFFT_Setup* setup) const;
    };

    int length;
    std::unique_ptr<PFFFT_Setup, Destroy> setup;
    AlignedBuffer work;
};

}  // namespace react2ap
