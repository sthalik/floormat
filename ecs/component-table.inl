#pragma once
#include "component-table.hpp"
#include "compat/assert.hpp"
#include "ecs/aligned-array.inl"

namespace floormat::detail::component_table {

template<typename... Components>
component_table<Components...>::~component_table() noexcept
{
    clear();
}

template<typename... Components>
component_table<Components...>::component_table(component_table&& other) noexcept:
    _arrays{move(other._arrays)},
    _size{std::exchange(other._size, 0)},
    _capacity{std::exchange(other._capacity, 0)}
{}

template<typename... Components>
auto component_table<Components...>::operator=(component_table&& other) noexcept -> component_table&
{
    clear();
    _arrays = move(other._arrays);
    _size = std::exchange(other._size, 0);
    _capacity = std::exchange(other._capacity, 0);
    return *this;
}

template<typename... Components>
void component_table<Components...>::make_room_for_row()
{
    if (_size == _capacity)
    {
        fm_assert(_capacity < 1u << 31);
        reserve(_capacity < 16 ? 16 : _capacity + _capacity / 2);
    }
}

template<typename... Components>
u32 component_table<Components...>::insert_row(object_id id)
{
    make_room_for_row();
    std::apply([&](auto&... arrays) { (arrays.append(_size), ...); }, _arrays);
    std::get<0>(_arrays).data()[_size] = id;
    return _size++;
}

template<typename... Components>
void component_table<Components...>::set_id(u32 row, object_id id) noexcept
{
    fm_assert(row < _size);
    std::get<0>(_arrays).data()[row] = id;
}

template<typename... Components>
void component_table<Components...>::reset_row(u32 row)
{
    fm_assert(row < _size);
    std::apply([&](auto&... arrays) { (arrays.reset_value(row), ...); }, _arrays);
}

template<typename... Components>
void component_table<Components...>::erase_row(u32 row)
{
    fm_assert(row < _size);
    std::apply([&](auto&... arrays) { (arrays.remove_unordered(_size, row), ...); }, _arrays);
    _size--;
}

template<typename... Components>
u32 component_table<Components...>::move_row_to(component_table& dst, u32 row)
{
    fm_assert(&dst != this);
    fm_assert(row < _size);
    dst.make_room_for_row();
    [&]<usize... Is>(std::index_sequence<Is...>) {
        (std::get<Is>(_arrays).move_value_to(std::get<Is>(dst._arrays), dst._size, _size, row), ...);
    }(std::make_index_sequence<std::tuple_size_v<array_tuple>>{});
    _size--;
    return dst._size++;
}

template<typename... Components>
void component_table<Components...>::reserve(u32 capacity)
{
    if (capacity > _capacity)
    {
        std::apply([&](auto&... arrays) { (arrays.reallocate(_size, capacity), ...); }, _arrays);
        _capacity = capacity;
    }
}

template<typename... Components>
void component_table<Components...>::clear()
{
    std::apply([&](auto&... arrays) { (arrays.clear(_size), ...); }, _arrays);
    _size = 0;
}

} // namespace floormat::detail::component_table
