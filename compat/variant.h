#pragma once
#include "integer-types.hpp"
#include "is-one-of.hpp"

#define fm_VARIANT_CASES_4(X) X(0) X(1) X(2) X(3)
#define fm_VARIANT_CASES_16(X) \
    fm_VARIANT_CASES_4(X) X(4) X(5) X(6) X(7) X(8) X(9) X(10) X(11) X(12) X(13) X(14) X(15)
// D is the tens digits: fm_VARIANT_CASES_10(X, 12) expands to X(120) X(121) ... X(129).
#define fm_VARIANT_CASES_10(X, D) \
    X(D##0) X(D##1) X(D##2) X(D##3) X(D##4) X(D##5) X(D##6) X(D##7) X(D##8) X(D##9)
#define fm_VARIANT_CASES_16_TO_31(X) \
    X(16) X(17) X(18) X(19) fm_VARIANT_CASES_10(X, 2) X(30) X(31)
#define fm_VARIANT_CASES_32_TO_254(X) \
    X(32) X(33) X(34) X(35) X(36) X(37) X(38) X(39) \
    fm_VARIANT_CASES_10(X, 4) fm_VARIANT_CASES_10(X, 5) fm_VARIANT_CASES_10(X, 6) fm_VARIANT_CASES_10(X, 7) \
    fm_VARIANT_CASES_10(X, 8) fm_VARIANT_CASES_10(X, 9) fm_VARIANT_CASES_10(X, 10) fm_VARIANT_CASES_10(X, 11) \
    fm_VARIANT_CASES_10(X, 12) fm_VARIANT_CASES_10(X, 13) fm_VARIANT_CASES_10(X, 14) fm_VARIANT_CASES_10(X, 15) \
    fm_VARIANT_CASES_10(X, 16) fm_VARIANT_CASES_10(X, 17) fm_VARIANT_CASES_10(X, 18) fm_VARIANT_CASES_10(X, 19) \
    fm_VARIANT_CASES_10(X, 20) fm_VARIANT_CASES_10(X, 21) fm_VARIANT_CASES_10(X, 22) fm_VARIANT_CASES_10(X, 23) \
    fm_VARIANT_CASES_10(X, 24) X(250) X(251) X(252) X(253) X(254)
#define fm_VARIANT_CASES_32(X) fm_VARIANT_CASES_16(X) fm_VARIANT_CASES_16_TO_31(X)
#define fm_VARIANT_CASES_255(X) fm_VARIANT_CASES_32(X) fm_VARIANT_CASES_32_TO_254(X)

namespace floormat::detail::variant {

struct empty_struct {};

template<bool IsTriviallyDestructible, typename T0, typename T1 = empty_struct, typename T2 = empty_struct,
         typename T3 = empty_struct>
union storage_4
{
    T0 a0; T1 a1; T2 a2; T3 a3;

    constexpr storage_4() noexcept;
    constexpr storage_4(const storage_4&) = default;
    constexpr storage_4(storage_4&&) = default;
    constexpr storage_4& operator=(const storage_4&) = default;
    constexpr storage_4& operator=(storage_4&&) = default;
    constexpr ~storage_4() noexcept requires IsTriviallyDestructible = default;
    constexpr ~storage_4() noexcept;
};

template<bool IsTriviallyDestructible, typename T0, typename T1, typename T2, typename T3, typename T4,
         typename T5 = empty_struct, typename T6 = empty_struct, typename T7 = empty_struct,
         typename T8 = empty_struct, typename T9 = empty_struct, typename T10 = empty_struct,
         typename T11 = empty_struct, typename T12 = empty_struct, typename T13 = empty_struct,
         typename T14 = empty_struct, typename T15 = empty_struct>
union storage_16
{
    T0 a0; T1 a1; T2 a2; T3 a3; T4 a4; T5 a5; T6 a6; T7 a7;
    T8 a8; T9 a9; T10 a10; T11 a11; T12 a12; T13 a13; T14 a14; T15 a15;

    constexpr storage_16() noexcept;
    constexpr storage_16(const storage_16&) = default;
    constexpr storage_16(storage_16&&) = default;
    constexpr storage_16& operator=(const storage_16&) = default;
    constexpr storage_16& operator=(storage_16&&) = default;
    constexpr ~storage_16() noexcept requires IsTriviallyDestructible = default;
    constexpr ~storage_16() noexcept;
};

template<u32 N, typename... Ts>
struct alternative_or_empty
{
    using type = empty_struct;
};

template<u32 N, typename... Ts> requires (N < sizeof...(Ts))
struct alternative_or_empty<N, Ts...>
{
    using type = Ts...[N];
};

template<bool IsTriviallyDestructible, typename... Ts>
union storage_32
{
#define fm_VARIANT_CASE(N) alternative_or_empty<N, Ts...>::type a##N;
    fm_VARIANT_CASES_32(fm_VARIANT_CASE)
#undef fm_VARIANT_CASE

    constexpr storage_32() noexcept;
    constexpr storage_32(const storage_32&) = default;
    constexpr storage_32(storage_32&&) = default;
    constexpr storage_32& operator=(const storage_32&) = default;
    constexpr storage_32& operator=(storage_32&&) = default;
    constexpr ~storage_32() noexcept requires IsTriviallyDestructible = default;
    constexpr ~storage_32() noexcept;
};

template<bool IsTriviallyDestructible, typename... Ts>
union storage_255
{
#define fm_VARIANT_CASE(N) alternative_or_empty<N, Ts...>::type a##N;
    fm_VARIANT_CASES_255(fm_VARIANT_CASE)
#undef fm_VARIANT_CASE

    constexpr storage_255() noexcept;
    constexpr storage_255(const storage_255&) = default;
    constexpr storage_255(storage_255&&) = default;
    constexpr storage_255& operator=(const storage_255&) = default;
    constexpr storage_255& operator=(storage_255&&) = default;
    constexpr ~storage_255() noexcept requires IsTriviallyDestructible = default;
    constexpr ~storage_255() noexcept;
};

template<typename... Ts>
struct storage_type
{
    using type = storage_16<(std::is_trivially_destructible_v<Ts> && ...), Ts...>;
};

template<typename... Ts> requires (sizeof...(Ts) > 16 && sizeof...(Ts) <= 32)
struct storage_type<Ts...>
{
    using type = storage_32<(std::is_trivially_destructible_v<Ts> && ...), Ts...>;
};

template<typename... Ts> requires (sizeof...(Ts) > 32)
struct storage_type<Ts...>
{
    using type = storage_255<(std::is_trivially_destructible_v<Ts> && ...), Ts...>;
};

template<typename... Ts> requires (sizeof...(Ts) <= 4)
struct storage_type<Ts...>
{
    using type = storage_4<(std::is_trivially_destructible_v<Ts> && ...), Ts...>;
};

// True when T is one of Ts or a reference to one, and that alternative can be constructed from it.
template<typename T, typename... Ts>
concept AlternativeValue =
    is_one_of<std::remove_cvref_t<T>, Ts...> && std::is_constructible_v<std::remove_cvref_t<T>, T>;

struct storage_access;
// T must be one of Ts.
template<typename T, typename... Ts> consteval u32 find_index();

} // namespace floormat::detail::variant

namespace floormat {

struct monostate
{
    constexpr bool operator==(const monostate&) const noexcept = default;
};

template<typename... Ts>
class variant
{
    static_assert(sizeof...(Ts) > 0 && sizeof...(Ts) <= 255);
    static_assert((std::is_same_v<Ts, std::remove_cvref_t<Ts>> && ...));
    static_assert(types_are_distinct<Ts...>);
    static_assert((std::is_nothrow_move_constructible_v<Ts> && ...));

    static constexpr bool is_trivially_destructible = (std::is_trivially_destructible_v<Ts> && ...);
    static constexpr bool is_trivially_copyable = (std::is_trivially_copyable_v<Ts> && ...);
    static constexpr bool is_copy_constructible = (std::is_copy_constructible_v<Ts> && ...);
    // A trivially copyable type may lack assignment operators, for example because of a const member.
    static constexpr bool is_trivially_assignable =
        is_trivially_copyable && (std::is_trivially_move_assignable_v<Ts> && ...) &&
        (!is_copy_constructible || (std::is_trivially_copy_assignable_v<Ts> && ...));

    friend struct detail::variant::storage_access;

    detail::variant::storage_type<Ts...>::type _storage;
    u8 _index;

    constexpr void destroy() noexcept;

public:
    static constexpr u32 num_alternatives = sizeof...(Ts);
    template<typename T> requires is_one_of<T, Ts...>
    static constexpr u32 index_of = detail::variant::find_index<T, Ts...>();

    // Holds the first alternative.
    constexpr variant() noexcept(std::is_nothrow_default_constructible_v<Ts...[0]>)
        requires std::is_default_constructible_v<Ts...[0]>;
    template<typename T> requires detail::variant::AlternativeValue<T, Ts...>
    constexpr variant(T&& value) noexcept(std::is_nothrow_constructible_v<std::remove_cvref_t<T>, T>);

    constexpr variant(const variant&) requires is_trivially_copyable = default;
    constexpr variant(const variant& other) requires (!is_trivially_copyable && is_copy_constructible);
    constexpr variant(variant&&) noexcept requires is_trivially_copyable = default;
    constexpr variant(variant&& other) noexcept requires (!is_trivially_copyable);
    constexpr ~variant() noexcept requires is_trivially_destructible = default;
    constexpr ~variant() noexcept;

    // The new value may come from inside the current one. It is built before the current one is destroyed.
    constexpr variant& operator=(const variant&) requires is_trivially_assignable = default;
    constexpr variant& operator=(const variant& other) requires (!is_trivially_assignable && is_copy_constructible);
    constexpr variant& operator=(variant&&) noexcept requires is_trivially_assignable = default;
    constexpr variant& operator=(variant&& other) noexcept requires (!is_trivially_assignable);
    template<typename T> requires detail::variant::AlternativeValue<T, Ts...>
    constexpr variant& operator=(T&& value) noexcept(std::is_nothrow_constructible_v<std::remove_cvref_t<T>, T>);
    template<typename T, typename... Args> constexpr T& emplace(Args&&... args);

    constexpr u32 index() const noexcept;

    // Returns null when the variant holds another alternative.
    template<typename T> constexpr T* get_if() & noexcept;
    template<typename T> constexpr const T* get_if() const& noexcept;
    template<typename T> void get_if() const&& = delete;
};

} // namespace floormat
