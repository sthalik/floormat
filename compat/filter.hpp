#pragma once
#include "range-access.hpp"
#include "inplace-array.hpp"
#include "invoke.hpp"
#include "assert.hpp"
#include "defs.hpp"
#include <concepts>
#include <cr/Macros.h>

namespace floormat::detail::filter {

template<typename V, typename P> class iterator;
template<typename Pred, typename R> class view;

struct sentinel {};

template<typename V, typename R = iterator_reference_t<iterator_t<V>>>
using predicate_argument_t = std::conditional_t<std::is_reference_v<R>, R, const std::remove_cv_t<R>&>;

// operator++ stores the kept element or its address for operator*, so each element is dereferenced once.
// Copy and move dereference their own _it, since a stashing iterator returns a reference into itself.
template<typename V, typename P>
class iterator
{
    template<typename, typename> friend class view;

    using reference = iterator_reference_t<iterator_t<V>>;
    using element_storage_type = std::conditional_t<std::is_reference_v<reference>, std::remove_reference_t<reference>*,
                                                    floormat::inplace_array<std::remove_cv_t<reference>, 1>>;

    iterator_t<V> _it;
    sentinel_t<V> _end;
    const P* _pred;
    element_storage_type _element;

    constexpr iterator(V& v, const P& pred);
    constexpr void skip_rejected_elements();
    constexpr element_storage_type element_address() requires std::is_reference_v<reference>;

public:
    iterator(const iterator&) requires (!std::is_reference_v<reference>) = default;
    constexpr iterator(const iterator& other)
        requires std::is_reference_v<reference> && std::is_copy_constructible_v<iterator_t<V>>;
    iterator(iterator&&) requires (!std::is_reference_v<reference>) = default;
    constexpr iterator(iterator&& other)
        requires std::is_reference_v<reference> && std::is_move_constructible_v<iterator_t<V>>;
    iterator& operator=(const iterator&) requires (!std::is_reference_v<reference>) = default;
    constexpr iterator& operator=(const iterator& other)
        requires std::is_reference_v<reference> && std::is_copy_assignable_v<iterator_t<V>>;
    iterator& operator=(iterator&&) requires (!std::is_reference_v<reference>) = default;
    constexpr iterator& operator=(iterator&& other)
        requires std::is_reference_v<reference> && std::is_move_assignable_v<iterator_t<V>>;

    constexpr CORRADE_ALWAYS_INLINE decltype(auto) operator*() noexcept;
    constexpr CORRADE_ALWAYS_INLINE decltype(auto) operator*() const noexcept;
    constexpr CORRADE_ALWAYS_INLINE iterator& operator++();
    constexpr CORRADE_ALWAYS_INLINE bool operator==(sentinel) const noexcept;
};

template<typename Pred, typename R>
class view
{
    using base_type = detail::range::all_t<R>;
    using predicate_type = std::remove_cvref_t<Pred>;
    using predicate_storage_type = std::conditional_t<std::is_lvalue_reference_v<Pred>,
                                                      const predicate_type*, predicate_type>;

    predicate_storage_type _pred;
    base_type _base;

public:
    constexpr view(Pred&& pred, R&& r) noexcept((std::is_lvalue_reference_v<Pred> ||
                                                 std::is_nothrow_constructible_v<predicate_type, Pred>) &&
                                                std::is_nothrow_constructible_v<base_type, R>);

    constexpr const predicate_type& pred() const noexcept;
    constexpr iterator<base_type, predicate_type> begin();
    constexpr iterator<const base_type, predicate_type> begin() const
        requires std::predicate<const predicate_type&, predicate_argument_t<const base_type>>;
    constexpr sentinel end() const noexcept;
};

template<typename V, typename P>
constexpr iterator<V, P>::iterator(V& v, const P& pred) :
    _it{floormat::begin(v)}, _end{floormat::end(v)}, _pred{__builtin_addressof(pred)}, _element{}
{
    skip_rejected_elements();
}

template<typename V, typename P>
constexpr void iterator<V, P>::skip_rejected_elements()
{
    if constexpr (std::is_reference_v<reference>)
    {
        for (; _it != _end; ++_it)
        {
            auto&& x = *_it;
            if (invoke(*_pred, static_cast<predicate_argument_t<V>>(x)))
            {
                _element = __builtin_addressof(x);
                break;
            }
        }
    }
    else
    {
        _element.clear();
        for (; _it != _end; ++_it)
        {
            std::remove_cv_t<reference> x = *_it;
            if (invoke(*_pred, static_cast<predicate_argument_t<V>>(x)))
            {
                _element.unchecked_emplace_back(move(x));
                break;
            }
        }
    }
}

template<typename V, typename P>
constexpr auto iterator<V, P>::element_address() -> element_storage_type
    requires std::is_reference_v<reference>
{
    if (_it != _end)
    {
        auto&& x = *_it;
        return __builtin_addressof(x);
    }
    else
        return nullptr;
}

template<typename V, typename P>
constexpr iterator<V, P>::iterator(const iterator& other)
    requires std::is_reference_v<reference> && std::is_copy_constructible_v<iterator_t<V>> :
    _it{other._it}, _end{other._end}, _pred{other._pred}, _element{element_address()}
{}

template<typename V, typename P>
constexpr iterator<V, P>::iterator(iterator&& other)
    requires std::is_reference_v<reference> && std::is_move_constructible_v<iterator_t<V>> :
    _it{move(other._it)}, _end{move(other._end)}, _pred{other._pred}, _element{element_address()}
{}

template<typename V, typename P>
constexpr auto iterator<V, P>::operator=(const iterator& other) -> iterator&
    requires std::is_reference_v<reference> && std::is_copy_assignable_v<iterator_t<V>>
{
    _it = other._it;
    _end = other._end;
    _pred = other._pred;
    _element = element_address();
    return *this;
}

template<typename V, typename P>
constexpr auto iterator<V, P>::operator=(iterator&& other) -> iterator&
    requires std::is_reference_v<reference> && std::is_move_assignable_v<iterator_t<V>>
{
    _it = move(other._it);
    _end = move(other._end);
    _pred = other._pred;
    _element = element_address();
    return *this;
}

template<typename V, typename P>
constexpr decltype(auto) iterator<V, P>::operator*() noexcept
{
    fm_debug3_assert(_it != _end);
    if constexpr (std::is_reference_v<reference>)
        return static_cast<reference>(*_element);
    else
        return _element.front();
}

template<typename V, typename P>
constexpr decltype(auto) iterator<V, P>::operator*() const noexcept
{
    fm_debug3_assert(_it != _end);
    if constexpr (std::is_reference_v<reference>)
        return static_cast<reference>(*_element);
    else
        return _element.front();
}

template<typename V, typename P>
constexpr auto iterator<V, P>::operator++() -> iterator&
{
    ++_it;
    skip_rejected_elements();
    return *this;
}

template<typename V, typename P>
constexpr bool iterator<V, P>::operator==(sentinel) const noexcept
{
    return _it == _end;
}

template<typename Pred, typename R>
constexpr view<Pred, R>::view(Pred&& pred, R&& r)
    noexcept((std::is_lvalue_reference_v<Pred> || std::is_nothrow_constructible_v<predicate_type, Pred>) &&
             std::is_nothrow_constructible_v<base_type, R>) :
    _pred{[&]() -> predicate_storage_type {
        if constexpr (std::is_lvalue_reference_v<Pred>)
            return __builtin_addressof(pred);
        else
            return forward<Pred>(pred);
    }()},
    _base{forward<R>(r)}
{}

template<typename Pred, typename R>
constexpr auto view<Pred, R>::pred() const noexcept -> const predicate_type&
{
    if constexpr (std::is_lvalue_reference_v<Pred>)
        return *_pred;
    else
        return _pred;
}

template<typename Pred, typename R>
constexpr auto view<Pred, R>::begin() -> iterator<base_type, predicate_type>
{
    return iterator<base_type, predicate_type>{_base, pred()};
}

template<typename Pred, typename R>
constexpr auto view<Pred, R>::begin() const -> iterator<const base_type, predicate_type>
    requires std::predicate<const predicate_type&, predicate_argument_t<const base_type>>
{
    return iterator<const base_type, predicate_type>{_base, pred()};
}

template<typename Pred, typename R>
constexpr sentinel view<Pred, R>::end() const noexcept
{
    return {};
}

} // namespace floormat::detail::filter

namespace floormat {

#ifdef __clang__
#pragma clang diagnostic push
#if __has_warning("-Wlifetime-safety-lifetimebound-violation")
#pragma clang diagnostic ignored "-Wlifetime-safety-lifetimebound-violation"
#endif
#endif
// Returns a view of the elements of r for which pred returns true. An lvalue r or pred must outlive the view.
template<typename Pred, typename R>
requires std::is_lvalue_reference_v<Pred> && (!std::is_function_v<std::remove_reference_t<Pred>>) && range<R> &&
         std::predicate<const std::remove_cvref_t<Pred>&, detail::filter::predicate_argument_t<detail::range::all_t<R>>>
constexpr detail::filter::view<Pred, R> filter(Pred&& pred [[fm_lifetimebound]], R&& r)
    noexcept(std::is_nothrow_constructible_v<detail::filter::view<Pred, R>, Pred, R>)
{
    return detail::filter::view<Pred, R>{forward<Pred>(pred), forward<R>(r)};
}
#ifdef __clang__
#pragma clang diagnostic pop
#endif

template<typename Pred, typename R>
requires (!std::is_lvalue_reference_v<Pred>) && range<R> &&
         std::predicate<const std::remove_cvref_t<Pred>&, detail::filter::predicate_argument_t<detail::range::all_t<R>>>
constexpr detail::filter::view<Pred, R> filter(Pred&& pred, R&& r)
    noexcept(std::is_nothrow_constructible_v<detail::filter::view<Pred, R>, Pred, R>)
{
    return detail::filter::view<Pred, R>{forward<Pred>(pred), forward<R>(r)};
}

template<typename F, typename R>
requires std::is_function_v<F> && range<R> &&
         std::predicate<F&, detail::filter::predicate_argument_t<detail::range::all_t<R>>>
constexpr detail::filter::view<F*, R> filter(F& pred, R&& r)
    noexcept(std::is_nothrow_constructible_v<detail::filter::view<F*, R>, F*, R>)
{
    return detail::filter::view<F*, R>{&pred, forward<R>(r)};
}

} // namespace floormat
