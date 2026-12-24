#pragma once
#include "compat/prelude.hpp"
#include "compat/heap-array.inl"
#include <cr/ArrayView.h>
#include <algorithm>
#include <utility>

// Corrade's growable Array doesn't work in constant expressions.
template<typename T> class growable_array
{
    floormat::HeapArray<T[]> _items;
    std::size_t _size = 0;

public:
    constexpr growable_array() = default;
    constexpr growable_array(const growable_array& other): _items{floormat::DefaultInit, other._size}, _size{other._size}
    {
        std::copy_n(other.data(), _size, data());
    }
    constexpr growable_array(growable_array&& other) noexcept: _items{std::move(other._items)}, _size{std::exchange(other._size, 0)} {}
    constexpr growable_array& operator=(growable_array other) noexcept
    {
        _items = std::move(other._items);
        _size = std::exchange(other._size, 0);
        return *this;
    }
    constexpr ~growable_array() = default;

    constexpr T* data() { return _items.get(); }
    constexpr const T* data() const { return _items.get(); }
    constexpr std::size_t size() const { return _size; }
    constexpr T* begin() { return data(); }
    constexpr T* end() { return data() + _size; }
    constexpr const T* begin() const { return data(); }
    constexpr const T* end() const { return data() + _size; }
    constexpr T& operator[](std::size_t i) { return data()[i]; }
    constexpr const T& operator[](std::size_t i) const { return data()[i]; }
    constexpr operator floormat::ArrayView<const T>() const { return {data(), _size}; }

    constexpr T& add(T x)
    {
        if (_size == _items.size())
        {
            floormat::HeapArray<T[]> new_items{floormat::DefaultInit, std::max(_size * 2, std::size_t{8})};
            std::copy_n(data(), _size, new_items.get());
            _items = std::move(new_items);
        }
        data()[_size] = x;
        return data()[_size++];
    }
    constexpr void resize(std::size_t size, const T& new_value)
    {
        while (_size < size)
            add(new_value);
        _size = size;
    }
};
