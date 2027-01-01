#pragma once
#include "component-table.hpp"
#include "component-storage.inl"
#include "compat/assert.hpp"

namespace floormat {

template<typename... Components>
void sorted_component_table<Components...>::make_room_for_row()
{
    const u32 n = size();
    fm_assert(n < u32(-1) - 1);
    // Corrade picks a grown capacity from the array's size in bytes, so each array would get a different one.
    if (n == std::get<0>(_storages).capacity())
    {
        const u64 capacity = n < 16 ? 16 : n + u64{n / 2};
        reserve(capacity < u32(-1) ? (u32)capacity : u32(-1));
    }
}

template<typename... Components>
u32 sorted_component_table<Components...>::insert_row(object_id id)
{
    const u32 row = size();
    make_room_for_row();
    std::apply([](auto&... storages) { (storages.append(), ...); }, _storages);
    std::get<0>(_storages).set(row, id);
    return row;
}

template<typename... Components>
void sorted_component_table<Components...>::erase_row(u32 row)
{
    fm_assert(row < size());
    std::apply([=](auto&... storages) { (storages.remove_unordered(row), ...); }, _storages);
}

template<typename... Components>
u32 sorted_component_table<Components...>::move_row_to(sorted_component_table& dst, u32 row)
{
    fm_assert(&dst != this);
    fm_assert(row < size());
    const u32 dst_row = dst.size();
    dst.make_room_for_row();
    [&]<usize... Is>(std::index_sequence<Is...>) {
        (std::get<Is>(_storages).move_value_to(std::get<Is>(dst._storages), row), ...);
    }(std::make_index_sequence<std::tuple_size_v<storage_tuple>>{});
    return dst_row;
}

template<typename... Components>
void sorted_component_table<Components...>::reserve(u32 capacity)
{
    std::apply([=](auto&... storages) { (storages.reserve(capacity), ...); }, _storages);
}

template<typename... Components>
void sorted_component_table<Components...>::clear()
{
    std::apply([](auto&... storages) { (storages.clear(), ...); }, _storages);
}

} // namespace floormat
