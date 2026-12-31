#pragma once
#include "heap-array.hpp"
#include "assert.hpp"
#include "is-complete.hpp"

namespace floormat {

template<typename T>
constexpr HeapArray<T>::HeapArray(element_type* pointer) noexcept requires detail::heap_array::is_bounded_array<T>:
    _pointer{pointer}
{}

template<typename T>
constexpr HeapArray<T>::HeapArray(element_type* pointer, usize size) noexcept
    requires (!detail::heap_array::is_bounded_array<T>):
    _pointer{pointer}, _size{size}
{}

template<typename T>
constexpr HeapArray<T>::HeapArray(HeapArray&& other) noexcept: _pointer{other._pointer}, _size{other._size}
{
    other._pointer = nullptr;
    other._size = {};
}

template<typename T>
constexpr HeapArray<T>::operator bool() const noexcept
{
    return _pointer != nullptr;
}

template<typename T>
constexpr bool HeapArray<T>::operator==(std::nullptr_t) const noexcept
{
    return _pointer == nullptr;
}

template<typename T>
[[fm_always_inline]] constexpr auto HeapArray<T>::get() noexcept -> element_type*
{
    return _pointer;
}

template<typename T>
[[fm_always_inline]] constexpr auto HeapArray<T>::get() const noexcept -> const element_type*
{
    return _pointer;
}

template<typename T>
[[fm_always_inline]] constexpr usize HeapArray<T>::size() const noexcept
{
    return _size;
}

template<typename T>
[[fm_always_inline]] constexpr auto HeapArray<T>::begin() noexcept -> element_type*
{
    return _pointer;
}

template<typename T>
[[fm_always_inline]] constexpr auto HeapArray<T>::begin() const noexcept -> const element_type*
{
    return _pointer;
}

template<typename T>
[[fm_always_inline]] constexpr auto HeapArray<T>::end() noexcept -> element_type*
{
    return _pointer + size();
}

template<typename T>
[[fm_always_inline]] constexpr auto HeapArray<T>::end() const noexcept -> const element_type*
{
    return _pointer + size();
}

template<typename T>
[[fm_always_inline]] constexpr auto HeapArray<T>::operator[](usize i) noexcept -> element_type&
{
    fm_debug3_assert(i < size());
    return _pointer[i];
}

template<typename T>
[[fm_always_inline]] constexpr auto HeapArray<T>::operator[](usize i) const noexcept -> const element_type&
{
    fm_debug3_assert(i < size());
    return _pointer[i];
}

template<typename T>
[[fm_always_inline]] constexpr HeapArray<T>::operator ArrayView<std::remove_extent_t<T>>() noexcept
{
    return {_pointer, size()};
}

template<typename T>
[[fm_always_inline]] constexpr HeapArray<T>::operator ArrayView<const std::remove_extent_t<T>>() const noexcept
{
    return {_pointer, size()};
}

template<typename T>
template<typename U>
requires std::is_same_v<U, const void>
[[fm_always_inline]] constexpr HeapArray<T>::operator ArrayView<U>() const noexcept
{
    return {_pointer, size()};
}

template<typename T>
constexpr auto HeapArray<T>::release() noexcept -> element_type*
{
    element_type* pointer = _pointer;
    _pointer = nullptr;
    _size = {};
    return pointer;
}

template<typename T>
constexpr HeapArray<T>::HeapArray(ValueInitT, usize size) requires (!detail::heap_array::is_bounded_array<T>):
    _pointer{new element_type[size]()}, _size{size}
{}

template<typename T>
constexpr HeapArray<T>::HeapArray(DefaultInitT, usize size) requires (!detail::heap_array::is_bounded_array<T>):
    _pointer{new element_type[size]}, _size{size}
{}

template<typename T>
constexpr HeapArray<T>::HeapArray(ValueInitT) requires detail::heap_array::is_bounded_array<T>:
    _pointer{new element_type[std::extent_v<T>]()}
{}

template<typename T>
constexpr HeapArray<T>::HeapArray(DefaultInitT) requires detail::heap_array::is_bounded_array<T>:
    _pointer{new element_type[std::extent_v<T>]}
{}

template<typename T>
constexpr auto HeapArray<T>::operator=(HeapArray&& other) noexcept -> HeapArray&
{
    static_assert(IsComplete<element_type>::value, "attempting to delete a pointer to an incomplete type");
    const auto size = other._size;
    element_type* const pointer = other.release();
    element_type* const old_pointer = _pointer;
    _pointer = pointer;
    _size = size;
    delete[] old_pointer;
    return *this;
}

template<typename T>
constexpr HeapArray<T>::~HeapArray() noexcept
{
    static_assert(IsComplete<element_type>::value, "attempting to delete a pointer to an incomplete type");
    delete[] _pointer;
}

template<typename T>
constexpr void HeapArray<T>::reset(element_type* pointer) noexcept requires detail::heap_array::is_bounded_array<T>
{
    *this = HeapArray{pointer};
}

template<typename T>
constexpr void HeapArray<T>::reset(element_type* pointer, usize size) noexcept
    requires (!detail::heap_array::is_bounded_array<T>)
{
    *this = HeapArray{pointer, size};
}

} // namespace floormat
