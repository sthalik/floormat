#pragma once
#include "defs.hpp"
#include <type_traits>

namespace floormat {

template<typename T>
class HeapArray final
{
    static_assert(std::is_array_v<T>, "HeapArray takes T[] or T[N]; use Pointer for a single object");

    std::remove_extent_t<T>* _pointer = nullptr;
    [[fm_no_unique_address]]
    std::conditional_t<std::is_bounded_array_v<T>, std::integral_constant<usize, std::extent_v<T>>, usize> _size = {};

public:
    using element_type = std::remove_extent_t<T>;

    constexpr HeapArray() noexcept = default;
    // pointer must come from new[] and hold at least N or size elements.
    constexpr explicit HeapArray(element_type* pointer) noexcept requires std::is_bounded_array_v<T>;
    constexpr explicit HeapArray(element_type* pointer, usize size) noexcept requires (!std::is_bounded_array_v<T>);
    constexpr explicit HeapArray(ValueInitT, usize size) requires (!std::is_bounded_array_v<T>);
    constexpr explicit HeapArray(DefaultInitT, usize size) requires (!std::is_bounded_array_v<T>);
    constexpr explicit HeapArray(ValueInitT) requires std::is_bounded_array_v<T>;
    constexpr explicit HeapArray(DefaultInitT) requires std::is_bounded_array_v<T>;

    HeapArray(const HeapArray&) = delete;
    HeapArray& operator=(const HeapArray&) = delete;
    constexpr HeapArray(HeapArray&& other) noexcept;
    constexpr HeapArray& operator=(HeapArray&& other) noexcept;
    constexpr ~HeapArray() noexcept;

    constexpr explicit operator bool() const noexcept;
    constexpr bool operator==(std::nullptr_t) const noexcept;

    constexpr element_type* get() noexcept;
    constexpr const element_type* get() const noexcept;
    constexpr usize size() const noexcept;
    constexpr element_type& operator[](usize i) noexcept;
    constexpr const element_type& operator[](usize i) const noexcept;
    constexpr operator ArrayView<element_type>() noexcept;
    constexpr operator ArrayView<const element_type>() const noexcept;

    [[nodiscard]] constexpr element_type* release() noexcept;
    constexpr void reset(element_type* pointer) noexcept requires std::is_bounded_array_v<T>;
    constexpr void reset(element_type* pointer, usize size) noexcept requires (!std::is_bounded_array_v<T>);
};

} // namespace floormat
