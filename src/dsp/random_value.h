// Random numbers without a state, so that every activation gives the same ones.
#pragma once

#include <cstdint>

namespace react2ap {

// From -1 to 1. Neighbouring numbers give unrelated values. This is SplitMix64.
inline double randomValue(uint64_t number) {
    uint64_t bits = (number + 1) * 0x9e3779b97f4a7c15u;
    bits = (bits ^ (bits >> 30)) * 0xbf58476d1ce4e5b9u;
    bits = (bits ^ (bits >> 27)) * 0x94d049bb133111ebu;
    bits ^= bits >> 31;
    return static_cast<double>(bits >> 11) * 0x1p-52 - 1;
}

}  // namespace react2ap
