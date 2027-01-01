#pragma once
#include "compat/assert.hpp"
#include "compat/defs.hpp"
#include <tuple>
#include <type_traits>
#include <cr/StringView.h>

namespace floormat::saved_fields_test {

struct RuntimeInitT
{
    struct Init {};
    constexpr explicit RuntimeInitT(Init) {}
};

constexpr inline RuntimeInitT RuntimeInit{RuntimeInitT::Init{}};

// T is the type that some save stores the field as.
template<typename T> struct saved_field { StringView name; };

constexpr inline auto saved_field_list = std::tuple{
    saved_field<float>{"Critter.speed"_s},
    saved_field<u8>{"Light.flags"_s},
    saved_field<u16>{"Renderable.delta"_s},
    saved_field<u32>{"Renderable.delta"_s},
};

constexpr inline u32 num_saved_fields = std::tuple_size_v<decltype(saved_field_list)>;

template<typename T, typename U>
constexpr bool is_saved_as(saved_field<U> field, StringView name)
{
    return std::is_same_v<T, U> && field.name == name;
}

// Returns num_saved_fields when no save stores a field of this name as a T.
template<typename T>
constexpr u32 find_saved_field(StringView name)
{
    return std::apply([&](auto... fields) {
        u32 i = 0;
        (void)((is_saved_as<T>(fields, name) || ((void)i++, false)) || ...);
        return i;
    }, saved_field_list);
}

void no_save_has_this_field_with_this_type(); // not constexpr, so calling it stops the compilation

template<typename T>
class saved_field_index
{
    u32 _value;

public:
    template<usize N> consteval saved_field_index(const char(&name)[N]);
    constexpr saved_field_index(RuntimeInitT, StringView name);

    constexpr bool is_listed() const;
    constexpr u32 value() const;
};

template<typename T>
template<usize N>
consteval saved_field_index<T>::saved_field_index(const char(&name)[N]):
    _value{find_saved_field<T>(StringView{name, N - 1})}
{
    if (!is_listed())
        no_save_has_this_field_with_this_type();
}

template<typename T>
constexpr saved_field_index<T>::saved_field_index(RuntimeInitT, StringView name): _value{find_saved_field<T>(name)} {}

template<typename T>
constexpr bool saved_field_index<T>::is_listed() const
{
    return _value < num_saved_fields;
}

template<typename T>
constexpr u32 saved_field_index<T>::value() const
{
    return _value;
}

struct saved_fields
{
    const void* values[num_saved_fields];

    template<typename T> const T& get(std::type_identity_t<saved_field_index<T>> i) const;
};

template<typename T>
const T& saved_fields::get(std::type_identity_t<saved_field_index<T>> i) const
{
    fm_assert(i.is_listed());
    return *static_cast<const T*>(values[i.value()]);
}

} // namespace floormat::saved_fields_test
