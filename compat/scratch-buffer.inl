#pragma once
#include "scratch-buffer.hpp"
#include "assert.hpp"
#include "construct-at.hpp"
#include "move.hpp"
#include <cstring>
#include <cr/ArrayView.h>
#include <cr/StringView.h>

namespace floormat {

template<typename T>
usize ScratchBuffer<T>::size_in_bytes(usize n) noexcept
{
    return (n + is_null_terminated) * sizeof(T);
}

template<typename T>
void ScratchBuffer<T>::set_size(u32 n) noexcept
{
    _buffer->annotate_contiguous_container(size_in_bytes(_size), size_in_bytes(n));
    _size = n;
    if constexpr (is_null_terminated)
        _data[n] = T{};
}

template<typename T>
void ScratchBuffer<T>::truncate(u32 n) noexcept
{
    if (n < _size)
    {
        if constexpr (!std::is_trivially_destructible_v<T>)
            for (u32 i = n; i < _size; i++)
                destroy_at(_data + i);
        set_size(n);
    }
}

template<typename T>
template<typename U>
T& ScratchBuffer<T>::unchecked_push_back(U&& value)
{
    fm_debug3_assert(_size < _capacity);
    set_size(_size + 1);
    return *construct_at(_data + _size - 1, forward<U>(value));
}

template<typename T>
ScratchBuffer<T>::~ScratchBuffer() noexcept
{
    if (_buffer)
    {
        clear();
        _buffer->return_to_pool();
    }
}

template<typename T>
ScratchBuffer<T>::ScratchBuffer(ScratchBuffer&& other) noexcept
{
    swap(other);
}

template<typename T>
ScratchBuffer<T>& ScratchBuffer<T>::operator=(ScratchBuffer&& other) noexcept
{
    swap(other);
    other.clear();
    return *this;
}

template<typename T>
void ScratchBuffer<T>::swap(ScratchBuffer& other) noexcept
{
    floormat::swap(_data, other._data);
    floormat::swap(_size, other._size);
    floormat::swap(_capacity, other._capacity);
    floormat::swap(_buffer, other._buffer);
}

template<typename T>
T& ScratchBuffer<T>::push_back(const T& value)
{
    if (_size == _capacity) [[unlikely]]
        return push_back(T(value));
    else
        return unchecked_push_back(value);
}

template<typename T>
T& ScratchBuffer<T>::push_back(T&& value)
{
    if (_size == _capacity) [[unlikely]]
    {
        // value may be in the memory that reserve() frees.
        T tmp = move(value);
        reserve(_size + 1);
        return unchecked_push_back(move(tmp));
    }
    else
        return unchecked_push_back(move(value));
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

template<typename T>
void ScratchBuffer<T>::pop_back() noexcept
{
    fm_debug_assert(!empty());
    truncate(_size - 1);
}

template<typename T>
void ScratchBuffer<T>::clear() noexcept
{
    truncate(0);
}

template<typename T>
void ScratchBuffer<T>::reserve(u32 n)
{
    static_assert(alignof(T) <= detail::ScratchBuffer::memory_alignment);

    if (n > _capacity)
    {
        const usize twice_capacity = (usize)_capacity * 2;
        const usize bytes = size_in_bytes(n > twice_capacity ? n : twice_capacity);

        if (!_buffer)
        {
            _buffer = detail::ScratchBuffer::Buffer::take_from_pool(bytes);
            _data = static_cast<T*>(_buffer->data);
        }
        else
        {
            _buffer->allocate_memory(bytes);
            T* const new_data = static_cast<T*>(_buffer->data);
            if constexpr (std::is_trivially_copyable_v<T>)
                std::memcpy(new_data, _data, (usize)_size * sizeof(T));
            else
                for (u32 i = 0; i < _size; i++)
                {
                    construct_at(new_data + i, move(_data[i]));
                    destroy_at(_data + i);
                }
            _buffer->free_memory(_data);
            _data = new_data;
        }

        _capacity = (u32)(_buffer->capacity / sizeof(T) - is_null_terminated);
        _buffer->annotate_contiguous_container(_buffer->capacity, size_in_bytes(_size));
        if constexpr (is_null_terminated)
            _data[_size] = T{};
    }
}

template<typename T>
void ScratchBuffer<T>::resize(u32 n)
{
    if (n > _size)
    {
        const u32 old_size = _size;
        reserve(n);
        set_size(n);
        for (u32 i = old_size; i < n; i++)
            construct_at(_data + i);
    }
    else
        truncate(n);
}

template<typename T>
void ScratchBuffer<T>::resize(NoInitT, u32 n)
{
    if (n > _size)
    {
        reserve(n);
        set_size(n);
    }
    else
        truncate(n);
}

template<typename T> T* ScratchBuffer<T>::data() noexcept { return _data; }
template<typename T> const T* ScratchBuffer<T>::data() const noexcept { return _data; }
template<typename T> u32 ScratchBuffer<T>::size() const noexcept { return _size; }
template<typename T> u32 ScratchBuffer<T>::capacity() const noexcept { return _capacity; }
template<typename T> bool ScratchBuffer<T>::empty() const noexcept { return _size == 0; }

template<typename T>
T& ScratchBuffer<T>::operator[](u32 i) noexcept
{
    fm_debug_assert(i < _size);
    return _data[i];
}

template<typename T>
const T& ScratchBuffer<T>::operator[](u32 i) const noexcept
{
    fm_debug_assert(i < _size);
    return _data[i];
}

template<typename T>
T& ScratchBuffer<T>::back() noexcept
{
    fm_debug_assert(!empty());
    return _data[_size - 1];
}

template<typename T>
const T& ScratchBuffer<T>::back() const noexcept
{
    fm_debug_assert(!empty());
    return _data[_size - 1];
}

template<typename T> T* ScratchBuffer<T>::begin() noexcept { return _data; }
template<typename T> const T* ScratchBuffer<T>::begin() const noexcept { return _data; }
template<typename T> T* ScratchBuffer<T>::end() noexcept { return _data + _size; }
template<typename T> const T* ScratchBuffer<T>::end() const noexcept { return _data + _size; }

template<typename T>
ScratchBuffer<T>::operator ArrayView<T>() noexcept requires (!std::same_as<T, char>)
{
    return {_data, _size};
}

template<typename T>
ScratchBuffer<T>::operator ArrayView<const T>() const noexcept requires (!std::same_as<T, char>)
{
    return {_data, _size};
}

template<typename T>
ScratchBuffer<T>::operator StringView() const noexcept requires std::same_as<T, char>
{
    return {_data, _size, StringViewFlag::NullTerminated};
}

} // namespace floormat
