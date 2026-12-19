#pragma once
#include "defs.hpp"
#include "integer-types.hpp"
#include "assert.hpp"
#include "assume-aligned.hpp"
#include <type_traits>

namespace floormat::slab {

template<typename T, typename Resource>
class std_allocator
{
    Resource* _resource;

    T* allocate_slow(usize n);
    static T* allocate_buffer(Resource* resource);
    static void deallocate_buffer(Resource* resource, T* p) noexcept;

public:
    using value_type = T;
    using propagate_on_container_copy_assignment = std::false_type;
    using propagate_on_container_move_assignment = std::false_type;
    using propagate_on_container_swap = std::false_type;

    explicit constexpr std_allocator(Resource* resource) noexcept;
    template<typename U> constexpr std_allocator(const std_allocator<U, Resource>& other) noexcept;

    [[nodiscard]] T* allocate(usize n);
    void deallocate(T* p, usize n) noexcept;
    std_allocator select_on_container_copy_construction() const noexcept;
    constexpr Resource* resource() const noexcept;
};

template<typename T, typename U, typename Resource>
constexpr bool operator==(const std_allocator<T, Resource>& a, const std_allocator<U, Resource>& b) noexcept;

namespace detail {

template<typename T, auto Resource> consteval auto* global_resource() noexcept
{
    if constexpr (std::is_pointer_v<decltype(Resource)>)
        return Resource;
    else
        return std::remove_cv_t<decltype(Resource)>::template resource<T>;
}

} // namespace detail

// &Object.value as Resource instantiates Object's type wherever the allocator is named. With this type, only
// instantiating allocate() or deallocate() does, so headers can use the allocator without slab-allocator.inl.
template<auto& Object>
struct never_destroyed_resource
{
    template<typename T> static constexpr auto* resource = &Object.value;
};

template<typename T, auto Resource>
class global_std_allocator
{
public:
    using value_type = T;
    using is_always_equal = std::true_type;
    template<typename U> struct rebind { using other = global_std_allocator<U, Resource>; };

    constexpr global_std_allocator() noexcept = default;
    template<typename U>
    constexpr global_std_allocator(const global_std_allocator<U, Resource>& other) noexcept;

    [[nodiscard]] T* allocate(usize n);
    void deallocate(T* p, usize n) noexcept;
};

template<typename T, typename U, auto Resource>
constexpr bool operator==(const global_std_allocator<T, Resource>& a,
                          const global_std_allocator<U, Resource>& b) noexcept;

template<typename T, typename Resource>
constexpr std_allocator<T, Resource>::std_allocator(Resource* resource) noexcept: _resource{resource}
{
}

template<typename T, typename Resource>
template<typename U>
constexpr std_allocator<T, Resource>::std_allocator(const std_allocator<U, Resource>& other) noexcept:
    _resource{other.resource()}
{
}

template<typename T, typename Resource>
[[fm_noinline]] T* std_allocator<T, Resource>::allocate_buffer(Resource* resource)
{
    return static_cast<T*>(resource->template allocate<sizeof(T), alignof(T), T>());
}

template<typename T, typename Resource>
[[fm_noinline]] void std_allocator<T, Resource>::deallocate_buffer(Resource* resource, T* p) noexcept
{
    resource->template deallocate<sizeof(T), alignof(T), T>(p);
}

// The object path is inlined only for a constant n of 1. cl has no __builtin_constant_p.
// Callers learn the alignment of allocate_slow()'s result only from the assume_aligned() here.
template<typename T, typename Resource>
[[fm_always_inline]] T* std_allocator<T, Resource>::allocate(usize n)
{
    constexpr usize alignment = Resource::template min_buffer_alignment<alignof(T)>;
#if defined _MSC_VER && !defined __clang__
    return floormat::assume_aligned<alignment>(allocate_slow(n));
#else
    if (__builtin_constant_p(n) && n == 1)
        return static_cast<T*>(_resource->template allocate<sizeof(T), alignof(T), T>());
    else if (__builtin_constant_p(n))
    {
        fm_assert(n <= (usize)-1 / sizeof(T));
        return floormat::assume_aligned<alignment>(
            static_cast<T*>(_resource->template allocate_array<alignof(T)>(n * sizeof(T))));
    }
    else
        return floormat::assume_aligned<alignment>(allocate_slow(n));
#endif
}

// Keep allocation out of line so libc++ can inline its vector growth lambda.
template<typename T, typename Resource>
[[fm_noinline]] T* std_allocator<T, Resource>::allocate_slow(usize n)
{
    static_assert(alignof(T) <= Resource::max_alignment);
    if (n == 1) [[unlikely]]
        return allocate_buffer(_resource);
    else
    {
        fm_assert(n <= (usize)-1 / sizeof(T));
        return static_cast<T*>(_resource->template allocate_array<alignof(T)>(n * sizeof(T)));
    }
}

template<typename T, typename Resource>
[[fm_always_inline]] void std_allocator<T, Resource>::deallocate(T* p, usize n) noexcept
{
#if !defined _MSC_VER || defined __clang__
    if (__builtin_constant_p(n) && n == 1)
        _resource->template deallocate<sizeof(T), alignof(T), T>(p);
    else
#endif
    if (n == 1)
        deallocate_buffer(_resource, p);
    else
        _resource->template deallocate_array<alignof(T)>(p, n * sizeof(T));
}

template<typename T, typename Resource>
std_allocator<T, Resource> std_allocator<T, Resource>::select_on_container_copy_construction() const noexcept
{
    return *this;
}

template<typename T, typename Resource>
constexpr Resource* std_allocator<T, Resource>::resource() const noexcept
{
    return _resource;
}

template<typename T, typename U, typename Resource>
constexpr bool operator==(const std_allocator<T, Resource>& a, const std_allocator<U, Resource>& b) noexcept
{
    return a.resource() == b.resource();
}

template<typename T, auto Resource>
template<typename U>
constexpr global_std_allocator<T, Resource>::global_std_allocator(
    const global_std_allocator<U, Resource>&) noexcept
{
}

template<typename T, auto Resource>
[[fm_always_inline]] T* global_std_allocator<T, Resource>::allocate(usize n)
{
    constexpr auto* resource = detail::global_resource<T, Resource>();
    return std_allocator<T, std::remove_pointer_t<decltype(resource)>>{resource}.allocate(n);
}

template<typename T, auto Resource>
[[fm_always_inline]] void global_std_allocator<T, Resource>::deallocate(T* p, usize n) noexcept
{
    constexpr auto* resource = detail::global_resource<T, Resource>();
    std_allocator<T, std::remove_pointer_t<decltype(resource)>>{resource}.deallocate(p, n);
}

template<typename T, typename U, auto Resource>
constexpr bool operator==(const global_std_allocator<T, Resource>&,
                          const global_std_allocator<U, Resource>&) noexcept
{
    return true;
}

} // namespace floormat::slab
