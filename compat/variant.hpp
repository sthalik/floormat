#pragma once
#include "variant.h"
#include "defs.hpp"
#include "move.hpp"
#include <new>

// X(N) expands to `case N:` and its body, for every N below 4, 16, 32 or 255, past the last alternative too.
#define fm_VARIANT_SWITCH(index, num_alternatives, X)           \
    if constexpr ((num_alternatives) <= 4)                      \
    {                                                           \
        switch (index)                                          \
        {                                                       \
        fm_VARIANT_CASES_4(X)                                   \
        default: __builtin_unreachable();                       \
        }                                                       \
    }                                                           \
    else if constexpr ((num_alternatives) <= 16)                \
    {                                                           \
        switch (index)                                          \
        {                                                       \
        fm_VARIANT_CASES_16(X)                                  \
        default: __builtin_unreachable();                       \
        }                                                       \
    }                                                           \
    else if constexpr ((num_alternatives) <= 32)                \
    {                                                           \
        switch (index)                                          \
        {                                                       \
        fm_VARIANT_CASES_32(X)                                  \
        default: __builtin_unreachable();                       \
        }                                                       \
    }                                                           \
    else                                                        \
    {                                                           \
        switch (index)                                          \
        {                                                       \
        fm_VARIANT_CASES_255(X)                                 \
        default: __builtin_unreachable();                       \
        }                                                       \
    }

namespace floormat::detail::variant {

template<u32 I, typename S> constexpr auto* pointer_to_alternative(S& storage) noexcept;

// The functions that aren't members of variant reach its storage through this.
struct storage_access
{
    template<typename V> static constexpr auto&& storage(V&& v) noexcept;
};

} // namespace floormat::detail::variant

namespace floormat {

// The same as v->get_if<T>(), which needs the template keyword when v's type depends on a template parameter.
// v must not be null.
template<typename T, typename... Ts> constexpr T* get_if(variant<Ts...>* v) noexcept;
template<typename T, typename... Ts> constexpr const T* get_if(const variant<Ts...>* v) noexcept;

template<typename... Ts> constexpr bool operator==(const variant<Ts...>& a, const variant<Ts...>& b);

} // namespace floormat

namespace floormat::detail::variant {

template<bool IsTriviallyDestructible, typename T0, typename T1, typename T2, typename T3>
constexpr storage_4<IsTriviallyDestructible, T0, T1, T2, T3>::storage_4() noexcept {}

template<bool IsTriviallyDestructible, typename T0, typename T1, typename T2, typename T3>
constexpr storage_4<IsTriviallyDestructible, T0, T1, T2, T3>::~storage_4() noexcept {}

template<bool IsTriviallyDestructible, typename T0, typename T1, typename T2, typename T3, typename T4, typename T5,
         typename T6, typename T7, typename T8, typename T9, typename T10, typename T11, typename T12, typename T13,
         typename T14, typename T15>
constexpr storage_16<IsTriviallyDestructible, T0, T1, T2, T3, T4, T5, T6, T7, T8, T9, T10, T11, T12, T13, T14,
                     T15>::storage_16() noexcept {}

template<bool IsTriviallyDestructible, typename T0, typename T1, typename T2, typename T3, typename T4, typename T5,
         typename T6, typename T7, typename T8, typename T9, typename T10, typename T11, typename T12, typename T13,
         typename T14, typename T15>
constexpr storage_16<IsTriviallyDestructible, T0, T1, T2, T3, T4, T5, T6, T7, T8, T9, T10, T11, T12, T13, T14,
                     T15>::~storage_16() noexcept {}

template<bool IsTriviallyDestructible, typename... Ts>
constexpr storage_32<IsTriviallyDestructible, Ts...>::storage_32() noexcept {}

template<bool IsTriviallyDestructible, typename... Ts>
constexpr storage_32<IsTriviallyDestructible, Ts...>::~storage_32() noexcept {}

template<bool IsTriviallyDestructible, typename... Ts>
constexpr storage_255<IsTriviallyDestructible, Ts...>::storage_255() noexcept {}

template<bool IsTriviallyDestructible, typename... Ts>
constexpr storage_255<IsTriviallyDestructible, Ts...>::~storage_255() noexcept {}

template<typename T, typename... Ts>
consteval u32 find_index()
{
    constexpr bool is_same[] = { __is_same(T, Ts)... };
    u32 index = 0;
    while (!is_same[index])
        index++;
    return index;
}

template<u32 I, typename S>
constexpr auto* pointer_to_alternative(S& storage) noexcept
{
#define fm_VARIANT_CASE(N) if constexpr (I == N) return __builtin_addressof(storage.a##N); else
    if constexpr (I < 16)
    {
        fm_VARIANT_CASES_16(fm_VARIANT_CASE)
            static_assert(I < 16);
    }
    else if constexpr (I < 32)
    {
        fm_VARIANT_CASES_16_TO_31(fm_VARIANT_CASE)
            static_assert(I < 32);
    }
    else
    {
        fm_VARIANT_CASES_32_TO_254(fm_VARIANT_CASE)
            static_assert(I < 255);
    }
#undef fm_VARIANT_CASE
}

template<typename V>
constexpr auto&& storage_access::storage(V&& v) noexcept
{
    return forward<V>(v)._storage;
}

} // namespace floormat::detail::variant

namespace floormat {

template<typename... Ts>
constexpr void variant<Ts...>::destroy() noexcept
{
    if constexpr (!is_trivially_destructible)
    {
#define fm_VARIANT_CASE(N)                                                                  \
    case N:                                                                                 \
        if constexpr (N < num_alternatives)                                                 \
        {                                                                                   \
            using T = Ts...[N];                                                             \
            _storage.a##N.~T();                                                             \
        }                                                                                   \
        break;
        fm_VARIANT_SWITCH(_index, num_alternatives, fm_VARIANT_CASE)
#undef fm_VARIANT_CASE
    }
}

template<typename... Ts>
constexpr variant<Ts...>::variant() noexcept(std::is_nothrow_default_constructible_v<Ts...[0]>)
    requires std::is_default_constructible_v<Ts...[0]>:
    _index{0}
{
    ::new (static_cast<void*>(__builtin_addressof(_storage.a0))) Ts...[0]();
}

template<typename... Ts>
template<typename T> requires detail::variant::AlternativeValue<T, Ts...>
constexpr variant<Ts...>::variant(T&& value) noexcept(std::is_nothrow_constructible_v<std::remove_cvref_t<T>, T>):
    _index{u8(index_of<std::remove_cvref_t<T>>)}
{
    using U = std::remove_cvref_t<T>;
    ::new (static_cast<void*>(detail::variant::pointer_to_alternative<index_of<U>>(_storage))) U(forward<T>(value));
}

template<typename... Ts>
constexpr variant<Ts...>::variant(const variant& other) requires (!is_trivially_copyable && is_copy_constructible):
    _index{other._index}
{
#define fm_VARIANT_CASE(N)                                                                  \
    case N:                                                                                 \
        if constexpr (N < num_alternatives)                                                 \
            ::new (static_cast<void*>(__builtin_addressof(_storage.a##N)))                  \
                Ts...[N](other._storage.a##N);                                              \
        break;
    fm_VARIANT_SWITCH(_index, num_alternatives, fm_VARIANT_CASE)
#undef fm_VARIANT_CASE
}

template<typename... Ts>
constexpr variant<Ts...>::variant(variant&& other) noexcept requires (!is_trivially_copyable):
    _index{other._index}
{
#define fm_VARIANT_CASE(N)                                                                  \
    case N:                                                                                 \
        if constexpr (N < num_alternatives)                                                 \
            ::new (static_cast<void*>(__builtin_addressof(_storage.a##N)))                  \
                Ts...[N](move(other._storage.a##N));                                        \
        break;
    fm_VARIANT_SWITCH(_index, num_alternatives, fm_VARIANT_CASE)
#undef fm_VARIANT_CASE
}

template<typename... Ts>
constexpr variant<Ts...>::~variant() noexcept
{
    destroy();
}

template<typename... Ts>
constexpr variant<Ts...>& variant<Ts...>::operator=(const variant& other)
    requires (!is_trivially_assignable && is_copy_constructible)
{
    return *this = variant{other};
}

template<typename... Ts>
constexpr variant<Ts...>& variant<Ts...>::operator=(variant&& other) noexcept requires (!is_trivially_assignable)
{
#define fm_VARIANT_CASE(N)                                                                  \
    case N:                                                                                 \
        if constexpr (N < num_alternatives)                                                 \
        {                                                                                   \
            Ts...[N] value(move(other._storage.a##N));                                      \
            destroy();                                                                      \
            _index = N;                                                                     \
            ::new (static_cast<void*>(__builtin_addressof(_storage.a##N)))                  \
                Ts...[N](move(value));                                                      \
        }                                                                                   \
        break;
    fm_VARIANT_SWITCH(other._index, num_alternatives, fm_VARIANT_CASE)
#undef fm_VARIANT_CASE
    return *this;
}

template<typename... Ts>
template<typename T> requires detail::variant::AlternativeValue<T, Ts...>
constexpr variant<Ts...>& variant<Ts...>::operator=(T&& value)
    noexcept(std::is_nothrow_constructible_v<std::remove_cvref_t<T>, T>)
{
    emplace<std::remove_cvref_t<T>>(forward<T>(value));
    return *this;
}

template<typename... Ts>
template<typename T, typename... Args>
constexpr T& variant<Ts...>::emplace(Args&&... args)
{
    T value(forward<Args>(args)...);
    destroy();
    _index = u8(index_of<T>);
    void* p = detail::variant::pointer_to_alternative<index_of<T>>(_storage);
    return *::new (p) T(move(value));
}

template<typename... Ts> constexpr u32 variant<Ts...>::index() const noexcept { return _index; }

template<typename... Ts>
template<typename T>
constexpr T* variant<Ts...>::get_if() & noexcept
{
    if (_index == index_of<T>)
        return detail::variant::pointer_to_alternative<index_of<T>>(_storage);
    else
        return nullptr;
}

template<typename... Ts>
template<typename T>
constexpr const T* variant<Ts...>::get_if() const& noexcept
{
    if (_index == index_of<T>)
        return detail::variant::pointer_to_alternative<index_of<T>>(_storage);
    else
        return nullptr;
}

template<typename T, typename... Ts>
[[fm_always_inline]]
constexpr T* get_if(variant<Ts...>* v) noexcept
{
    return v->template get_if<T>();
}

template<typename T, typename... Ts>
[[fm_always_inline]]
constexpr const T* get_if(const variant<Ts...>* v) noexcept
{
    return v->template get_if<T>();
}

template<typename... Ts>
constexpr bool operator==(const variant<Ts...>& a, const variant<Ts...>& b)
{
    if (a.index() != b.index())
        return false;
    else
    {
        const auto& x = detail::variant::storage_access::storage(a);
        const auto& y = detail::variant::storage_access::storage(b);
#define fm_VARIANT_CASE(N)                                                                  \
    case N:                                                                                 \
        if constexpr (N < sizeof...(Ts))                                                    \
            return x.a##N == y.a##N;                                                        \
        else                                                                                \
            __builtin_unreachable();
        fm_VARIANT_SWITCH(a.index(), sizeof...(Ts), fm_VARIANT_CASE)
#undef fm_VARIANT_CASE
    }
}

} // namespace floormat
