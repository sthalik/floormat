#pragma once
#include "src/object-id.hpp"
#include "ecs/type-list.hpp"

namespace floormat {

// Refers to an object that has each of Components. Only object_registry makes handles that aren't empty.
// Erasing the object leaves its handles unchanged. Pass one kept from an earlier update to find_handle() first.
template<typename... Components>
class object_handle final
{
    static_assert(types_are_distinct<Components...>, "a component is listed twice");

    template<typename SharedComponents, typename... OptionalComponents> friend class object_registry;
    template<typename Registry, typename... OtherComponents> friend class entity_ref;

    object_id _id = 0;

    constexpr explicit object_handle(object_id id) noexcept;

public:
    constexpr object_handle() noexcept = default;
    template<typename... OtherComponents>
    requires is_subset_of<type_list<Components...>, type_list<OtherComponents...>>
    constexpr object_handle(object_handle<OtherComponents...> other) noexcept;

    constexpr explicit operator bool() const noexcept;
    constexpr object_id raw_object_id() const noexcept;
};

template<typename... Components>
constexpr object_handle<Components...>::object_handle(object_id id) noexcept: _id{id} {}

template<typename... Components>
template<typename... OtherComponents>
requires is_subset_of<type_list<Components...>, type_list<OtherComponents...>>
constexpr object_handle<Components...>::object_handle(object_handle<OtherComponents...> other) noexcept:
    _id{other.raw_object_id()}
{}

template<typename... Components>
constexpr object_handle<Components...>::operator bool() const noexcept { return _id != 0; }

template<typename... Components>
constexpr object_id object_handle<Components...>::raw_object_id() const noexcept { return _id; }

template<typename... As, typename... Bs>
constexpr bool operator==(object_handle<As...> a, object_handle<Bs...> b) noexcept
{
    return a.raw_object_id() == b.raw_object_id();
}

} // namespace floormat
