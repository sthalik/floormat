#pragma once
#include "src/object-id.hpp"
#include "compat/defs.hpp"
#include "compat/is-one-of.hpp"
#include "ecs/type-list.hpp"
#include "ecs/aligned-array.hpp"
#include "ecs/component.hpp"
#include "ecs/sort-by-name.hpp"
#include <tuple>
#include <utility>
#include <cr/StridedArrayView.h>

namespace floormat::detail::component_table {

template<typename Component>
concept has_component_fields = requires { component_fields<Component>::fields(); };

template<typename Field> struct field_value { Field::type value; };

// An element of an array that holds interleaved fields.
template<typename... Fields> struct interleaved_element : field_value<Fields>... {};

template<typename Fields> struct array_element;
template<typename Field> struct array_element<type_list<Field>> { using type = Field::type; };
template<typename... Fields>
struct array_element<type_list<Fields...>> { using type = interleaved_element<Fields...>; };

template<typename FieldsPerArray> struct arrays_of_fields;

template<typename... FieldLists>
struct arrays_of_fields<type_list<FieldLists...>>
{
    using type = std::tuple<aligned_array<typename array_element<FieldLists>::type>...>;
};

template<typename Component>
using arrays_of_component = arrays_of_fields<detail::component::fields_per_array<Component>>::type;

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
        !std::is_same_v<std::tuple_element_t<array_index_in_component, arrays_of_component<component>>,
                        aligned_array<value_type>>;

    // Arrays are numbered component after component, in the order Components lists them.
    static consteval u32 array_index()
    {
        constexpr u32 array_counts[] = { (u32)std::tuple_size_v<arrays_of_component<Components>>... };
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
constexpr inline bool is_trivially_relocatable<detail::component_table::interleaved_element<Fields...>> =
    (is_trivially_relocatable<typename Fields::type> && ...);

// Refers to one row of a component_table. Inserting, erasing or moving any row of its table invalidates it.
template<typename Table>
class component_row_ref_ final
{
    Table* _table;
    u32 _row;

public:
    component_row_ref_(Table& table, u32 row) noexcept;

    object_id id() const noexcept;
    template<auto Enumerator> auto& get() const noexcept;
};

} // namespace floormat

namespace floormat::detail::component_table {

// Holds one row per object, in no particular order.
template<typename... Components>
class component_table final
{
    static_assert(std::is_same_v<sort_by_name<type_list, Components...>, type_list<Components...>>,
                  "use floormat::component_table, which sorts its components");
    static_assert(types_are_distinct<Components...>, "a component is listed twice");
    static_assert((has_component_fields<Components> && ...), "a component has no component_fields specialization");

    template<auto Enumerator> using location = field_location<Enumerator, Components...>;

    using array_tuple = decltype(std::tuple_cat(std::declval<std::tuple<aligned_array<object_id>>>(),
                                                std::declval<arrays_of_component<Components>>()...));

    // Element 0 holds the ids and element 1 + location::array_index() holds that field.
    array_tuple _arrays;
    u32 _size = 0, _capacity = 0;

    template<auto Enumerator> auto elements(this auto& self) noexcept;
    void make_room_for_row();

public:
    using row_ref = component_row_ref_<component_table>;
    using const_row_ref = component_row_ref_<const component_table>;

    component_table() noexcept = default;
    ~component_table() noexcept;
    fm_DISABLE_COPY(component_table);
    component_table(component_table&& other) noexcept;
    component_table& operator=(component_table&& other) noexcept;

    u32 size() const noexcept;
    u32 capacity() const noexcept;
    bool empty() const noexcept;
    ArrayView<const object_id> ids() const noexcept;

    // Returns the new row's index. Its fields are value-initialized. No row may have this id yet.
    u32 insert_row(object_id id);
    // The last row, if it's another one, becomes this row. ids()[row] then tells whose row changed.
    void erase_row(u32 row);
    // Sets the row's id to 0 and value-initializes its fields. No row moves.
    void reset_row(u32 row);
    void set_id(u32 row, object_id id) noexcept;
    // Returns the row's index in dst. Changes the rows here as erase_row() does.
    u32 move_row_to(component_table& dst, u32 row);

    // Returns an ArrayView, or a StridedArrayView1D for an interleaved field.
    // Inserting, erasing or moving a row, reserve() and clear() invalidate the view.
    template<auto Enumerator> auto field_array(this auto& self) noexcept;
    template<auto Enumerator> auto& get(this auto& self, u32 row) noexcept;

    row_ref operator[](u32 row) noexcept;
    const_row_ref operator[](u32 row) const noexcept;

    void reserve(u32 capacity);
    void clear();
};

} // namespace floormat::detail::component_table

namespace floormat {

// The order of Components doesn't matter: component_table<A, B> and component_table<B, A> are the same type.
template<typename... Components>
using component_table = sort_by_name<detail::component_table::component_table, Components...>;

template<typename Table>
component_row_ref_<Table>::component_row_ref_(Table& table, u32 row) noexcept: _table{&table}, _row{row} {}

template<typename Table>
object_id component_row_ref_<Table>::id() const noexcept
{
    return _table->ids()[_row];
}

template<typename Table>
template<auto Enumerator>
auto& component_row_ref_<Table>::get() const noexcept
{
    return _table->template get<Enumerator>(_row);
}

} // namespace floormat

namespace floormat::detail::component_table {

template<typename... Components>
u32 component_table<Components...>::size() const noexcept
{
    return _size;
}

template<typename... Components>
u32 component_table<Components...>::capacity() const noexcept
{
    return _capacity;
}

template<typename... Components>
bool component_table<Components...>::empty() const noexcept
{
    return _size == 0;
}

template<typename... Components>
ArrayView<const object_id> component_table<Components...>::ids() const noexcept
{
    return arrayView(std::get<0>(_arrays).data(), _size);
}

template<typename... Components>
template<auto Enumerator>
auto component_table<Components...>::elements(this auto& self) noexcept
{
    return arrayView(std::get<1 + location<Enumerator>::array_index()>(self._arrays).data(), self._size);
}

template<typename... Components>
template<auto Enumerator>
auto component_table<Components...>::field_array(this auto& self) noexcept
{
    if constexpr (location<Enumerator>::is_interleaved)
        return location<Enumerator>::view(self.template elements<Enumerator>());
    else
        return self.template elements<Enumerator>();
}

template<typename... Components>
template<auto Enumerator>
auto& component_table<Components...>::get(this auto& self, u32 row) noexcept
{
    auto& element = self.template elements<Enumerator>()[row];
    if constexpr (location<Enumerator>::is_interleaved)
        return element.*(&location<Enumerator>::value_in_element::value);
    else
        return element;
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

} // namespace floormat::detail::component_table
