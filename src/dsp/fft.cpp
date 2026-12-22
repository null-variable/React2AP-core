#include "dsp/fft.h"

#include <new>

#include "pffft/pffft.h"

namespace react2ap {

void RealFft::Destroy::operator()(PFFFT_Setup* pointer) const { pffft_destroy_setup(pointer); }

RealFft::RealFft(int size)
    : length(size), setup(pffft_new_setup(size, PFFFT_REAL)), work(static_cast<size_t>(size)) {
    if (!setup) throw std::bad_alloc();
}

void RealFft::forward(const float* time, float* packed) {
    pffft_transform(setup.get(), time, packed, work.data(), PFFFT_FORWARD);
}

void RealFft::inverse(const float* packed, float* time) {
    pffft_transform(setup.get(), packed, time, work.data(), PFFFT_BACKWARD);
}

void RealFft::multiplyAdd(const float* packedA, const float* packedB, float* packedSum) const {
    pffft_zconvolve_accumulate(setup.get(), packedA, packedB, packedSum, 1);
}

void RealFft::forwardOrdered(const float* time, float* bins) {
    pffft_transform_ordered(setup.get(), time, bins, work.data(), PFFFT_FORWARD);
}

void RealFft::inverseOrdered(const float* bins, float* time) {
    pffft_transform_ordered(setup.get(), bins, time, work.data(), PFFFT_BACKWARD);
}

}  // namespace react2ap
