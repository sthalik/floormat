#pragma once
#include "object-registry.hpp"
#include "ecs/aligned-array.inl"
#include "ecs/component-table.inl"
#include <cr/GrowableArray.h>

namespace floormat {

template<typename... SharedComponents, typename... OptionalComponents>
object_registry<type_list<SharedComponents...>, OptionalComponents...>::object_entry::object_entry() noexcept
{
    for (u32& row : rows)
        row = no_row;
}

template<typename... SharedComponents, typename... OptionalComponents>
object_registry<type_list<SharedComponents...>, OptionalComponents...>::object_registry()
{
    arrayReserve(_free_rows, 256);
    append_shared_row();
}

template<typename... SharedComponents, typename... OptionalComponents>
object_registry<type_list<SharedComponents...>, OptionalComponents...>::~object_registry() noexcept = default;

template<typename... SharedComponents, typename... OptionalComponents>
u32 object_registry<type_list<SharedComponents...>, OptionalComponents...>::append_shared_row()
{
    const u32 old_capacity = _shared_table.capacity();
    const u32 row = _shared_table.insert_row(0);
    if (_shared_table.capacity() != old_capacity)
        _entries.reallocate(row, _shared_table.capacity());
    _entries.append(row);
    return row;
}

template<typename... SharedComponents, typename... OptionalComponents>
template<typename... Components>
object_id object_registry<type_list<SharedComponents...>, OptionalComponents...>::make_object()
{
    static_assert(types_are_distinct<Components...>, "a component is listed twice");

    u32 row;
    if (_free_rows.isEmpty())
        row = append_shared_row();
    else
    {
        row = _free_rows.back();
        arrayRemoveSuffix(_free_rows);
    }

    object_entry& entry = _entries.data()[row];
    const auto id = (object_id)entry.generation << 32 | row;
    _shared_table.set_id(row, id);
    ((entry.rows[index_of<Components, OptionalComponents...>] = table_of<Components>().insert_row(id)), ...);
    return id;
}

template<typename... SharedComponents, typename... OptionalComponents>
template<typename Component>
void object_registry<type_list<SharedComponents...>, OptionalComponents...>::erase_component_row(object_entry& entry)
{
    constexpr auto component_index = index_of<Component, OptionalComponents...>;
    const u32 row = entry.rows[component_index];
    if (row != no_row)
    {
        auto& table = table_of<Component>();
        table.erase_row(row);
        if (row < table.size())
            _entries.data()[(u32)table.ids()[row]].rows[component_index] = row;
        entry.rows[component_index] = no_row;
    }
}

template<typename... SharedComponents, typename... OptionalComponents>
void object_registry<type_list<SharedComponents...>, OptionalComponents...>::erase_object(object_id id)
{
    fm_assert(is_alive(id));
    const auto row = (u32)id;
    object_entry& entry = _entries.data()[row];
    (erase_component_row<OptionalComponents>(entry), ...);
    _shared_table.reset_row(row);
    entry.generation++;
    if (entry.generation != last_generation)
        arrayAppend(_free_rows, row);
    else
        fm_warn_once("object row %u reached its last generation and won't be used again", row);
}

template<typename... SharedComponents, typename... OptionalComponents>
void object_registry<type_list<SharedComponents...>, OptionalComponents...>::reserve(u32 num_objects)
{
    // Row 0 belongs to no object.
    if (num_objects >= _shared_table.capacity())
    {
        _shared_table.reserve(num_objects + 1);
        _entries.reallocate(_shared_table.size(), _shared_table.capacity());
    }
}

} // namespace floormat
