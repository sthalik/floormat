#pragma once
#include "operator-tree.hpp"
#include "compat/pretty-function.hpp"
#include <cr/ArrayView.h>
#include <bit>
#include <limits>

namespace floormat::lisp {

enum class scalar_kind : u8 { number, boolean, character, enumerator };
struct scalar_type
{
    StringView name;
    scalar_kind kind;
    i64 min_value;
    u64 max_value;
};
// name_of<u64> differs between platforms.
constexpr inline StringView number_type_names[2][4]{{"u8"_s, "u16"_s, "u32"_s, "u64"_s}, {"i8"_s, "i16"_s, "i32"_s, "i64"_s}};
template<typename T> constexpr scalar_type make_scalar_type()
{
    if constexpr (std::is_enum_v<T>)
        return {name_of<T>, scalar_kind::enumerator, 0, 0};
    else if constexpr (std::is_same_v<T, bool>)
        return {"bool"_s, scalar_kind::boolean, 0, 0};
    else if constexpr (std::is_same_v<T, char32_t>)
        return {"char32_t"_s, scalar_kind::character, 0, 0};
    else
        return {number_type_names[std::is_signed_v<T>][std::countr_zero(sizeof(T))], scalar_kind::number,
                i64(std::numeric_limits<T>::min()), u64(std::numeric_limits<T>::max())};
}
// Two types are the same when their addresses are.
template<typename T> constexpr inline scalar_type scalar_type_of = make_scalar_type<T>();

// A table's column, or a C++ function's parameter, which has no name and no fn.
struct parameter
{
    StringView name;
    const scalar_type* type = nullptr;
    const functions* fn = nullptr;
};

enum class named_item_kind : u8 { table, function, list_function, constant };
struct named_item
{
    StringView name;
    named_item_kind kind{};
    const functions* fn = nullptr;
    ArrayView<const parameter> parameters;
    // A row's columns from first_list_column on are written as one [list], which ends before the first 0.
    u32 first_list_column = ~u32{0};
    StringView list_name;
    const scalar_type* type = nullptr; // of a constant, or of what a function returns or lists
    u64 value = 0;

    constexpr bool has_list() const { return first_list_column < parameters.size(); }
    constexpr u32 num_arguments() const { return has_list() ? first_list_column + 1 : u32(parameters.size()); }
    constexpr StringView argument_name(u32 i) const { return i == first_list_column ? list_name : parameters[i].name; }
};

constexpr bool is_identifier_char(char ch)
{
    return ch >= 'a' && ch <= 'z' || ch >= 'A' && ch <= 'Z' || ch >= '0' && ch <= '9' || ch == '_';
}
// Returns the last identifier in the compiler's text for P, such as "claims" for &social::claims.
template<auto P> constexpr StringView identifier_of()
{
    StringView text{FM_PRETTY_FUNCTION, __builtin_strlen(FM_PRETTY_FUNCTION)};
    usize last = text.size();
    while (!is_identifier_char(text[last - 1]))
        last--;
    usize first = last;
    while (is_identifier_char(text[first - 1]))
        first--;
    return text.slice(first, last);
}

template<typename Row> constexpr inline Row default_row{};
template<typename Row, usize I> constexpr const auto* column_address()
{
    auto& [...columns] = default_row<Row>;
    return &columns...[I];
}
template<typename Row, usize I> using column_type = std::remove_cvref_t<decltype(*column_address<Row, I>())>;
template<typename Row, usize I> constexpr inline parameter column_parameter{identifier_of<column_address<Row, I>()>(),
                                                                            &scalar_type_of<column_type<Row, I>>, &field_fn<Row, I>};
template<typename Row, usize... I> constexpr inline std::array<parameter, sizeof...(I)> column_parameters{column_parameter<Row, I>...};
template<typename Row, usize... I> constexpr void set_columns(named_item& table, std::index_sequence<I...>)
{
    table.parameters = {column_parameters<Row, I...>.data(), sizeof...(I)};
    if constexpr (requires { Row::first_list_column; })
    {
        constexpr usize first = Row::first_list_column;
        static_assert(((I < first || std::is_same_v<column_type<Row, I>, column_type<Row, first>>) && ...),
                      "the columns of a list differ in type");
        table.first_list_column = first;
        table.list_name = Row::list_name;
    }
}

template<typename F> typename cpp_function<F>::traits traits_of(const cpp_function<F>&);
template<typename Traits> struct function_parameters;
template<typename F, typename C, typename R, typename S, typename... Ts>
struct function_parameters<call_traits<F, R (C::*)(const S&, Ts...) const>>
{
    static constexpr std::array<parameter, sizeof...(Ts)> value{parameter{.type = &scalar_type_of<Ts>}...};
};

template<auto P> constexpr named_item make_named_item()
{
    named_item x{.name = identifier_of<P>()};
    if constexpr (std::is_member_object_pointer_v<decltype(P)>)
    {
        using row = member_of<decltype(P)>::table::row;
        x.kind = named_item_kind::table;
        x.fn = &table_fn<P>;
        set_columns<row>(x, std::make_index_sequence<std::tuple_size_v<decltype(as_tuple(row{}))>>{});
    }
    else if constexpr (requires { traits_of(*P); })
    {
        using traits = decltype(traits_of(*P));
        using result = traits::result;
        x.fn = &traits::fn;
        constexpr const auto& parameters = function_parameters<traits>::value;
        x.parameters = {parameters.data(), parameters.size()};
        if constexpr (std::is_integral_v<result>)
        {
            x.kind = named_item_kind::function;
            x.type = &scalar_type_of<result>;
        }
        else
        {
            x.kind = named_item_kind::list_function;
            x.type = &scalar_type_of<std::remove_cvref_t<decltype(*std::declval<result>().begin())>>;
        }
    }
    else
    {
        x.kind = named_item_kind::constant;
        if constexpr (std::is_enum_v<decltype(P)>)
        {
            x.type = &scalar_type_of<std::remove_const_t<decltype(P)>>;
            x.value = u64(P);
        }
        else
        {
            x.type = &scalar_type_of<std::remove_cvref_t<decltype(*P)>>;
            x.value = u64(*P);
        }
    }
    return x;
}

constexpr bool is_same_text(StringView a, StringView b)
{
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin());
}
constexpr bool has_unusable_name(ArrayView<const named_item> names)
{
    for (const auto& x : names)
    {
        for (const auto& y : names)
            if (&x != &y && is_same_text(x.name, y.name))
                return true;
        for (auto word : {"in"_s, "not"_s, "member"_s, "unify"_s})
            if (is_same_text(x.name, word))
                return true;
    }
    return false;
}
// Takes enumerators, and pointers to a world's tables, to cpp_functions and to constants.
template<auto... Ps> consteval auto make_names()
{
    constexpr std::array<named_item, sizeof...(Ps)> names{make_named_item<Ps>()...};
    static_assert(!has_unusable_name({names.data(), names.size()}), "two names are the same, or one is in, not, member or unify");
    return names;
}

} // namespace floormat::lisp
