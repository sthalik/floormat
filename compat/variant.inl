#pragma once
#include "variant.hpp"
#include "overloaded.hpp"

namespace floormat::detail::variant {

// Stands for a T passed to a handler. C++ allows one user-defined conversion per argument, so the handler's
// parameter can't be another class that is implicitly constructed from the T.
template<typename T> struct convertible_to_alternative { operator T() const noexcept; };

// False for a handler whose call operator is a template or overloaded.
template<typename F> concept HasKnownParameter = requires { &F::operator(); };

// True when F accepts a T without constructing another object from it, such as a variant that can hold a T.
// Also true for every F whose parameter type is unknown.
template<typename F, typename T> constexpr inline bool is_handler_for = true;
template<HasKnownParameter F, typename T>
constexpr inline bool is_handler_for<F, T> = std::is_invocable_v<F&, convertible_to_alternative<T>>;

template<typename F, typename... Ts>
consteval void check_handler()
{
    constexpr bool is_used = (is_handler_for<F, Ts> || ...);
    static_assert(is_used, "this handler accepts none of the variant's alternatives");
}

template<typename T, typename... Fs>
consteval void check_alternative()
{
    constexpr bool is_handled = (is_handler_for<Fs, T> || ...);
    static_assert(is_handled, "no handler accepts this alternative");
}

template<typename F, typename V>
struct handler_check
{
    static consteval void check(const void*) {}
};

template<typename... Fs, typename V>
struct handler_check<overloaded<Fs...>, V>
{
    static constexpr bool is_const = std::is_const_v<std::remove_reference_t<V>>;
    template<typename T> using maybe_const = std::conditional_t<is_const, const T, T>;
    // What visit() passes to a handler when the variant holds a T.
    template<typename T>
    using argument = std::conditional_t<std::is_lvalue_reference_v<V>, maybe_const<T>&, maybe_const<T>&&>;

    template<typename... Ts>
    static consteval void check(const floormat::variant<Ts...>*)
    {
        (check_handler<Fs, argument<Ts>...>(), ...);
        (check_alternative<argument<Ts>, Fs...>(), ...);
    }
};

// F and V are visit()'s template arguments.
template<typename F, typename V>
consteval void check_handlers()
{
    handler_check<std::remove_cvref_t<F>, V>::check(static_cast<std::remove_cvref_t<V>*>(nullptr));
}

} // namespace floormat::detail::variant

namespace floormat {

// f must not assign v or call its emplace(), because f's argument refers to v's current alternative.
// To change v, return the new value and assign it after the visit.
template<typename F, typename V> constexpr decltype(auto) visit(F&& f, V&& v);
// Converts what f returns to R, so that handlers may return different types.
template<typename R, typename F, typename V> constexpr R visit(F&& f, V&& v);

template<typename F, typename V>
constexpr decltype(auto) visit(F&& f, V&& v)
{
    detail::variant::check_handlers<F, V>();
    constexpr u32 num_alternatives = std::remove_cvref_t<V>::num_alternatives;
    auto&& storage = detail::variant::storage_access::storage(forward<V>(v));
#define fm_VARIANT_CASE(N)                                                                  \
    case N:                                                                                 \
        if constexpr (N < num_alternatives)                                                 \
            return f(static_cast<decltype(storage)>(storage).a##N);                         \
        else                                                                                \
            __builtin_unreachable();
    fm_VARIANT_SWITCH(v.index(), num_alternatives, fm_VARIANT_CASE)
#undef fm_VARIANT_CASE
}

template<typename R, typename F, typename V>
constexpr R visit(F&& f, V&& v)
{
    detail::variant::check_handlers<F, V>();
    constexpr u32 num_alternatives = std::remove_cvref_t<V>::num_alternatives;
    auto&& storage = detail::variant::storage_access::storage(forward<V>(v));
#define fm_VARIANT_CASE(N)                                                                  \
    case N:                                                                                 \
        if constexpr (N >= num_alternatives)                                                \
            __builtin_unreachable();                                                        \
        else if constexpr (std::is_void_v<R>)                                               \
            return static_cast<void>(f(static_cast<decltype(storage)>(storage).a##N));      \
        else                                                                                \
            return f(static_cast<decltype(storage)>(storage).a##N);
    fm_VARIANT_SWITCH(v.index(), num_alternatives, fm_VARIANT_CASE)
#undef fm_VARIANT_CASE
}

} // namespace floormat
