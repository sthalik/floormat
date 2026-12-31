#pragma once
#include "scratch-buffer.h"
#include "assert.hpp"
#include "construct-at.hpp"
#include "move.hpp"
#include <cstring>

namespace floormat {

template<typename T>
template<typename U>
T& ScratchBuffer<T>::unchecked_push_back(U&& value)
{
    fm_debug3_assert(_size < _capacity);
    set_size(_size + 1);
    return *construct_at(_data + _size - 1, forward<U>(value));
}

template<typename T>
template<typename R> requires sized_range<R>
void ScratchBuffer<T>::append_range(R&& r)
{
    const usize count = floormat::size(r);
    fm_assert(count <= ~u32{0} - _size);

    if (count > 0)
    {
        auto it = floormat::begin(r);
        using I = decltype(it);

        if constexpr (std::is_pointer_v<I>)
            fm_debug_assert((const void*)(it + count) <= _data || (const void*)it >= _data + _capacity);

        const u32 old_size = _size;
        reserve(old_size + (u32)count);

        if constexpr (std::is_trivially_copyable_v<T> && (std::same_as<I, T*> || std::same_as<I, const T*>))
        {
            set_size(old_size + (u32)count);
            std::memcpy(_data + old_size, it, count * sizeof(T));
        }
        else
            for (usize i = 0; i < count; i++, ++it)
                unchecked_push_back(*it);
    }
}

} // namespace floormat
