#pragma once
#include "component-storage.hpp"
#include <cstring>
#include <memory>
#include <cr/GrowableArray.h>

namespace floormat::detail::component_storage {

// Its deleter is ArrayNewAllocator's, so Corrade's other array functions work on the array without naming it.
template<typename T>
struct bitwise_move_allocator : ArrayNewAllocator<T>
{
    static void reallocate(T*& array, usize size, usize new_capacity)
    {
        T* const new_array = ArrayNewAllocator<T>::allocate(new_capacity);
        std::memcpy((void*)new_array, (const void*)array, size * sizeof(T));
        ArrayNewAllocator<T>::deallocate(array);
        array = new_array;
    }
};

template<typename T>
void move_bytes(T* to, T* from) noexcept
{
    std::memcpy((void*)to, (const void*)from, sizeof(T));
    std::memset((void*)from, 0, sizeof(T));
}

} // namespace floormat::detail::component_storage

namespace floormat {

template<typename T>
u32 array_storage<T>::capacity() noexcept
{
    return (u32)arrayCapacity(_array);
}

template<typename T>
void array_storage<T>::reserve(u32 capacity)
{
    if constexpr (is_bitwise_movable<T> && !std::is_trivially_copyable_v<T>)
        arrayReserve<detail::component_storage::bitwise_move_allocator>(_array, capacity);
    else
        arrayReserve(_array, capacity);
}

template<typename T>
void array_storage<T>::append()
{
    arrayAppend(_array, ValueInit, 1);
}

template<typename T>
void array_storage<T>::remove_unordered(u32 i)
{
    if constexpr (is_bitwise_movable<T>)
    {
        const u32 last = (u32)_array.size() - 1;
        if (i != last)
        {
            std::destroy_at(&_array[i]);
            detail::component_storage::move_bytes(&_array[i], &_array[last]);
        }
        arrayRemoveSuffix(_array);
    }
    else
        arrayRemoveUnordered(_array, i);
}

template<typename T>
void array_storage<T>::move_value_to(array_storage& dst, u32 i)
{
    if constexpr (is_bitwise_movable<T>)
        detail::component_storage::move_bytes(arrayAppend(dst._array, NoInit, 1).data(), &_array[i]);
    else
        arrayAppend(dst._array, InPlaceInit, move(_array[i]));
    remove_unordered(i);
}

template<typename T>
void array_storage<T>::clear()
{
    arrayClear(_array);
}

} // namespace floormat
