#pragma once
#include "compat/is-one-of.hpp"
#include "ecs/type-list.hpp"
#include "ecs/aligned-array.hpp"
#include <type_traits>

namespace floormat {

// Names one field of a component by its enumerator and gives the type stored for it.
template<auto Enumerator, typename T>
struct field
{
    static_assert(std::is_enum_v<decltype(Enumerator)>, "a field must be named by an enumerator");
    static_assert(std::is_object_v<T>, "a field's type must be an object type");
    static_assert(std::is_nothrow_move_constructible_v<T>, "a field's type must be nothrow move constructible");
    static_assert(std::is_trivially_copyable_v<T> || std::is_nothrow_move_assignable_v<T>,
                  "a field's type must be trivially copyable or nothrow move assignable");
    static_assert(std::is_nothrow_destructible_v<T>, "a field's type must be nothrow destructible");

    using type = T;
    static constexpr auto enumerator = Enumerator;
};

// Goes into a field_list. The values of these fields alternate in one array, in the order listed here.
template<typename... Fields> struct interleaved_fields;

// Lists a component's fields in any order. A field outside interleaved_fields gets an array of its own.
template<typename... Entries> struct field_list;

// Each component specializes this. Its fields() returns a field_list, empty for one that only marks objects.
template<typename Component> struct component_fields;

} // namespace floormat

namespace floormat::detail::component {

template<auto Enumerator> using enumerator_constant = std::integral_constant<decltype(Enumerator), Enumerator>;

template<typename Entry> struct fields_in_entry;

template<auto Enumerator, typename T>
struct fields_in_entry<field<Enumerator, T>>
{
    using type = type_list<field<Enumerator, T>>;
};

template<typename... Fields>
struct fields_in_entry<interleaved_fields<Fields...>>
{
    static_assert(sizeof...(Fields) > 1, "interleaved_fields needs at least two fields");
    using type = type_list<Fields...>;
};

template<typename... Lists> struct concatenated_lists { using type = type_list<>; };

template<typename... Ts> struct concatenated_lists<type_list<Ts...>> { using type = type_list<Ts...>; };

template<typename... Ts, typename... Us, typename... Lists>
struct concatenated_lists<type_list<Ts...>, type_list<Us...>, Lists...> :
    concatenated_lists<type_list<Ts..., Us...>, Lists...>
{};

template<typename List> struct field_list_traits;

template<typename... Entries>
struct field_list_traits<field_list<Entries...>>
{
    using fields_per_array = type_list<typename fields_in_entry<Entries>::type...>;
    using fields = concatenated_lists<typename fields_in_entry<Entries>::type...>::type;
};

template<typename... Fields>
consteval bool has_one_field_enum(type_list<Fields...>)
{
    if constexpr (sizeof...(Fields) == 0)
        return true;
    else
        return (std::is_same_v<decltype(Fields::enumerator), decltype(Fields...[0]::enumerator)> && ...);
}

template<typename... Fields>
consteval bool has_distinct_fields(type_list<Fields...>)
{
    return types_are_distinct<enumerator_constant<Fields::enumerator>...>;
}

} // namespace floormat::detail::component

namespace floormat {

// True when the enumerators of all listed fields belong to the same enum.
template<typename... Entries>
constexpr inline bool has_one_field_enum = detail::component::has_one_field_enum(
    typename detail::component::field_list_traits<field_list<Entries...>>::fields{});

// True when no enumerator is listed twice.
template<typename... Entries>
constexpr inline bool has_distinct_fields = detail::component::has_distinct_fields(
    typename detail::component::field_list_traits<field_list<Entries...>>::fields{});

template<typename... Entries>
struct field_list
{
    static_assert(has_one_field_enum<Entries...>, "a component's fields must be named by enumerators of one enum");
    static_assert(has_distinct_fields<Entries...>, "a field is listed twice");
};

} // namespace floormat

namespace floormat::detail::component {

template<typename Component>
using field_list_of = decltype(component_fields<Component>::fields());

template<typename Component>
using fields_of = field_list_traits<field_list_of<Component>>::fields;

// Holds one type_list of fields for each array.
template<typename Component>
using fields_per_array = field_list_traits<field_list_of<Component>>::fields_per_array;

template<typename... Fields>
consteval bool has_trivially_relocatable_fields(type_list<Fields...>)
{
    return (is_trivially_relocatable<typename Fields::type> && ...);
}

template<auto Enumerator, typename... Fields>
consteval bool has_field(type_list<Fields...>)
{
    return is_one_of<enumerator_constant<Enumerator>, enumerator_constant<Fields::enumerator>...>;
}

// Returns the number of lists when none has the field.
template<auto Enumerator, typename... Lists>
consteval u32 index_of_list_with_field(type_list<Lists...>)
{
    constexpr bool is_listed[] = { has_field<Enumerator>(Lists{})..., true };
    u32 i = 0;
    while (!is_listed[i])
        i++;
    return i;
}

template<auto Enumerator, typename Fields> struct stored_type;

template<auto Enumerator, typename... Fields>
struct stored_type<Enumerator, type_list<Fields...>>
{
    static constexpr u32 index = index_of_list_with_field<Enumerator>(type_list<type_list<Fields>...>{});
    static_assert(index < sizeof...(Fields), "the component's field_list leaves out this field");
    using type = Fields...[index]::type;
};

template<typename E, typename... Fields>
consteval bool has_field_enum(type_list<Fields...>)
{
    return (std::is_same_v<decltype(Fields::enumerator), const E> || ...);
}

template<typename E, typename... Components>
consteval u32 index_of_component_with_field_enum()
{
    constexpr bool has_enum[] = { has_field_enum<E>(fields_of<Components>{})..., false };
    constexpr u32 num_components_with_enum = ((u32)has_field_enum<E>(fields_of<Components>{}) + ... + 0);
    static_assert(num_components_with_enum != 0, "no listed component has the enumerator's field enum");
    static_assert(num_components_with_enum < 2, "two listed components share one field enum");
    u32 i = 0;
    while (i < sizeof...(Components) && !has_enum[i])
        i++;
    return i;
}

template<auto Enumerator, typename... Components>
struct field_type
{
    using component = Components...[index_of_component_with_field_enum<decltype(Enumerator), Components...>()];
    using type = stored_type<Enumerator, fields_of<component>>::type;
};

} // namespace floormat::detail::component

namespace floormat {

// True when every field of every listed component is moved by copying its bytes.
template<typename... Components>
constexpr inline bool has_trivially_relocatable_fields =
    (detail::component::has_trivially_relocatable_fields(detail::component::fields_of<Components>{}) && ...);

// Exactly one of Components must have the enumerator's field enum.
template<auto Enumerator, typename... Components>
using field_type = detail::component::field_type<Enumerator, Components...>::type;

} // namespace floormat
