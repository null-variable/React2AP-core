// Sample storage aligned to a cache line, which also satisfies every SIMD width.
#pragma once

#include <cstddef>
#include <new>
#include <vector>

namespace react2ap {

template <typename T>
struct AlignedAllocator {
    using value_type = T;
    static constexpr std::align_val_t alignment{64};

    AlignedAllocator() = default;
    template <typename U>
    AlignedAllocator(const AlignedAllocator<U>&) {}

    T* allocate(size_t count) { return static_cast<T*>(::operator new(count * sizeof(T), alignment)); }
    void deallocate(T* pointer, size_t) { ::operator delete(pointer, alignment); }

    template <typename U>
    bool operator==(const AlignedAllocator<U>&) const { return true; }
};

using AlignedBuffer = std::vector<float, AlignedAllocator<float>>;

}  // namespace react2ap
