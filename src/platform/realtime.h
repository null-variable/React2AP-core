// Marks functions of the audio thread, which must not allocate, lock, wait or throw. RealtimeSanitizer (the
// preset `rtsan`) stops the program when one of them, or anything it calls, allocates, locks or waits.
#pragma once

#if defined(__has_cpp_attribute)
#if __has_cpp_attribute(clang::nonblocking)
#define REACT2AP_REALTIME noexcept [[clang::nonblocking]]
#endif
#endif
#ifndef REACT2AP_REALTIME
#define REACT2AP_REALTIME noexcept
#endif
