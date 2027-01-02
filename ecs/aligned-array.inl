#pragma once
#include "aligned-array.hpp"
#include <cstring>
#include <memory>
#include <new>
#include <utility>
#if fm_ASAN
#include <sanitizer/asan_interface.h>
#endif

namespace floormat::detail::aligned_array_impl {

template<typename T>
void poison([[maybe_unused]] const T* data, [[maybe_unused]] usize count) noexcept
{
#if fm_ASAN
    __asan_poison_memory_region(data, count * sizeof(T));
#endif
}

template<typename T>
void unpoison([[maybe_unused]] const T* data, [[maybe_unused]] usize count) noexcept
{
#if fm_ASAN
    __asan_unpoison_memory_region(data, count * sizeof(T));
#endif
}

// Leaves no objects at from.
template<typename T>
void move_to_unused_memory(T* to, T* from, u32 count) noexcept
{
    if constexpr (is_trivially_relocatable<T>)
    {
        if (count)
            std::memcpy((void*)to, (const void*)from, count * sizeof(T));
    }
    else
    {
        std::uninitialized_move_n(from, count, to);
        std::destroy_n(from, count);
    }
}

} // namespace floormat::detail::aligned_array_impl

namespace floormat {

template<typename T>
aligned_array<T>::~aligned_array() noexcept
{
    ::operator delete(_data, std::align_val_t{alignment});
}

template<typename T>
aligned_array<T>::aligned_array(aligned_array&& other) noexcept: _data{std::exchange(other._data, nullptr)} {}

template<typename T>
aligned_array<T>& aligned_array<T>::operator=(aligned_array&& other) noexcept
{
    T* const data = std::exchange(other._data, nullptr);
    ::operator delete(_data, std::align_val_t{alignment});
    _data = data;
    return *this;
}

template<typename T>
void aligned_array<T>::reallocate(u32 size, u32 capacity)
{
    using namespace detail::aligned_array_impl;
    auto* const data = static_cast<T*>(::operator new(capacity * sizeof(T), std::align_val_t{alignment}));
    move_to_unused_memory(data, _data, size);
    poison(data + size, capacity - size);
    ::operator delete(_data, std::align_val_t{alignment});
    _data = data;
}

template<typename T>
void aligned_array<T>::append(u32 size)
{
    detail::aligned_array_impl::unpoison(_data + size, 1);
    std::construct_at(_data + size);
}

template<typename T>
void aligned_array<T>::reset_value(u32 i)
{
    std::destroy_at(_data + i);
    std::construct_at(_data + i);
}

template<typename T>
void aligned_array<T>::move_last_to(u32 size, u32 i) noexcept
{
    using namespace detail::aligned_array_impl;
    const u32 last = size - 1;
    if (i != last)
        move_to_unused_memory(_data + i, _data + last, 1);
    poison(_data + last, 1);
}

template<typename T>
void aligned_array<T>::remove_unordered(u32 size, u32 i)
{
    std::destroy_at(_data + i);
    move_last_to(size, i);
}

template<typename T>
void aligned_array<T>::move_value_to(aligned_array& dst, u32 dst_size, u32 size, u32 i)
{
    using namespace detail::aligned_array_impl;
    unpoison(dst._data + dst_size, 1);
    move_to_unused_memory(dst._data + dst_size, _data + i, 1);
    move_last_to(size, i);
}

template<typename T>
void aligned_array<T>::clear(u32 size)
{
    std::destroy_n(_data, size);
    detail::aligned_array_impl::poison(_data, size);
}

} // namespace floormat
