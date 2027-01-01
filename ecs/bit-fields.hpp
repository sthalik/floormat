#pragma once
#include "compat/defs.hpp"
#include <array>
#include <bit>
#include <type_traits>

namespace floormat::detail::bit_fields {

template<typename T>
consteval auto bit_field_widths()
{
    static_assert(std::is_aggregate_v<T> && std::is_trivially_copyable_v<T>);
    static_assert(sizeof(T) == 1, "the bit-fields don't share one byte");

    T ones{};
    auto& [...field] = ones;
    static_assert(((std::is_unsigned_v<decltype(field)> || std::is_enum_v<decltype(field)>) && ...));
#ifdef __clang__
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wbitfield-constant-conversion"
#endif
    ((field = static_cast<decltype(field)>(0xff)), ...);
#ifdef __clang__
#pragma clang diagnostic pop
#endif
    return std::array<u32, sizeof...(field)>{ (u32)std::popcount((u8)field)... };
}

template<typename T>
consteval bool has_name_for_each_bit_field()
{
    return T::bit_field_names().size() == bit_field_widths<T>().size();
}

} // namespace floormat::detail::bit_fields

namespace floormat {

// The first bit-field gets the lowest bits on every platform, which std::bit_cast() wouldn't ensure.
template<typename T>
constexpr u8 bit_fields_to_byte(T value) noexcept
{
    static_assert(detail::bit_fields::has_name_for_each_bit_field<T>());
    constexpr auto widths = detail::bit_fields::bit_field_widths<T>();
    const auto& [...field] = value;
    u32 byte = 0, shift = 0, i = 0;
    ((byte |= (u32)field << shift, shift += widths[i++]), ...);
    return (u8)byte;
}

// An enum bit-field gets whatever its bits say, even a value with no enumerator.
template<typename T>
constexpr T bit_fields_from_byte(u8 byte) noexcept
{
    static_assert(detail::bit_fields::has_name_for_each_bit_field<T>());
    constexpr auto widths = detail::bit_fields::bit_field_widths<T>();
    T value{};
    auto& [...field] = value;
    u32 shift = 0, i = 0;
    ((field = static_cast<decltype(field)>(byte >> shift & ((1u << widths[i]) - 1)), shift += widths[i++]), ...);
    return value;
}

} // namespace floormat
