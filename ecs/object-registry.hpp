#pragma once
#include "src/object-id.hpp"
#include "compat/assert.hpp"
#include "compat/defs.hpp"
#include "compat/is-one-of.hpp"
#include "ecs/aligned-array.hpp"
#include "ecs/component.hpp"
#include "ecs/component-table.hpp"
#include "ecs/entity-range.hpp"
#include "ecs/object-handle.hpp"
#include "ecs/type-list.hpp"
#include <tuple>
#include <cr/Array.h>

namespace floormat::Test { struct object_registry_access; }

namespace floormat {

// Every object has each of SharedComponents, a type_list, and any of OptionalComponents.
template<typename SharedComponents, typename... OptionalComponents> class object_registry;

// An id's low 32 bits are the object's row in the shared table, its high 32 bits that row's generation.
template<typename... SharedComponents, typename... OptionalComponents>
class object_registry<type_list<SharedComponents...>, OptionalComponents...> final
{
    static_assert(sizeof...(OptionalComponents) > 0, "use component_table when every object has every component");
    static_assert(types_are_distinct<SharedComponents..., OptionalComponents...>, "a component is listed twice");

    friend struct Test::object_registry_access;
    template<typename Registry, typename... Components> friend class entity_ref;

    static constexpr u32 no_row = (u32)-1;
    // No object gets this generation. A row that reaches it is never used again.
    static constexpr u32 last_generation = (u32)-1;

    struct object_entry
    {
        // Erasing an object increments it at once, so a free row has its next object's generation.
        u32 generation = 0;
        // The object's row in each of _optional_tables, or no_row.
        u32 rows[sizeof...(OptionalComponents)];

        object_entry() noexcept;
    };

    template<typename Component>
    static constexpr bool is_shared_component = is_one_of<Component, SharedComponents...>;

    template<auto Enumerator>
    using component_with_field =
        detail::component::field_type<Enumerator, SharedComponents..., OptionalComponents...>::component;

    // A row without an object has the id 0. Row 0 stays without one, so that 0 is no object's id.
    component_table<SharedComponents...> _shared_table;
    std::tuple<component_table<OptionalComponents>...> _optional_tables;
    // Has the shared table's size and capacity.
    aligned_array<object_entry> _entries;
    Array<u32> _free_rows;

    template<typename Component> auto& table_of(this auto& self) noexcept;
    template<typename Component> u32 row_of(object_handle<> object) const noexcept;
    u32 append_shared_row();
    template<typename Component> void erase_component_row(object_entry& entry);

public:
    object_registry();
    ~object_registry() noexcept;
    fm_DISABLE_COPY(object_registry);

    // The new object's fields are value-initialized.
    template<typename... Components> object_handle<Components...> make_object();
    void erase_object(object_handle<> object);
    bool is_alive(object_handle<> object) const noexcept;
    template<typename Component> bool has_component(object_handle<> object) const noexcept;
    // Returns an empty handle when the object was erased or lacks any of Components.
    template<typename... Components> object_handle<Components...> find_handle(object_id id) const noexcept;
    template<typename... Components> object_handle<Components...> find_handle(object_handle<> object) const noexcept;

    // make_object(), erase_object() and reserve() invalidate references and views returned by get(),
    // field_array() and ids(). Only Debug builds check that the object given to get() wasn't erased.
    template<auto Enumerator, typename... Components>
    auto& get(this auto& self, object_handle<Components...> object) noexcept
    requires is_one_of<component_with_field<Enumerator>, SharedComponents..., Components...>;
    template<auto Enumerator> auto field_array(this auto& self) noexcept;
    // Returns the id of the object that each element of the component's field arrays belongs to, or 0 for none.
    template<typename Component> ArrayView<const object_id> ids() const noexcept;
    // Returns the objects that have all of Components. Each may be const, which makes its fields read-only.
    template<typename... Components> auto entities(this auto& self) noexcept;

    void reserve(u32 num_objects);
};

template<typename... SharedComponents, typename... OptionalComponents>
template<typename Component>
auto& object_registry<type_list<SharedComponents...>, OptionalComponents...>::table_of(this auto& self) noexcept
{
    if constexpr (is_shared_component<Component>)
        return self._shared_table;
    else
        return std::get<index_of<Component, OptionalComponents...>>(self._optional_tables);
}

template<typename... SharedComponents, typename... OptionalComponents>
template<typename Component>
u32 object_registry<type_list<SharedComponents...>, OptionalComponents...>::row_of(object_handle<> object) const noexcept
{
    fm_debug3_assert(is_alive(object));
    const auto row = (u32)object._id;
    if constexpr (is_shared_component<Component>)
        return row;
    else
        return _entries.data()[row].rows[index_of<Component, OptionalComponents...>];
}

template<typename... SharedComponents, typename... OptionalComponents>
bool object_registry<type_list<SharedComponents...>, OptionalComponents...>::is_alive(object_handle<> object) const noexcept
{
    const auto row = (u32)object._id;
    return object && row < _shared_table.size() && _shared_table.ids()[row] == object._id;
}

template<typename... SharedComponents, typename... OptionalComponents>
template<typename Component>
bool
object_registry<type_list<SharedComponents...>, OptionalComponents...>::has_component(object_handle<> object) const noexcept
{
    return !!find_handle<Component>(object);
}

template<typename... SharedComponents, typename... OptionalComponents>
template<typename... Components>
object_handle<Components...>
object_registry<type_list<SharedComponents...>, OptionalComponents...>::find_handle(object_id id) const noexcept
{
    const object_handle<> object{id};
    if (is_alive(object) && ((row_of<Components>(object) != no_row) && ...))
        return object_handle<Components...>{id};
    else
        return {};
}

template<typename... SharedComponents, typename... OptionalComponents>
template<typename... Components>
object_handle<Components...>
object_registry<type_list<SharedComponents...>, OptionalComponents...>::find_handle(object_handle<> object) const noexcept
{
    return find_handle<Components...>(object._id);
}

template<typename... SharedComponents, typename... OptionalComponents>
template<auto Enumerator, typename... Components>
auto&
object_registry<type_list<SharedComponents...>, OptionalComponents...>::get(this auto& self, object_handle<Components...> object) noexcept
requires is_one_of<component_with_field<Enumerator>, SharedComponents..., Components...>
{
    using component = component_with_field<Enumerator>;
    const u32 row = self.template row_of<component>(object);
    fm_debug3_assert(row != no_row);
    return self.template table_of<component>().template get<Enumerator>(row);
}

template<typename... SharedComponents, typename... OptionalComponents>
template<auto Enumerator>
auto object_registry<type_list<SharedComponents...>, OptionalComponents...>::field_array(this auto& self) noexcept
{
    return self.template table_of<component_with_field<Enumerator>>().template field_array<Enumerator>();
}

template<typename... SharedComponents, typename... OptionalComponents>
template<typename Component>
ArrayView<const object_id> object_registry<type_list<SharedComponents...>, OptionalComponents...>::ids() const noexcept
{
    return table_of<Component>().ids();
}

template<typename... SharedComponents, typename... OptionalComponents>
template<typename... Components>
auto object_registry<type_list<SharedComponents...>, OptionalComponents...>::entities(this auto& self) noexcept
{
    static_assert((is_one_of<std::remove_const_t<Components>, SharedComponents..., OptionalComponents...> && ...),
                  "the registry has no such component");
    // No other table is as long as the shared one, whose row 0 never has an object.
    ArrayView<const object_id> smallest = self._shared_table.ids();
    for (const auto ids : { self.template ids<std::remove_const_t<Components>>()... })
        if (ids.size() < smallest.size())
            smallest = ids;
    using range = entity_range<std::remove_reference_t<decltype(self)>, Components...>;
    return range{self, smallest.data(), 0, (u32)smallest.size()};
}

} // namespace floormat
