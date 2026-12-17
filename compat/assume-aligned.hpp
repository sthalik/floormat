#pragma once
#include "assert.hpp"
#include "defs.hpp"
#if defined _MSC_VER && !defined __clang__
#include <intrin0.h>
#elif !defined __GNUC__ && !defined __clang__
#include <memory>
#endif

namespace floormat {

template<usize N, typename T>
[[fm_always_inline]] constexpr T* assume_aligned(T* ptr)
{
    if consteval
    {
        return ptr;
    }
    else
    {
        fm_debug3_assert((uptr)ptr % N == 0);
#if defined __GNUC__ || defined __clang__ || defined _MSC_VER
        return static_cast<T*>(__builtin_assume_aligned(ptr, N));
#else
        return std::assume_aligned<N>(ptr);
#endif
    }
}

} // namespace floormat
