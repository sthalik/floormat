#pragma once
#include "component-storage.hpp"
#include "object-id.hpp"
#include "compat/array-size.hpp"
#include "compat/defs.hpp"
#include "compat/is-one-of.hpp"
#include "entity/component.hpp"
#include <array>
#include <tuple>
#include <utility>
#include <cr/StridedArrayView.h>

namespace floormat::detail::component_table {

template<typename Component>
concept has_component_fields = requires { component_fields<Component>::fields(); };

template<typename Component>
consteval std::array<u32, field_count<Component>> make_array_index_per_field()
{
    std::array<u32, field_count<Component>> ret{};
    if constexpr (requires { component_fields<Component>::array_index_per_field; })
    {
        static_assert(array_size(component_fields<Component>::array_index_per_field) == field_count<Component>,
                      "array_index_per_field needs one element per field");
        for (u32 i = 0; i < ret.size(); i++)
            ret[i] = component_fields<Component>::array_index_per_field[i];
    }
    else
        for (u32 i = 0; i < ret.size(); i++)
            ret[i] = i;
    return ret;
}

template<typename Component>
constexpr inline auto array_index_per_field = make_array_index_per_field<Component>();

template<typename Component>
consteval u32 count_arrays()
{
    u32 count = 0;
    for (u32 index : array_index_per_field<Component>)
        count = index < count ? count : index + 1;
    return count;
}

template<typename Component>
constexpr inline u32 array_count = count_arrays<Component>();

template<typename Component, u32 ArrayIndex>
consteval u32 count_fields_in_array()
{
    u32 count = 0;
    for (u32 index : array_index_per_field<Component>)
        count += index == ArrayIndex;
    return count;
}

template<typename Component, u32 ArrayIndex>
consteval std::array<u32, count_fields_in_array<Component, ArrayIndex>()> field_indices_in_array()
{
    std::array<u32, count_fields_in_array<Component, ArrayIndex>()> ret{};
    u32 count = 0;
    for (u32 i = 0; i < field_count<Component>; i++)
        if (array_index_per_field<Component>[i] == ArrayIndex)
            ret[count++] = i;
    return ret;
}

template<u32 FieldIndex, typename T> struct field_value { T value; };

// An element of an array that several fields share.
template<typename... FieldValues> struct shared_element : FieldValues... {};

template<typename Component, u32 ArrayIndex, u32 I>
struct field_in_array
{
    static constexpr u32 index = field_indices_in_array<Component, ArrayIndex>()[I];
    using type = detail::component::stored_type<(field_enum_of<Component>)index,
                                                detail::component::field_list_of<Component>>::type;
};

template<typename Component, u32 ArrayIndex, typename Indices> struct storage_of_fields;

template<typename Component, u32 ArrayIndex, usize... Is>
struct storage_of_fields<Component, ArrayIndex, std::index_sequence<Is...>>
{
    static_assert(sizeof...(Is) != 0, "array_index_per_field skips an array index");
    using type = array_storage<shared_element<field_value<field_in_array<Component, ArrayIndex, Is>::index,
                                              typename field_in_array<Component, ArrayIndex, Is>::type>...>>;
};

template<typename Component, u32 ArrayIndex>
struct storage_of_fields<Component, ArrayIndex, std::index_sequence<0>>
{
    using type = storage_type<typename field_in_array<Component, ArrayIndex, 0>::type>::type;
};

template<typename Component, u32 ArrayIndex>
using storage_at = storage_of_fields<Component, ArrayIndex,
    std::make_index_sequence<count_fields_in_array<Component, ArrayIndex>()>>::type;

template<typename Component, typename Indices> struct component_storages;

template<typename Component, usize... Is>
struct component_storages<Component, std::index_sequence<Is...>>
{
    using type = std::tuple<storage_at<Component, Is>...>;
};

template<typename Component>
using component_storages_of =
    component_storages<Component, std::make_index_sequence<array_count<Component>>>::type;

template<auto Enumerator, typename... Components>
struct field_location
{
    using value_type = field_type<Enumerator, Components...>;
    using value_in_element = field_value<(u32)Enumerator, value_type>;

    static constexpr u32 component_index =
        detail::component::index_of_component_with_field_enum<decltype(Enumerator), Components...>();
    using component = Components...[component_index];
    static constexpr u32 array_index_in_component = array_index_per_field<component>[(u32)Enumerator];
    static constexpr bool has_shared_array = count_fields_in_array<component, array_index_in_component>() > 1;

    // Arrays are numbered component after component, in the order Components lists them.
    static consteval u32 array_index()
    {
        constexpr u32 array_counts[] = { array_count<Components>... };
        u32 index = array_index_in_component;
        for (u32 i = 0; i < component_index; i++)
            index += array_counts[i];
        return index;
    }

    static auto view(auto elements) noexcept
    {
        using element = std::remove_const_t<typename decltype(elements)::Type>;
        value_type element::* const member = &value_in_element::value;
        return stridedArrayView(elements).slice(member);
    }
};

} // namespace floormat::detail::component_table

namespace floormat {

template<typename... FieldValues>
constexpr inline bool is_bitwise_movable<detail::component_table::shared_element<FieldValues...>> =
    (is_bitwise_movable<decltype(FieldValues::value)> && ...);

// Refers to one row of a component_table. Inserting, erasing or moving any row of its table invalidates it.
template<typename Table>
class component_row_ref_ final
{
    Table* _table;
    u32 _row;

public:
    component_row_ref_(Table& table, u32 row) noexcept;

    object_id id() const noexcept;
    template<auto Enumerator> decltype(auto) get() const noexcept;
    template<auto Enumerator, typename T> void set(T&& value) const noexcept requires (!std::is_const_v<Table>);
};

// Holds one row per object, in no particular order. Fields share an array where their component says so.
template<typename... Components>
class component_table final
{
    static_assert(types_are_distinct<Components...>, "a component is listed twice");
    static_assert((detail::component_table::has_component_fields<Components> && ...),
                  "a component has no component_fields specialization");

    template<auto Enumerator> using location = detail::component_table::field_location<Enumerator, Components...>;

    using storage_tuple = decltype(std::tuple_cat(
        std::declval<std::tuple<array_storage<object_id>>>(),
        std::declval<detail::component_table::component_storages_of<Components>>()...));

    // Element 0 holds the ids and element 1 + location::array_index() holds that field.
    // All have the same number of values.
    storage_tuple _storages;

    void make_room_for_row();

public:
    using row_ref = component_row_ref_<component_table>;
    using const_row_ref = component_row_ref_<const component_table>;
    // T& and const T& for a field of type T, unless its storage_type returns values, as it does for bool.
    template<auto Enumerator>
    using reference = storage_type<field_type<Enumerator, Components...>>::type::reference;
    template<auto Enumerator>
    using const_reference = storage_type<field_type<Enumerator, Components...>>::type::const_reference;

    component_table() noexcept = default;
    ~component_table() noexcept = default;
    fm_DISABLE_COPY(component_table);
    fm_DEFAULT_MOVE_(component_table);

    u32 size() const noexcept;
    bool empty() const noexcept;
    ArrayView<const object_id> ids() const noexcept;

    // Returns the new row's index. Its fields are value-initialized. No row may have this id yet.
    u32 insert_row(object_id id);
    // The last row, if it's another one, becomes this row. ids()[row] then tells whose row changed.
    void erase_row(u32 row);
    // Returns the row's index in dst. Changes the rows here as erase_row() does.
    u32 move_row_to(component_table& dst, u32 row);

    // Returns an ArrayView, a StridedArrayView1D when fields share the array, or a bit view for packed bools.
    // Inserting, erasing or moving a row, reserve() and clear() invalidate the view.
    template<auto Enumerator> auto field_array() noexcept;
    template<auto Enumerator> auto field_array() const noexcept;
    template<auto Enumerator> reference<Enumerator> get(u32 row) noexcept;
    template<auto Enumerator> const_reference<Enumerator> get(u32 row) const noexcept;
    template<auto Enumerator> void set(u32 row, field_type<Enumerator, Components...> value) noexcept;

    row_ref operator[](u32 row) noexcept;
    const_row_ref operator[](u32 row) const noexcept;

    void reserve(u32 capacity);
    void clear();
};

template<typename Table>
component_row_ref_<Table>::component_row_ref_(Table& table, u32 row) noexcept: _table{&table}, _row{row} {}

template<typename Table>
object_id component_row_ref_<Table>::id() const noexcept
{
    return _table->ids()[_row];
}

template<typename Table>
template<auto Enumerator>
decltype(auto) component_row_ref_<Table>::get() const noexcept
{
    return _table->template get<Enumerator>(_row);
}

template<typename Table>
template<auto Enumerator, typename T>
void component_row_ref_<Table>::set(T&& value) const noexcept requires (!std::is_const_v<Table>)
{
    _table->template set<Enumerator>(_row, forward<T>(value));
}

template<typename... Components>
u32 component_table<Components...>::size() const noexcept
{
    return (u32)ids().size();
}

template<typename... Components>
bool component_table<Components...>::empty() const noexcept
{
    return size() == 0;
}

template<typename... Components>
ArrayView<const object_id> component_table<Components...>::ids() const noexcept
{
    return std::get<0>(_storages).view();
}

template<typename... Components>
template<auto Enumerator>
auto component_table<Components...>::field_array() noexcept
{
    auto& storage = std::get<1 + location<Enumerator>::array_index()>(_storages);
    if constexpr (location<Enumerator>::has_shared_array)
        return location<Enumerator>::view(storage.view());
    else
        return storage.view();
}

template<typename... Components>
template<auto Enumerator>
auto component_table<Components...>::field_array() const noexcept
{
    auto& storage = std::get<1 + location<Enumerator>::array_index()>(_storages);
    if constexpr (location<Enumerator>::has_shared_array)
        return location<Enumerator>::view(storage.view());
    else
        return storage.view();
}

template<typename... Components>
template<auto Enumerator>
auto component_table<Components...>::get(u32 row) noexcept -> reference<Enumerator>
{
    auto& storage = std::get<1 + location<Enumerator>::array_index()>(_storages);
    if constexpr (location<Enumerator>::has_shared_array)
        return static_cast<location<Enumerator>::value_in_element&>(storage[row]).value;
    else
        return storage[row];
}

template<typename... Components>
template<auto Enumerator>
auto component_table<Components...>::get(u32 row) const noexcept -> const_reference<Enumerator>
{
    auto& storage = std::get<1 + location<Enumerator>::array_index()>(_storages);
    if constexpr (location<Enumerator>::has_shared_array)
        return static_cast<const location<Enumerator>::value_in_element&>(storage[row]).value;
    else
        return storage[row];
}

template<typename... Components>
template<auto Enumerator>
void component_table<Components...>::set(u32 row, field_type<Enumerator, Components...> value) noexcept
{
    auto& storage = std::get<1 + location<Enumerator>::array_index()>(_storages);
    if constexpr (location<Enumerator>::has_shared_array)
        static_cast<location<Enumerator>::value_in_element&>(storage[row]).value = move(value);
    else
        storage.set(row, move(value));
}

template<typename... Components>
auto component_table<Components...>::operator[](u32 row) noexcept -> row_ref
{
    return row_ref{*this, row};
}

template<typename... Components>
auto component_table<Components...>::operator[](u32 row) const noexcept -> const_row_ref
{
    return const_row_ref{*this, row};
}

} // namespace floormat
