#pragma once
#include "component-storage.hpp"
#include "object-id.hpp"
#include "compat/defs.hpp"
#include "compat/is-one-of.hpp"
#include "compat/type-list.hpp"
#include "entity/component.hpp"
#include "entity/sort-by-name.hpp"
#include <tuple>
#include <utility>
#include <cr/StridedArrayView.h>

namespace floormat::detail::component_table {

template<typename Component>
concept has_component_fields = requires { component_fields<Component>::fields(); };

template<typename Field> struct field_value { Field::type value; };

// An element of an array that holds interleaved fields.
template<typename... Fields> struct interleaved_element : field_value<Fields>... {};

template<typename Fields> struct storage_of_fields;

template<typename Field>
struct storage_of_fields<type_list<Field>>
{
    using type = storage_type<typename Field::type>::type;
};

template<typename... Fields>
struct storage_of_fields<type_list<Fields...>>
{
    using type = array_storage<interleaved_element<Fields...>>;
};

template<typename FieldsPerArray> struct component_storages;

template<typename... FieldLists>
struct component_storages<type_list<FieldLists...>>
{
    using type = std::tuple<typename storage_of_fields<FieldLists>::type...>;
};

template<typename Component>
using component_storages_of = component_storages<detail::component::fields_per_array<Component>>::type;

template<auto Enumerator, typename... Components>
struct field_location
{
    using value_type = field_type<Enumerator, Components...>;
    using value_in_element = field_value<field<Enumerator, value_type>>;

    static constexpr u32 component_index =
        detail::component::index_of_component_with_field_enum<decltype(Enumerator), Components...>();
    using component = Components...[component_index];
    static constexpr u32 array_index_in_component =
        detail::component::index_of_list_with_field<Enumerator>(detail::component::fields_per_array<component>{});
    static constexpr bool is_interleaved =
        !std::is_same_v<std::tuple_element_t<array_index_in_component, component_storages_of<component>>,
                        typename storage_type<value_type>::type>;

    // Arrays are numbered component after component, in the order Components lists them.
    static consteval u32 array_index()
    {
        constexpr u32 array_counts[] = { (u32)std::tuple_size_v<component_storages_of<Components>>... };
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

template<typename... Fields>
constexpr inline bool is_bitwise_movable<detail::component_table::interleaved_element<Fields...>> =
    (is_bitwise_movable<typename Fields::type> && ...);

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

// Holds one row per object, in no particular order.
template<typename... Components>
class sorted_component_table final
{
    static_assert(std::is_same_v<sort_by_name<type_list, Components...>, type_list<Components...>>,
                  "use component_table, which sorts its components");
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
    using row_ref = component_row_ref_<sorted_component_table>;
    using const_row_ref = component_row_ref_<const sorted_component_table>;
    // T& and const T& for a field of type T, unless its storage_type returns values, as it does for bool.
    template<auto Enumerator>
    using reference = storage_type<field_type<Enumerator, Components...>>::type::reference;
    template<auto Enumerator>
    using const_reference = storage_type<field_type<Enumerator, Components...>>::type::const_reference;

    sorted_component_table() noexcept = default;
    ~sorted_component_table() noexcept = default;
    fm_DISABLE_COPY(sorted_component_table);
    fm_DEFAULT_MOVE_(sorted_component_table);

    u32 size() const noexcept;
    bool empty() const noexcept;
    ArrayView<const object_id> ids() const noexcept;

    // Returns the new row's index. Its fields are value-initialized. No row may have this id yet.
    u32 insert_row(object_id id);
    // The last row, if it's another one, becomes this row. ids()[row] then tells whose row changed.
    void erase_row(u32 row);
    // Returns the row's index in dst. Changes the rows here as erase_row() does.
    u32 move_row_to(sorted_component_table& dst, u32 row);

    // Returns an ArrayView, a StridedArrayView1D for an interleaved field, or a bit view for packed bools.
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

// The order of Components doesn't matter: component_table<A, B> and component_table<B, A> are the same type.
template<typename... Components>
using component_table = sort_by_name<sorted_component_table, Components...>;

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
u32 sorted_component_table<Components...>::size() const noexcept
{
    return (u32)ids().size();
}

template<typename... Components>
bool sorted_component_table<Components...>::empty() const noexcept
{
    return size() == 0;
}

template<typename... Components>
ArrayView<const object_id> sorted_component_table<Components...>::ids() const noexcept
{
    return std::get<0>(_storages).view();
}

template<typename... Components>
template<auto Enumerator>
auto sorted_component_table<Components...>::field_array() noexcept
{
    auto& storage = std::get<1 + location<Enumerator>::array_index()>(_storages);
    if constexpr (location<Enumerator>::is_interleaved)
        return location<Enumerator>::view(storage.view());
    else
        return storage.view();
}

template<typename... Components>
template<auto Enumerator>
auto sorted_component_table<Components...>::field_array() const noexcept
{
    auto& storage = std::get<1 + location<Enumerator>::array_index()>(_storages);
    if constexpr (location<Enumerator>::is_interleaved)
        return location<Enumerator>::view(storage.view());
    else
        return storage.view();
}

template<typename... Components>
template<auto Enumerator>
auto sorted_component_table<Components...>::get(u32 row) noexcept -> reference<Enumerator>
{
    auto& storage = std::get<1 + location<Enumerator>::array_index()>(_storages);
    if constexpr (location<Enumerator>::is_interleaved)
        return static_cast<location<Enumerator>::value_in_element&>(storage[row]).value;
    else
        return storage[row];
}

template<typename... Components>
template<auto Enumerator>
auto sorted_component_table<Components...>::get(u32 row) const noexcept -> const_reference<Enumerator>
{
    auto& storage = std::get<1 + location<Enumerator>::array_index()>(_storages);
    if constexpr (location<Enumerator>::is_interleaved)
        return static_cast<const location<Enumerator>::value_in_element&>(storage[row]).value;
    else
        return storage[row];
}

template<typename... Components>
template<auto Enumerator>
void sorted_component_table<Components...>::set(u32 row, field_type<Enumerator, Components...> value) noexcept
{
    auto& storage = std::get<1 + location<Enumerator>::array_index()>(_storages);
    if constexpr (location<Enumerator>::is_interleaved)
        static_cast<location<Enumerator>::value_in_element&>(storage[row]).value = move(value);
    else
        storage.set(row, move(value));
}

template<typename... Components>
auto sorted_component_table<Components...>::operator[](u32 row) noexcept -> row_ref
{
    return row_ref{*this, row};
}

template<typename... Components>
auto sorted_component_table<Components...>::operator[](u32 row) const noexcept -> const_row_ref
{
    return const_row_ref{*this, row};
}

} // namespace floormat
