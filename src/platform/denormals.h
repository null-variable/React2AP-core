// Flushes denormal numbers to zero while in scope, then restores the host's setting.
#pragma once

#include <cstdint>

#if defined(__x86_64__) || defined(_M_X64)
#include <xmmintrin.h>
#elif !defined(__aarch64__)
#error "Unsupported CPU: denormal handling is only written for x86-64 and arm64"
#endif

namespace react2ap {

class FlushDenormals {
public:
#if defined(__aarch64__)
    FlushDenormals() {
        __asm__ __volatile__("mrs %0, fpcr" : "=r"(saved));
        set(saved | (uint64_t{1} << 24));  // FZ
    }
    ~FlushDenormals() { set(saved); }
#else
    FlushDenormals() : saved(_mm_getcsr()) { _mm_setcsr(saved | 0x8040u); }  // FTZ and DAZ
    ~FlushDenormals() { _mm_setcsr(saved); }
#endif

    FlushDenormals(const FlushDenormals&) = delete;
    FlushDenormals& operator=(const FlushDenormals&) = delete;

private:
#if defined(__aarch64__)
    static void set(uint64_t value) { __asm__ __volatile__("msr fpcr, %0" : : "r"(value)); }
    uint64_t saved = 0;
#else
    unsigned int saved;
#endif
};

}  // namespace react2ap
