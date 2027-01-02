#pragma once
#include "src/object-id.hpp"
#include "compat/assert.hpp"
#include "compat/is-one-of.hpp"
#include "ecs/object-handle.hpp"
#include "ecs/type-list.hpp"
#include <type_traits>
#include <utility>

namespace floormat {

// Refers to an object by its rows in Components' tables. A const component's fields are read-only.
// make_object(), erase_object() and reserve() invalidate it.
template<typename Registry, typename... Components>
class entity_ref final
{
    template<typename OtherRegistry, typename... OtherComponents> friend class entity_range;

    template<auto Enumerator>
    using component_with_field = Registry::template component_with_field<Enumerator>;

    static constexpr u32 num_optional_components =
        ((u32)!Registry::template is_shared_component<std::remove_const_t<Components>> + ...);

    Registry* _registry;
    object_id _id = 0;
    u32 _rows[sizeof...(Components)] = {};

    explicit entity_ref(Registry& registry) noexcept;

    template<typename Component> u32 find_row(object_id id, u32 row) const noexcept;
    // The smallest table has this id at this row. Returns false when the id is 0 or its object lacks a component.
    bool refer_to(object_id id, u32 row) noexcept;

public:
    object_handle<std::remove_const_t<Components>...> handle() const noexcept;

    template<auto Enumerator> auto& get() const noexcept
    requires is_one_of<component_with_field<Enumerator>, std::remove_const_t<Components>...>;
};

// The objects that have all of Components, in no particular order.
// make_object(), erase_object() and reserve() invalidate it and its iterators.
template<typename Registry, typename... Components>
class entity_range final
{
    static_assert(sizeof...(Components) > 0, "list at least one component");
    static_assert(types_are_distinct<std::remove_const_t<Components>...>, "a component is listed twice");

    template<typename SharedComponents, typename... OptionalComponents> friend class object_registry;

    Registry* _registry;
    const object_id* _ids;
    u32 _begin_row, _end_row;

    explicit entity_range(Registry& registry, const object_id* ids, u32 begin_row, u32 end_row) noexcept;

public:
    class iterator;

    iterator begin() const noexcept;
    iterator end() const noexcept;

    // Returns the size of the smallest of Components' tables. The range can have fewer objects than that.
    u32 num_rows() const noexcept;
    // Returns the objects in rows [begin, end) of that table. Slices that don't overlap share no object. Those
    // that start at multiples of 64 share no cache line of that table either.
    entity_range slice(u32 begin, u32 end) const noexcept;
};

template<typename Registry, typename... Components>
class entity_range<Registry, Components...>::iterator final
{
    friend class entity_range;

    entity_ref<Registry, Components...> _entity;
    const object_id* _ids;
    u32 _row, _end_row;

    explicit iterator(const entity_range& range, u32 row) noexcept;
    void skip_rows_without_entity() noexcept;

public:
    const entity_ref<Registry, Components...>& operator*() const noexcept;
    iterator& operator++() noexcept;
    bool operator==(const iterator& other) const noexcept;
};

template<typename Registry, typename... Components>
entity_ref<Registry, Components...>::entity_ref(Registry& registry) noexcept: _registry{&registry} {}

template<typename Registry, typename... Components>
template<typename Component>
u32 entity_ref<Registry, Components...>::find_row(object_id id, u32 row) const noexcept
{
    // The only component outside the shared table has the smallest table.
    if constexpr (!Registry::template is_shared_component<Component> && num_optional_components == 1)
        return row;
    else
        return _registry->template row_of<Component>(object_handle<>{id});
}

template<typename Registry, typename... Components>
bool entity_ref<Registry, Components...>::refer_to(object_id id, u32 row) noexcept
{
    if (!id)
        return false;
    _id = id;
    u32 i = 0;
    ((_rows[i++] = find_row<std::remove_const_t<Components>>(id, row)), ...);
    for (const u32 component_row : _rows)
        if (component_row == Registry::no_row)
            return false;
    return true;
}

template<typename Registry, typename... Components>
object_handle<std::remove_const_t<Components>...> entity_ref<Registry, Components...>::handle() const noexcept
{
    return object_handle<std::remove_const_t<Components>...>{_id};
}

template<typename Registry, typename... Components>
template<auto Enumerator>
auto& entity_ref<Registry, Components...>::get() const noexcept
requires is_one_of<component_with_field<Enumerator>, std::remove_const_t<Components>...>
{
    using component = component_with_field<Enumerator>;
    constexpr auto i = index_of<component, std::remove_const_t<Components>...>;
    auto& value = _registry->template table_of<component>().template get<Enumerator>(_rows[i]);
    if constexpr (std::is_const_v<Components...[i]>)
        return std::as_const(value);
    else
        return value;
}

template<typename Registry, typename... Components>
entity_range<Registry, Components...>::entity_range(Registry& registry, const object_id* ids,
                                                    u32 begin_row, u32 end_row) noexcept:
    _registry{&registry}, _ids{ids}, _begin_row{begin_row}, _end_row{end_row}
{}

template<typename Registry, typename... Components>
auto entity_range<Registry, Components...>::begin() const noexcept -> iterator
{
    return iterator{*this, _begin_row};
}

template<typename Registry, typename... Components>
auto entity_range<Registry, Components...>::end() const noexcept -> iterator
{
    return iterator{*this, _end_row};
}

template<typename Registry, typename... Components>
u32 entity_range<Registry, Components...>::num_rows() const noexcept
{
    return _end_row - _begin_row;
}

template<typename Registry, typename... Components>
auto entity_range<Registry, Components...>::slice(u32 begin, u32 end) const noexcept -> entity_range
{
    fm_assert(begin <= end && end <= num_rows());
    return entity_range{*_registry, _ids, _begin_row + begin, _begin_row + end};
}

template<typename Registry, typename... Components>
entity_range<Registry, Components...>::iterator::iterator(const entity_range& range, u32 row) noexcept:
    _entity{*range._registry}, _ids{range._ids}, _row{row}, _end_row{range._end_row}
{
    skip_rows_without_entity();
}

template<typename Registry, typename... Components>
void entity_range<Registry, Components...>::iterator::skip_rows_without_entity() noexcept
{
    while (_row < _end_row && !_entity.refer_to(_ids[_row], _row))
        _row++;
}

template<typename Registry, typename... Components>
auto entity_range<Registry, Components...>::iterator::operator*() const noexcept
    -> const entity_ref<Registry, Components...>&
{
    return _entity;
}

template<typename Registry, typename... Components>
auto entity_range<Registry, Components...>::iterator::operator++() noexcept -> iterator&
{
    fm_debug3_assert(_entity._registry->is_alive(_entity.handle()));
    _row++;
    skip_rows_without_entity();
    return *this;
}

template<typename Registry, typename... Components>
bool entity_range<Registry, Components...>::iterator::operator==(const iterator& other) const noexcept
{
    return _row == other._row;
}

} // namespace floormat
